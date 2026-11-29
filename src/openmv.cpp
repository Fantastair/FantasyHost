#include "openmv.h"

#include <QBuffer>
#include <QElapsedTimer>
#include <QImageReader>
#include <QSerialPort>
#include <QSerialPortInfo>
#include <QSignalBlocker>
#include <QTimer>
#include <QtEndian>
#include <algorithm>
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
enum class ConfigurationPhase { Idle, Queued, WaitingForStop, Starting };

struct CaptureConfiguration {
    QByteArray script;
    int warmUp = 300;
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
constexpr int restartTimeoutMs = 5000;
constexpr int scriptStartupDelayMs = 350;
const QByteArray captureReadyMessage = "FantasyHost camera ready";

quint32 readWord(const QByteArray &data, qsizetype offset = 0)
{
    return qFromLittleEndian<quint32>(data.constData() + offset);
}

class OpenMvCamera final : public Module {
public:
    explicit OpenMvCamera(ModuleCallbacks callbacks) : Module(std::move(callbacks))
    {
        pollTimer.setSingleShot(true);
        pollTimer.setTimerType(Qt::PreciseTimer);
        responseTimer.setSingleShot(true);
        serial.setReadBufferSize(maxFrameBytes);
        QObject::connect(&serial, &QSerialPort::readyRead, &serial, [this] { readResponse(); });
        QObject::connect(&serial, &QSerialPort::errorOccurred, &serial, [this](QSerialPort::SerialPortError error) {
            if (serial.isOpen() && error != QSerialPort::NoError && error != QSerialPort::TimeoutError)
                fail(QString("OpenMV 串口错误：%1").arg(serial.errorString()));
        });
        QObject::connect(&responseTimer, &QTimer::timeout, &serial, [this] {
            if (configurationPhase == ConfigurationPhase::WaitingForStop && response.isEmpty()
                && !restartClock.hasExpired(restartTimeoutMs)) {
                expected = 0;
                pollTimer.start(100);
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
        QObject::connect(&pollTimer, &QTimer::timeout, &serial, [this] {
            if (configurationPhase == ConfigurationPhase::WaitingForStop)
                request(Command::ScriptRunning, 4);
            else if (waitingForScript || !framebufferEnabled)
                request(Command::OutputSize, 4);
            else
                request(Command::FrameInfo, 12);
        });
    }

    bool open(QString &error) override
    {
        if (parameters.value(cameraSource) == "builtin") {
            capture = captureConfiguration(error);
            if (capture.script.isEmpty())
                return false;
        }
        const auto ports = QSerialPortInfo::availablePorts();
        QString name = parameters.value("port").toString().trimmed();
        if (name.isEmpty()) {
            for (const QSerialPortInfo &port : ports) {
                if (!isOpenMvPort(port))
                    continue;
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
            if (!serial.setBaudRate(921600) || !serial.open(QIODevice::ReadWrite)) {
                error = QString("无法打开 OpenMV 串口 %1：%2").arg(name, serial.errorString());
                return false;
            }
#ifdef Q_OS_WIN
            const auto handle = reinterpret_cast<HANDLE>(serial.handle());
            // Let usbser.sys batch USB packets into each read during large frame transfers.
            SetupComm(handle, 2 * maxFrameBytes, maxOutputBytes);
            COMMTIMEOUTS timeouts{};
            if (GetCommTimeouts(handle, &timeouts)) {
                timeouts.ReadIntervalTimeout = 2;
                timeouts.ReadTotalTimeoutConstant = 10;
                SetCommTimeouts(handle, &timeouts);
            }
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
        if (serial.isOpen()) {
            const QSignalBlocker block(&serial);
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
        configurationPhase = ConfigurationPhase::Idle;
        configurationError.clear();
        latestJpeg.clear();
        startupClock.invalidate();
        state = ControlState::Stopped;
        framebufferEnabled = false;
        connected = false;
        captureStarted = false;
        hasImage = false;
        waitingForScript = false;
        ownsScript = false;
        failed = false;
        io.displayImage(QImage{});
    }

    bool applyParameters(QString &error) override
    {
        if (parameters.value(cameraSource) != "builtin") {
            error = "内置采集模式才可应用相机设置。";
            return false;
        }
        if (failed || configurationPhase != ConfigurationPhase::Idle || startupClock.isValid()) {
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
        configurationPhase = ConfigurationPhase::Queued;
        reportCaptureState();
        if (!expected)
            schedulePoll();
        return true;
    }

    void receive(const QString &port, const Packet &packet) override
    {
        const auto *control = std::get_if<ControlCommand>(&packet);
        if (port != controlPort || !control || failed)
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
            latestJpeg.clear();
            hasImage = false;
            io.displayImage(QImage{});
            break;
        }
        if (!connected)
            return;
        if (configurationPhase != ConfigurationPhase::Idle)
            return;
        if (state == ControlState::Running && !captureStarted) {
            startCapture();
            return;
        }
        if (state == ControlState::Running && ownsScript
            && (waitingForScript || (!hasImage && parameters.value("frameMode") != "off")))
            startupClock.start();
        reportCaptureState();
        if (!expected)
            schedulePoll();
    }

    std::optional<Packet> currentOutput(const QString &port) const override
    {
        if (port == jpegPort && !latestJpeg.isEmpty())
            return Packet{latestJpeg};
        return std::nullopt;
    }

private:
    CaptureConfiguration captureConfiguration(QString &error) const
    {
        return {openMvCaptureScript(parameters, error), parameters.value("warmUp").toInt(300)};
    }

    void parametersChanged(const QJsonObject &previous) override
    {
        if (!connected || !captureStarted || failed)
            return;
        const auto mode = parameters.value("frameMode");
        if (previous.value("frameMode") != mode) {
            if (mode == "output" || mode == "off")
                io.displayImage(QImage{});
            if (mode == "preview" || mode == "off")
                latestJpeg.clear();
            if (mode == "off" || previous.value("frameMode") == "off")
                hasImage = false;
            if (mode == "off" && startupClock.isValid() && !waitingForScript)
                confirmCapture();
            reportCaptureState();
            if (!expected)
                schedulePoll();
        } else if (pollTimer.isActive() && previous.value("pollInterval") != parameters.value("pollInterval")) {
            schedulePoll();
        }
    }

    bool writeCommand(Command op, quint32 length, const QByteArray &body = {})
    {
        QByteArray header(6, '\0');
        header[0] = 0x30;
        header[1] = char(op);
        qToLittleEndian(length, header.data() + 2);
        if (serial.write(header) != header.size())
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
        const QByteArray bytes = serial.readAll();
        if (failed || !expected)
            return;
        response.append(bytes);
        if (response.size() < expected) {
            if (!bytes.isEmpty() && command == Command::FrameData)
                responseTimer.start(frameStallTimeoutMs);
            return;
        }
        if (response.size() > expected) {
            fail("OpenMV 返回了意外的数据长度。");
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
            if (parameters.value(cameraSource) == "builtin")
                request(Command::ScriptRunning, 4);
            else
                finishHandshake();
            break;
        case Command::ScriptRunning:
            if (configurationPhase == ConfigurationPhase::WaitingForStop)
                waitForScriptStop(readWord(data) != 0);
            else if (readWord(data))
                fail("OpenMV 已在运行脚本。请选择「板载脚本」模式或先停止该脚本。");
            else
                finishHandshake();
            break;
        case Command::FrameInfo: {
            const quint32 width = readWord(data);
            if (!width) {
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
            request(Command::FrameData, int(length));
            break;
        }
        case Command::FrameData:
            shortFrames = 0;
            if (parameters.value("frameMode") != "off"
                && (configurationPhase == ConfigurationPhase::Starting
                    || (configurationPhase == ConfigurationPhase::Idle
                        && (state == ControlState::Running || startupClock.isValid()))))
                presentFrame(data);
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
                    if (parameters.value("frameMode") == "off")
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
            startCapture();
        else
            reportCaptureState();
    }

    void startCapture()
    {
        if (!setFramebuffer(parameters.value("frameMode") != "off")) {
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
            startupClock.start();
        }
        captureStarted = true;
        reportCaptureState();
        schedulePoll();
    }

    void restartCapture()
    {
        configurationPhase = ConfigurationPhase::WaitingForStop;
        captureStarted = false;
        waitingForScript = false;
        hasImage = false;
        latestJpeg.clear();
        startupOutput.clear();
        startupClock.invalidate();
        shortFrames = 0;
        if (!setFramebuffer(false) || !writeCommand(Command::StopScript, 0) || !flushWrites()) {
            fail("无法停止 OpenMV 内置采集脚本。");
            return;
        }
        restartClock.start();
        pollTimer.start(250);
    }

    void waitForScriptStop(bool running)
    {
        if (running) {
            if (restartClock.hasExpired(restartTimeoutMs))
                fail("OpenMV 内置采集脚本停止超时。");
            else
                pollTimer.start(100);
            return;
        }
        ownsScript = false;
        capture = std::move(nextCapture);
        nextCapture = {};
        configurationPhase = ConfigurationPhase::Starting;
        startCapture();
    }

    void confirmCapture()
    {
        startupClock.invalidate();
        startupOutput.clear();
        if (configurationPhase == ConfigurationPhase::Starting) {
            configurationPhase = ConfigurationPhase::Idle;
            previousCapture.reset();
        }
    }

    void rejectCapture(const QString &error)
    {
        if (configurationPhase != ConfigurationPhase::Starting || !previousCapture) {
            fail(error);
            return;
        }
        configurationError = error;
        nextCapture = std::move(*previousCapture);
        previousCapture.reset();
        configurationPhase = ConfigurationPhase::Queued;
        reportCaptureState();
        restartCapture();
    }

    void presentFrame(const QByteArray &data)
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
        const QJsonValue mode = parameters.value("frameMode");
        if (mode != "output")
            io.displayImage(image);
        if (mode != "preview") {
            latestJpeg = data;
            io.publish(jpegPort, data);
        }
        reportCaptureState();
    }

    void reportCaptureState()
    {
        if (configurationPhase != ConfigurationPhase::Idle) {
            io.report(configurationError.isEmpty() ? "正在应用相机设置…" : "正在恢复原相机设置…");
            return;
        }
        QString status;
        if (state == ControlState::Paused)
            status = "采集已暂停";
        else if (state == ControlState::Stopped)
            status = captureStarted ? "采集已停止" : "相机已连接 · 等待启动";
        else if (parameters.value("frameMode") == "off")
            status = QString("%1 · %2").arg(firmware, startupClock.isValid() ? "正在启动脚本" : "图像流已关闭");
        else if (!hasImage)
            status = QString("%1 · 正在等待图像").arg(firmware);
        else
            status = QString("%1 · %2 × %3").arg(firmware).arg(frameSize.width()).arg(frameSize.height());
        if (!configurationError.isEmpty())
            status += "\n已恢复原相机设置，面板保留本次编辑。\n" + configurationError;
        io.report(status);
    }

    void schedulePoll()
    {
        pollTimer.stop();
        if (failed)
            return;
        if (configurationPhase == ConfigurationPhase::Queued) {
            restartCapture();
            return;
        }
        if (!captureStarted)
            return;
        if (!waitingForScript && !setFramebuffer(parameters.value("frameMode") != "off")) {
            fail("无法设置 OpenMV 图像缓冲区。");
            return;
        }
        if (state != ControlState::Running && !startupClock.isValid())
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
        int interval = parameters.value("pollInterval").toInt(33);
        if (waitingForScript)
            interval = std::max(interval, scriptStartupDelayMs - int(startupClock.elapsed()));
        pollTimer.start(interval);
    }

    void fail(const QString &error)
    {
        if (failed)
            return;
        failed = true;
        pollTimer.stop();
        responseTimer.stop();
        io.fail(error);
    }

    QSerialPort serial;
    QTimer pollTimer;
    QTimer responseTimer;
    QElapsedTimer startupClock;
    QElapsedTimer restartClock;
    QByteArray response;
    QByteArray startupOutput;
    CaptureConfiguration capture;
    CaptureConfiguration nextCapture;
    std::optional<CaptureConfiguration> previousCapture;
    ConfigurationPhase configurationPhase = ConfigurationPhase::Idle;
    QString configurationError;
    QByteArray latestJpeg;
    QSize frameSize;
    QString firmware;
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
};
}

bool isOpenMvPort(const QSerialPortInfo &port)
{
    return (port.vendorIdentifier() == 0x1209 && port.productIdentifier() == 0xabd1)
        || port.description().contains("OpenMV", Qt::CaseInsensitive);
}

ModuleDefinition openMvDefinition()
{
    ModuleDefinition definition{
        "openmv", "OpenMV4 Cam H7 Plus", "通过 USB 预览相机图像并输出 JPEG 帧和脚本打印内容。",
        {{controlPort, "控制", DataType::Control}},
        {{jpegPort, "JPEG 帧", DataType::Bytes}, {stdoutPort, "脚本输出", DataType::Bytes}},
        openMvParameters(),
        [](ModuleCallbacks callbacks) -> std::unique_ptr<Module> {
            return std::make_unique<OpenMvCamera>(std::move(callbacks));
        },
    };
    definition.manualOpen = true;
    definition.displaysImage = true;
    definition.closedStatus = "相机未连接";
    return definition;
}
