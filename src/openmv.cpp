#include "openmv.h"
#include "colorpicker.h"

#include <QBuffer>
#include <QElapsedTimer>
#include <QImageReader>
#include <QSerialPort>
#include <QSerialPortInfo>
#include <QSet>
#include <QSignalBlocker>
#include <QStringList>
#include <QTimer>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace {
// OpenMV 4.x USBDBG over the USB virtual COM port.
enum class Command : quint8 {
    ExecuteScript = 0x05, StopScript = 0x06, EnableFramebuffer = 0x0d,
    FirmwareVersion = 0x80, FrameInfo = 0x81, FrameData = 0x82, BoardInfo = 0x83,
    ScriptRunning = 0x87, OutputSize = 0x8e, OutputData = 0x8f,
};
enum class CapturePhase {
    Idle, CheckingBoardScript, StoppingBoardScript,
    ConfigurationQueued, StoppingForConfiguration, StartingConfiguration,
};

struct CaptureConfiguration {
    QByteArray script;
    int warmUp = 300;
};

struct LedExchange {
    int value;
    bool previousDtr;
    QByteArray response;
};

constexpr auto cameraSource = "source";
constexpr auto jpegPort = "jpeg";
constexpr auto stdoutPort = "stdout";
constexpr int maxFrameBytes = 1024 * 1024;
constexpr int maxOutputBytes = 64 * 1024;
constexpr int minimumStartupTimeoutMs = 5000;
constexpr int responseTimeoutMs = 2500;
constexpr int frameStallTimeoutMs = 500;
constexpr int maxConsecutiveShortFrames = 12;
constexpr int scriptStopTimeoutMs = 5000;
constexpr int scriptStartupDelayMs = 350;
constexpr int boardPreviewStatusIntervalMs = 2500;
constexpr int debugBaud = 921600;
constexpr int dataBaud = 115200;
constexpr int ledTimeoutMs = 3000;
constexpr int rgbBits = 0xffffff;
constexpr int infraredBit = 1 << 24;
const QByteArray captureReadyMessage = "FantasyHost camera ready";

quint32 readWord(const QByteArray &data, qsizetype offset = 0)
{
    return qFromLittleEndian<quint32>(data.constData() + offset);
}

int manualRgb(const QJsonObject &settings)
{
    return QColor(settings.value(openMvRgb).toString("#000000")).rgb() & rgbBits;
}

std::optional<bool> ledSignal(const Packet &packet)
{
    if (const auto *number = std::get_if<double>(&packet)) {
        if (std::isfinite(*number))
            return *number != 0;
    } else if (const auto *command = std::get_if<ControlCommand>(&packet)) {
        return *command == ControlCommand::Start || *command == ControlCommand::Resume;
    } else if (const auto *bytes = std::get_if<QByteArray>(&packet)) {
        if (bytes->size() == 1 && (bytes->at(0) == 0 || bytes->at(0) == 1))
            return bytes->at(0) == 1;
        const QByteArray text = bytes->trimmed().toLower();
        if (text == "1" || text == "on")
            return true;
        if (text == "0" || text == "off")
            return false;
    }
    return std::nullopt;
}

std::optional<int> rgbSignal(const Packet &packet, int manual)
{
    if (const auto *color = std::get_if<QColor>(&packet)) {
        if (color->isValid())
            return color->rgb() & rgbBits;
    } else if (const auto *number = std::get_if<double>(&packet)) {
        if (*number >= 0 && *number <= rgbBits && std::trunc(*number) == *number)
            return int(*number);
    } else if (const auto *command = std::get_if<ControlCommand>(&packet)) {
        return *command == ControlCommand::Start || *command == ControlCommand::Resume ? manual : 0;
    } else if (const auto *bytes = std::get_if<QByteArray>(&packet)) {
        const QByteArray text = bytes->trimmed().toLower();
        if (text == "on" || text == "off")
            return text == "on" ? manual : 0;
        const QColor color = parseColorText(QString::fromLatin1(text));
        if (color.isValid())
            return color.rgb() & rgbBits;
    }
    return std::nullopt;
}

QByteArray ledWireValue(int value)
{
    return QByteArray::number(value, 16).rightJustified(7, '0');
}

QList<PortDefinition> cameraInputs(const QJsonObject &settings)
{
    QList<PortDefinition> inputs{
        {controlPort, "控制", DataType::Control},
        {openMvRgb, "RGB 颜色", DataType::Color},
        {openMvInfrared, "红外补光", DataType::Switch},
    };
    if (settings.value(openMvLegacyRgbInputs) == "on") {
        for (const auto &light : openMvLegacyRgbLeds)
            inputs.append({light.id, light.label, DataType::Switch});
    }
    return inputs;
}

class OpenMvCamera final : public Module {
public:
    explicit OpenMvCamera(ModuleCallbacks callbacks) : Module(std::move(callbacks))
    {
        pollTimer.setSingleShot(true);
        pollTimer.setTimerType(Qt::PreciseTimer);
        responseTimer.setSingleShot(true);
        ledTimer.setSingleShot(true);
        serial.setReadBufferSize(maxFrameBytes);
        QObject::connect(&serial, &QSerialPort::readyRead, &serial, [this] { readResponse(); });
        QObject::connect(&serial, &QSerialPort::errorOccurred, &serial, [this](QSerialPort::SerialPortError error) {
            if (serial.isOpen() && error != QSerialPort::NoError && error != QSerialPort::TimeoutError)
                fail(QString("OpenMV 串口错误：%1").arg(serial.errorString()));
        });
        QObject::connect(&responseTimer, &QTimer::timeout, &serial, [this] {
            if (command == Command::ScriptRunning && stoppingScript() && response.isEmpty()) {
                expected = 0;
                waitForScriptStop(true);
                return;
            }
            if (command == Command::FrameData && !response.isEmpty()
                && ++shortFrames < maxConsecutiveShortFrames) {
                // The legacy USB serial driver can lose data after the camera has sent a frame.
                // Discard the incomplete JPEG after the link goes quiet and request a fresh one.
                expected = 0;
                response.clear();
                request(Command::OutputSize, 4);
                return;
            }
            if (command == Command::FirmwareVersion) {
                fail("OpenMV 握手超时，请确认端口和 4.x USBDBG 固件。");
                return;
            }
            QString operation = "设备信息";
            if (command == Command::FrameInfo || command == Command::FrameData)
                operation = "图像";
            else if (command == Command::OutputSize || command == Command::OutputData)
                operation = "脚本输出";
            fail(QString("OpenMV %1读取超时（已接收 %2/%3 字节）。").arg(operation).arg(response.size()).arg(expected));
        });
        QObject::connect(&pollTimer, &QTimer::timeout, &serial, [this] { poll(); });
        QObject::connect(&ledTimer, &QTimer::timeout, &serial, [this] { finishLedExchange(false); });
    }

    bool open(QString &error) override
    {
        if (parameters.value(cameraSource) == "builtin") {
            capture = captureConfiguration(error);
            if (capture.script.isEmpty())
                return false;
        }
        QString name = parameters.value("port").toString().trimmed();
        if (name.isEmpty()) {
            const auto ports = availableSerialPorts(true);
            for (const QSerialPortInfo &port : ports) {
                if (!name.isEmpty()) {
                    error = "检测到多个 OpenMV 串口，请选择要连接的端口。";
                    return false;
                }
                name = port.portName();
            }
            if (name.isEmpty()) {
                error = "未找到 OpenMV USB 串口，请检查连接或手动选择端口。";
                return false;
            }
        }

        {
            const QSignalBlocker block(&serial);
            serial.setPortName(name);
            if (!serial.setBaudRate(debugBaud) || !serial.open(QIODevice::ReadWrite)) {
                error = QString("无法打开 OpenMV 串口 %1：%2").arg(name, serial.errorString());
                return false;
            }
#ifdef Q_OS_WIN
            const auto handle = reinterpret_cast<HANDLE>(serial.handle());
            // Keep the large receive queue, but let Qt deliver short USBDBG replies immediately.
            SetupComm(handle, 2 * maxFrameBytes, maxOutputBytes);
#endif
            if (!serial.clear(QSerialPort::Input)) {
                error = QString("无法清空 OpenMV 串口 %1：%2").arg(name, serial.errorString());
                serial.close();
                return false;
            }
        }
        state = parameters.value("startMode") == "control" ? ControlState::Stopped : ControlState::Running;
        io.report(QString("正在连接 %1…").arg(name));
        // Let the runner finish opening before the handshake can report an error.
        QTimer::singleShot(0, &responseTimer, [this, session = ++connectionSession] {
            if (serial.isOpen() && connectionSession == session)
                request(Command::FirmwareVersion, 12);
        });
        return true;
    }

    void close() override
    {
        pollTimer.stop();
        responseTimer.stop();
        ledTimer.stop();
        if (serial.isOpen()) {
            const QSignalBlocker block(&serial);
            if (ledExchange) {
                flushWrites();
                restoreDebugTransport();
                serial.clear(QSerialPort::Input);
            }
            // Finish the in-flight reply before sending commands to release the framebuffer.
            QElapsedTimer elapsed;
            elapsed.start();
            qsizetype remaining = expected - response.size();
            while (remaining > 0) {
                remaining -= serial.readAll().size();
                const int timeLeft = 120 - int(elapsed.elapsed());
                if (remaining <= 0 || timeLeft <= 0 || !serial.waitForReadyRead(timeLeft))
                    break;
            }
            setFramebuffer(false);
            if (ownsScript) {
                writeCommand(Command::StopScript, 0);
                flushWrites();
            }
            serial.close();
        }
        expected = 0;
        shortFrames = 0;
        response.clear();
        startupOutput.clear();
        capture = {};
        nextCapture = {};
        previousCapture.reset();
        capturePhase = CapturePhase::Idle;
        configurationError.clear();
        latestJpeg.clear();
        latestImage = {};
        clearBoardPreviewStatus();
        startupClock.invalidate();
        scriptStopClock.invalidate();
        framePollClock.invalidate();
        state = ControlState::Stopped;
        framebufferEnabled = false;
        connected = false;
        captureStarted = false;
        hasImage = false;
        waitingForScript = false;
        ownsScript = false;
        failed = false;
        ledExchange.reset();
        legacyRgbInputs.fill(std::nullopt);
        rgbInput.reset();
        infraredInput.reset();
        appliedLights.reset();
        rejectedLights.reset();
        ledError.clear();
        pollAfterLed = false;
    }

    bool applyParameters(QString &error) override
    {
        if (parameters.value(cameraSource) != "builtin") {
            error = "内置采集模式才可应用相机设置。";
            return false;
        }
        if (failed || capturePhase != CapturePhase::Idle || startupClock.isValid()) {
            error = "相机正在启动或应用设置，请稍候。";
            return false;
        }
        CaptureConfiguration updated = captureConfiguration(error);
        if (updated.script.isEmpty())
            return false;
        configurationError.clear();
        if (!captureStarted || updated.script == capture.script) {
            capture = std::move(updated);
            if (connected)
                reportCaptureState();
            return true;
        }
        previousCapture = capture;
        nextCapture = std::move(updated);
        capturePhase = CapturePhase::ConfigurationQueued;
        reportCaptureState();
        if (!expected)
            schedulePoll();
        return true;
    }

    void receive(const QString &port, const Packet &packet) override
    {
        if (failed)
            return;
        if (port == openMvRgb) {
            updateLightInput(rgbInput, rgbSignal(packet, manualRgb(parameters)));
            return;
        }
        if (port == openMvInfrared) {
            updateLightInput(infraredInput, ledSignal(packet));
            return;
        }
        const int channel = openMvLegacyRgbIndex(port);
        if (channel >= 0) {
            updateLightInput(legacyRgbInputs[channel], ledSignal(packet));
            return;
        }
        const auto *control = std::get_if<ControlCommand>(&packet);
        if (port != controlPort || !control)
            return;

        switch (*control) {
        case ControlCommand::Start:
            if (state == ControlState::Stopped)
                state = ControlState::Running;
            else
                return;
            break;
        case ControlCommand::Resume:
            if (state == ControlState::Paused)
                state = ControlState::Running;
            else
                return;
            break;
        case ControlCommand::Pause:
            if (state != ControlState::Running)
                return;
            state = ControlState::Paused;
            break;
        case ControlCommand::Stop:
            state = ControlState::Stopped;
            clearFrames();
            break;
        }
        if (!connected)
            return;
        if (capturePhase != CapturePhase::Idle)
            return;
        if (state == ControlState::Running && !captureStarted) {
            beginCapture();
            return;
        }
        if (state == ControlState::Running && ownsScript
            && (waitingForScript || (!hasImage && imageOutputEnabled())))
            startupClock.start();
        reportCaptureState();
        if (!expected)
            schedulePoll();
    }

    void resetInput(const QString &port) override
    {
        const int previous = ledValue(parameters);
        if (port == openMvRgb)
            rgbInput.reset();
        else if (port == openMvInfrared)
            infraredInput.reset();
        else if (const int channel = openMvLegacyRgbIndex(port); channel >= 0)
            legacyRgbInputs[channel].reset();
        ledSettingsChanged(previous);
    }

    std::optional<Packet> currentOutput(const QString &port) const override
    {
        if (port == imagePort && !latestImage.isNull())
            return Packet{latestImage};
        if (port == jpegPort && !latestJpeg.isEmpty())
            return Packet{latestJpeg};
        return std::nullopt;
    }

private:
    bool stoppingScript() const
    {
        return capturePhase == CapturePhase::StoppingBoardScript || capturePhase == CapturePhase::StoppingForConfiguration;
    }

    bool imageOutputEnabled() const
    {
        return parameters.value(openMvFrameMode) != "off";
    }

    void clearFrames()
    {
        latestImage = {};
        latestJpeg.clear();
        hasImage = false;
        clearBoardPreviewStatus();
        if (io.clearOutput) {
            io.clearOutput(imagePort);
            io.clearOutput(jpegPort);
        }
    }

    void clearBoardPreviewStatus()
    {
        boardPreviewWait.invalidate();
        boardStatusChecked.invalidate();
        boardScriptRunning.reset();
    }

    CaptureConfiguration captureConfiguration(QString &error) const
    {
        return {openMvCaptureScript(parameters, error), parameters.value("warmUp").toInt(300)};
    }

    void parametersChanged(const QJsonObject &previous) override
    {
        ledSettingsChanged(ledValue(previous));
        if (!connected || !captureStarted || failed)
            return;
        if (previous.value(openMvFrameMode) != parameters.value(openMvFrameMode)) {
            if (!imageOutputEnabled()) {
                clearFrames();
                if (startupClock.isValid() && !waitingForScript)
                    confirmCapture();
            }
            reportCaptureState();
            if (!expected)
                schedulePoll();
        } else if (pollTimer.isActive() && previous.value("pollInterval") != parameters.value("pollInterval")) {
            schedulePoll();
        }
    }

    bool writeCommand(Command op, quint32 length, const QByteArray &body = {})
    {
        char header[6] = {0x30, char(op)};
        qToLittleEndian(length, header + 2);
        if (serial.write(header, sizeof header) != sizeof header)
            return false;
        // USBDBG expects the command header and its host-to-camera payload in separate writes.
        return body.isEmpty() || (flushWrites() && serial.write(body) == body.size());
    }

    bool flushWrites()
    {
        QElapsedTimer elapsed;
        elapsed.start();
        while (serial.bytesToWrite() > 0) {
            const int timeLeft = 80 - int(elapsed.elapsed());
            if (timeLeft <= 0 || !serial.waitForBytesWritten(timeLeft))
                return false;
        }
        return true;
    }

    bool setFramebuffer(bool enabled)
    {
        if (framebufferEnabled == enabled)
            return true;
        QByteArray setting(4, '\0');
        setting[0] = enabled ? 1 : 0;
        if (!writeCommand(Command::EnableFramebuffer, 4, setting) || !flushWrites())
            return false;
        framebufferEnabled = enabled;
        framePollClock.invalidate();
        return true;
    }

    void request(Command op, int length)
    {
        if (failed)
            return;
        command = op;
        expected = length;
        responseTimer.start(responseTimeoutMs);
        if (!writeCommand(op, length))
            fail("无法发送 OpenMV USBDBG 命令。");
    }

    void readResponse()
    {
        if (ledExchange && !failed) {
            readLedResponse(serial.readAll());
            return;
        }
        if (failed || !expected) {
            serial.readAll();
            return;
        }
        // FrameInfo reserves the JPEG buffer. Read fragments directly into it.
        const qsizetype offset = response.size();
        const auto available = serial.bytesAvailable();
        if (available > expected - offset) {
            fail("OpenMV 返回了意外的数据长度。");
            return;
        }
        if (available <= 0)
            return;
        response.resize(offset + available);
        const auto count = serial.read(response.data() + offset, available);
        if (count < 0) {
            response.resize(offset);
            fail("无法读取 OpenMV 数据。");
            return;
        }
        response.resize(offset + count);
        if (response.size() < expected) {
            if (count > 0 && command == Command::FrameData)
                responseTimer.start(frameStallTimeoutMs);
            return;
        }
        responseTimer.stop();
        expected = 0;
        QByteArray reply;
        reply.swap(response);
        handleResponse(reply);
    }

    void handleResponse(const QByteArray &data)
    {
        switch (command) {
        case Command::FirmwareVersion:
            if (readWord(data) != 4 || readWord(data, 4) > 99 || readWord(data, 8) > 99) {
                fail("此模块需要 OpenMV 4.x USBDBG 固件。");
                return;
            }
            firmware = QString("4.%1.%2").arg(readWord(data, 4)).arg(readWord(data, 8));
            request(Command::BoardInfo, 64);
            break;
        case Command::BoardInfo:
            if (!data.startsWith("OMV4P ") && !data.startsWith("OMV4R ")) {
                fail("连接的设备不是 OpenMV Cam H7 Plus。");
                return;
            }
            finishHandshake();
            break;
        case Command::ScriptRunning:
            if (stoppingScript()) {
                waitForScriptStop(readWord(data) != 0);
            } else if (capturePhase == CapturePhase::Idle) {
                boardScriptRunning = readWord(data) != 0;
                reportCaptureState();
                request(Command::OutputSize, 4);
            } else if (state == ControlState::Running && readWord(data)) {
                stopScript(CapturePhase::StoppingBoardScript);
            } else {
                capturePhase = CapturePhase::Idle;
                if (state == ControlState::Running)
                    startCapture();
                else
                    reportCaptureState();
            }
            break;
        case Command::FrameInfo: {
            const quint32 width = readWord(data);
            if (!width) {
                if (capture.script.isEmpty() && state == ControlState::Running && imageOutputEnabled()) {
                    if (!boardPreviewWait.isValid())
                        boardPreviewWait.start();
                    if (boardPreviewWait.hasExpired(boardPreviewStatusIntervalMs)
                        && (!boardStatusChecked.isValid() || boardStatusChecked.hasExpired(boardPreviewStatusIntervalMs))) {
                        boardStatusChecked.start();
                        request(Command::ScriptRunning, 4);
                        break;
                    }
                }
                request(Command::OutputSize, 4);
                return;
            }
            const quint32 height = readWord(data, 4);
            const quint32 length = readWord(data, 8);
            if (width > 2592 || !height || height > 2592 || length < 4 || length > maxFrameBytes) {
                fail("OpenMV 返回了无效的 JPEG 帧尺寸。");
                return;
            }
            frameSize = QSize(int(width), int(height));
            response.reserve(int(length));
            request(Command::FrameData, int(length));
            break;
        }
        case Command::FrameData:
            shortFrames = 0;
            if (imageOutputEnabled()
                && (capturePhase == CapturePhase::StartingConfiguration
                    || (capturePhase == CapturePhase::Idle
                        && (state == ControlState::Running || startupClock.isValid()))))
                publishFrame(data);
            request(Command::OutputSize, 4);
            break;
        case Command::OutputSize: {
            const quint32 length = readWord(data);
            if (length > maxOutputBytes)
                fail("OpenMV 返回了无效的脚本输出长度。");
            else if (length)
                request(Command::OutputData, int(length));
            else
                schedulePoll();
            break;
        }
        case Command::OutputData:
            if (state == ControlState::Running && parameters.value("scriptOutput") != "off")
                io.publish(stdoutPort, data);
            if (startupClock.isValid()) {
                startupOutput.append(data);
                if (waitingForScript && startupOutput.contains(captureReadyMessage)) {
                    waitingForScript = false;
                    if (!imageOutputEnabled())
                        confirmCapture();
                    startupOutput.clear();
                    reportCaptureState();
                }
                startupOutput = startupOutput.right(2048);
            }
            schedulePoll();
            break;
        default:
            break;
        }
    }

    void finishHandshake()
    {
        connected = true;
        if (state == ControlState::Running)
            beginCapture();
        else
            reportCaptureState();
    }

    void beginCapture()
    {
        if (capture.script.isEmpty()) {
            startCapture();
            return;
        }
        capturePhase = CapturePhase::CheckingBoardScript;
        reportCaptureState();
        request(Command::ScriptRunning, 4);
    }

    void startCapture()
    {
        if (!setFramebuffer(imageOutputEnabled())) {
            fail("无法设置 OpenMV 图像缓冲区。");
            return;
        }
        if (!capture.script.isEmpty()) {
            if (!writeCommand(Command::ExecuteScript, capture.script.size(), capture.script)) {
                fail("无法发送 OpenMV 采集脚本。");
                return;
            }
            ownsScript = true;
            waitingForScript = true;
            appliedLights = 0;
            rejectedLights.reset();
            ledError.clear();
            startupClock.start();
        }
        captureStarted = true;
        reportCaptureState();
        schedulePoll();
    }

    void restartCapture()
    {
        captureStarted = false;
        waitingForScript = false;
        hasImage = false;
        latestJpeg.clear();
        latestImage = {};
        startupOutput.clear();
        startupClock.invalidate();
        shortFrames = 0;
        stopScript(CapturePhase::StoppingForConfiguration);
    }

    void stopScript(CapturePhase phase)
    {
        capturePhase = phase;
        if (!setFramebuffer(false) || !writeCommand(Command::StopScript, 0) || !flushWrites()) {
            fail(phase == CapturePhase::StoppingBoardScript ? "无法停止 OpenMV 板载脚本。"
                                                           : "无法停止 OpenMV 内置采集脚本。");
            return;
        }
        scriptStopClock.start();
        reportCaptureState();
        // Stopping main.py can trigger a firmware soft reboot before USBDBG will reply again.
        pollTimer.start(250);
    }

    void waitForScriptStop(bool running)
    {
        if (running) {
            if (scriptStopClock.hasExpired(scriptStopTimeoutMs))
                fail(capturePhase == CapturePhase::StoppingBoardScript ? "OpenMV 板载脚本停止超时。"
                                                                       : "OpenMV 内置采集脚本停止超时。");
            else
                pollTimer.start(100);
            return;
        }
        scriptStopClock.invalidate();
        ownsScript = false;
        if (capturePhase == CapturePhase::StoppingBoardScript) {
            capturePhase = CapturePhase::Idle;
            if (state == ControlState::Running)
                startCapture();
            else
                reportCaptureState();
            return;
        }
        capture = std::move(nextCapture);
        nextCapture = {};
        capturePhase = CapturePhase::StartingConfiguration;
        startCapture();
    }

    void confirmCapture()
    {
        startupClock.invalidate();
        startupOutput.clear();
        if (capturePhase == CapturePhase::StartingConfiguration) {
            capturePhase = CapturePhase::Idle;
            previousCapture.reset();
        }
    }

    void rejectCapture(const QString &error)
    {
        if (capturePhase != CapturePhase::StartingConfiguration || !previousCapture) {
            fail(error);
            return;
        }
        configurationError = error;
        nextCapture = std::move(*previousCapture);
        previousCapture.reset();
        capturePhase = CapturePhase::ConfigurationQueued;
        reportCaptureState();
        restartCapture();
    }

    void publishFrame(const QByteArray &data)
    {
        QBuffer buffer;
        buffer.setData(data);
        buffer.open(QIODevice::ReadOnly);
        QImageReader reader(&buffer, "jpeg");
        reader.setAutoDetectImageFormat(false);
        const QImage image = reader.size() == frameSize ? reader.read() : QImage{};
        if (image.isNull()) {
            io.report("无法解码 OpenMV 图像，请确认脚本输出 JPEG 帧。");
            return;
        }
        confirmCapture();
        if (state != ControlState::Running) {
            reportCaptureState();
            return;
        }
        hasImage = true;
        clearBoardPreviewStatus();
        latestImage = image;
        latestJpeg = data;
        io.publish(imagePort, image);
        io.publish(jpegPort, data);
        reportCaptureState();
    }

    void reportCaptureState()
    {
        if (capturePhase == CapturePhase::CheckingBoardScript || capturePhase == CapturePhase::StoppingBoardScript) {
            io.report(capturePhase == CapturePhase::CheckingBoardScript ? "正在检查 OpenMV 脚本状态…"
                                                                        : "正在停止 OpenMV 板载脚本…");
            return;
        }
        if (capturePhase != CapturePhase::Idle) {
            io.report(configurationError.isEmpty() ? "正在应用相机设置…" : "正在恢复原相机设置…");
            return;
        }
        QString status;
        if (state == ControlState::Paused)
            status = "采集已暂停";
        else if (state == ControlState::Stopped)
            status = captureStarted ? "采集已停止" : "相机已连接 · 等待启动";
        else if (!imageOutputEnabled())
            status = QString("%1 · %2").arg(firmware, startupClock.isValid() ? "正在启动脚本" : "图像流已关闭");
        else if (boardScriptRunning.has_value())
            status = QString("%1 · %2")
                .arg(firmware, *boardScriptRunning ? "板载脚本运行中，暂无预览帧" : "板载脚本未运行，无预览帧");
        else if (!hasImage)
            status = QString("%1 · 正在等待图像").arg(firmware);
        else
            status = QString("%1 · %2 × %3").arg(firmware).arg(frameSize.width()).arg(frameSize.height());
        if (!configurationError.isEmpty())
            status += "\n已恢复原相机设置，面板保留本次编辑。\n" + configurationError;
        if (!ledError.isEmpty()) {
            status += "\n" + ledError;
        } else if (ownsScript && !waitingForScript && appliedLights && *appliedLights) {
            QStringList lights;
            const int color = *appliedLights & rgbBits;
            if (color)
                lights.append("RGB " + QColor::fromRgb(color).name().toUpper());
            if (*appliedLights & infraredBit)
                lights.append("红外补光");
            status += "\n板载灯 · " + lights.join("、");
        }
        io.report(status);
    }

    void schedulePoll()
    {
        pollTimer.stop();
        if (failed || ledExchange)
            return;
        if (capturePhase == CapturePhase::ConfigurationQueued) {
            restartCapture();
            return;
        }
        if (!captureStarted)
            return;
        if (!waitingForScript && !setFramebuffer(imageOutputEnabled())) {
            fail("无法设置 OpenMV 图像缓冲区。");
            return;
        }
        if (state != ControlState::Running && !startupClock.isValid() && !ledUpdatePending())
            return;
        const int timeout = minimumStartupTimeoutMs + capture.warmUp;
        if (startupClock.isValid() && startupClock.hasExpired(timeout)) {
            if (!waitingForScript && shortFrames) {
                rejectCapture("OpenMV 图像多次传输不完整，请降低 JPEG 质量或分辨率。");
                return;
            }
            const QString detail = QString::fromUtf8(startupOutput).trimmed();
            if (!detail.isEmpty())
                rejectCapture(QString("OpenMV 采集出错：%1").arg(detail));
            else if (waitingForScript)
                rejectCapture("内置采集脚本启动超时，请检查摄像头设置。");
            else
                rejectCapture("OpenMV 采集脚本已启动，相机尚未返回有效图像。");
            return;
        }
        int interval = parameters.value("pollInterval").toInt(openMvDefaultPollMs);
        if (waitingForScript)
            interval = std::max(interval, scriptStartupDelayMs - int(startupClock.elapsed()));
        else if (framePollClock.isValid()) {
            // The interval is measured between frame queries, including USB and decode time.
            interval = int(std::max<qint64>(0, interval - framePollClock.elapsed()));
        }
        pollTimer.start(interval);
    }

    void poll()
    {
        if (stoppingScript()) {
            request(Command::ScriptRunning, 4);
            return;
        }
        if (ledUpdatePending() && (!pollAfterLed || state != ControlState::Running)) {
            beginLedExchange();
            return;
        }
        pollAfterLed = false;
        if (waitingForScript || !framebufferEnabled) {
            request(Command::OutputSize, 4);
        } else {
            framePollClock.start();
            request(Command::FrameInfo, 12);
        }
    }

    int ledValue(const QJsonObject &settings) const
    {
        int color = rgbInput.value_or(manualRgb(settings));
        if (!rgbInput) {
            for (size_t index = 0; index < legacyRgbInputs.size(); ++index) {
                if (legacyRgbInputs[index]) {
                    const int component = 0xff << (16 - 8 * index);
                    color = *legacyRgbInputs[index] ? color | component : color & ~component;
                }
            }
        }
        return infraredInput.value_or(settings.value(openMvInfrared) == "on") ? color | infraredBit : color;
    }

    bool ledUpdatePending() const
    {
        const int wanted = ledValue(parameters);
        return ownsScript && captureStarted && !waitingForScript
            && wanted != appliedLights && wanted != rejectedLights;
    }

    template<typename T>
    void updateLightInput(std::optional<T> &input, std::optional<T> value)
    {
        if (!value || input == value)
            return;
        const int previous = ledValue(parameters);
        input = value;
        ledSettingsChanged(previous);
    }

    void ledSettingsChanged(int previous)
    {
        if (previous == ledValue(parameters))
            return;
        rejectedLights.reset();
        if (!expected && !pollTimer.isActive() && ledUpdatePending())
            schedulePoll();
    }

    void beginLedExchange()
    {
        // Legacy USBDBG does not deliver input to the script. Switch the same USB CDC connection
        // to data mode at a request boundary, then restore USBDBG after the script acknowledges.
        const int value = ledValue(parameters);
        ledExchange.emplace(LedExchange{value, serial.isDataTerminalReady(), {}});
        const QByteArray command = "!L" + ledWireValue(value) + '\n';
        if (!serial.setDataTerminalReady(true) || !serial.setBaudRate(dataBaud)
            || serial.write(command) != command.size()) {
            finishLedExchange(false);
            return;
        }
        ledTimer.start(ledTimeoutMs);
    }

    void readLedResponse(const QByteArray &bytes)
    {
        auto &reply = ledExchange->response;
        reply.append(bytes);
        const QByteArray ack = "+L" + ledWireValue(ledExchange->value) + '\n';
        const qsizetype index = reply.indexOf(ack);
        if (index < 0) {
            reply = reply.right(maxOutputBytes);
            return;
        }
        reply.remove(index, ack.size());
        const QByteArray scriptOutput = std::move(reply);
        finishLedExchange(true);
        if (!scriptOutput.isEmpty() && state == ControlState::Running && parameters.value("scriptOutput") != "off")
            io.publish(stdoutPort, scriptOutput);
    }

    bool restoreDebugTransport()
    {
        ledTimer.stop();
        const bool dtr = ledExchange->previousDtr;
        ledExchange.reset();
        const bool baudSet = serial.setBaudRate(debugBaud);
        const bool dtrSet = serial.setDataTerminalReady(dtr);
        return baudSet && dtrSet;
    }

    void finishLedExchange(bool acknowledged)
    {
        const int value = ledExchange->value;
        if (!restoreDebugTransport()) {
            fail("板载灯操作后无法恢复 OpenMV 图像通讯。");
            return;
        }
        if (acknowledged) {
            appliedLights = value;
            ledError.clear();
        } else {
            serial.clear(QSerialPort::Input);
            appliedLights.reset();
            rejectedLights = value;
            ledError = "相机未确认板载灯设置。";
        }
        pollAfterLed = true;
        reportCaptureState();
        schedulePoll();
    }

    void fail(const QString &error)
    {
        if (failed)
            return;
        failed = true;
        pollTimer.stop();
        responseTimer.stop();
        ledTimer.stop();
        io.fail(error);
    }

    QSerialPort serial;
    QTimer pollTimer;
    QTimer responseTimer;
    QTimer ledTimer;
    QElapsedTimer startupClock;
    QElapsedTimer scriptStopClock;
    QElapsedTimer framePollClock;
    QElapsedTimer boardPreviewWait;
    QElapsedTimer boardStatusChecked;
    QByteArray response;
    QByteArray startupOutput;
    CaptureConfiguration capture;
    CaptureConfiguration nextCapture;
    std::optional<CaptureConfiguration> previousCapture;
    CapturePhase capturePhase = CapturePhase::Idle;
    QString configurationError;
    QByteArray latestJpeg;
    QImage latestImage;
    QSize frameSize;
    QString firmware;
    std::array<std::optional<bool>, openMvLegacyRgbLeds.size()> legacyRgbInputs;
    std::optional<int> rgbInput;
    std::optional<bool> infraredInput;
    std::optional<LedExchange> ledExchange;
    std::optional<int> appliedLights;
    std::optional<int> rejectedLights;
    std::optional<bool> boardScriptRunning;
    QString ledError;
    quint64 connectionSession = 0;
    int expected = 0;
    int shortFrames = 0;
    Command command = Command::FirmwareVersion;
    ControlState state = ControlState::Stopped;
    bool framebufferEnabled = false;
    bool connected = false;
    bool captureStarted = false;
    bool hasImage = false;
    bool waitingForScript = false;
    bool ownsScript = false;
    bool failed = false;
    bool pollAfterLed = false;
};
}

bool isOpenMvPort(const QSerialPortInfo &port)
{
    return (port.vendorIdentifier() == 0x1209 && port.productIdentifier() == 0xabd1)
        || port.description().contains("OpenMV", Qt::CaseInsensitive);
}

QList<QSerialPortInfo> availableSerialPorts(bool openMvOnly)
{
    auto ports = QSerialPortInfo::availablePorts();
    if (openMvOnly)
        ports.removeIf([](const QSerialPortInfo &port) { return !isOpenMvPort(port); });
#ifdef Q_OS_MACOS
    // macOS exposes a call-out and a dial-in name for the same serial device.
    QSet<QString> names;
    for (const auto &port : std::as_const(ports))
        names.insert(port.portName());
    ports.removeIf([&names](const QSerialPortInfo &port) {
        const QString name = port.portName();
        return name.startsWith("tty.") && names.contains("cu." + name.sliced(4));
    });
#endif
    return ports;
}

ModuleDefinition openMvDefinition()
{
    ModuleDefinition definition{
        openMvType, "OpenMV4 Cam H7 Plus", "通过 USB 控制相机，输出图像帧、JPEG 字节和脚本打印内容。",
        {},
        {{imagePort, "图像", DataType::Image}, {jpegPort, "JPEG 帧", DataType::Bytes}, {stdoutPort, "脚本输出", DataType::Bytes}},
        openMvParameters(),
        [](ModuleCallbacks callbacks) -> std::unique_ptr<Module> {
            return std::make_unique<OpenMvCamera>(std::move(callbacks));
        },
    };
    definition.dynamicInputs = &cameraInputs;
    definition.manualOpen = true;
    definition.closedStatus = "相机未连接";
    return definition;
}
