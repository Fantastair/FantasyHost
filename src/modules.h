#pragma once

#include <QByteArray>
#include <QColor>
#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <variant>

class WaveformViewport;
struct SpectrumFrame;

enum class DataType { Bytes, Number, Waveform, WaveformChannel, Any, Control, Image, ImageOrBytes, Switch, Color, FileRead, FileWrite };
enum class ParameterKind { Number, SerialPort, Choice, TextTemplate, Color, Path, WebApiRoutes };
enum class ControlCommand { Start, Pause, Resume, Stop };
enum class ControlAction { RunStop, PauseResume };
enum class ControlState { Stopped, Running, Paused };
struct FileReference {
    QString path;
};
using WaveformPacket = std::shared_ptr<const WaveformViewport>;
using Packet = std::variant<QByteArray, double, WaveformPacket, ControlCommand, QImage, QColor, FileReference>;
inline const QString waveformViewportPort = QStringLiteral("viewport");
inline const QString controlPort = QStringLiteral("control");
inline const QString imagePort = QStringLiteral("image");
QString channelPortId(int channel);
int channelPortIndex(const QString &id);
bool hasPauseControl(const QJsonObject &parameters);
std::optional<ControlCommand> controlCommandFor(ControlAction action, ControlState state);
QString controlCommandLabel(ControlCommand command);
QString controlStateLabel(ControlState state);

struct PortDefinition {
    QString id;
    QString label;
    DataType type;
    bool acceptsFile = false;
    bool operator==(const PortDefinition &other) const
    {
        return id == other.id && label == other.label && type == other.type && acceptsFile == other.acceptsFile;
    }
};

struct ParameterChoice {
    QString value;
    QString label;
};

struct ParameterDefinition {
    QString id;
    QString label;
    ParameterKind kind;
    QJsonValue initial;
    double minimum = 0;
    double maximum = 0;
    int decimals = 0;
    bool live = false;
    bool affectsPorts = false;
    QList<ParameterChoice> choices;
    QString section;
};

struct ModuleCallbacks {
    std::function<void(const QString &, const Packet &)> publish;
    std::function<void(const QString &)> report;
    std::function<void(int, const QList<double> &)> samples;
    std::function<void(const QByteArray &)> received;
    std::function<void(const QString &)> fail;
    std::function<void(const QString &)> displayText;
    std::function<void(const SpectrumFrame &)> displaySpectrum;
    std::function<void(const QImage &)> displayImage;
    std::function<void(const QString &)> clearOutput;
    std::function<void(const QString &)> recordingFileSource;
    std::function<void(const QString &)> recordingFileDestination;
};

class Module {
public:
    virtual ~Module() = default;
    virtual bool open(QString &) { return true; }
    virtual void close() {}
    virtual bool applyParameters(QString &) { return false; }
    virtual void receive(const QString &, const Packet &) {}
    virtual void resetInput(const QString &) {}
    virtual std::optional<Packet> currentOutput(const QString &) const { return std::nullopt; }
    virtual std::optional<FileReference> fileReference() const { return std::nullopt; }
    // A writer receives its destination from the file module connected to this output.
    virtual void setFileDestination(const QString &, const std::optional<FileReference> &) {}
    virtual bool sendManual(const QString &, QString &error) { error = "此模块不支持手动发送。"; return false; }
    virtual bool triggerControl(ControlCommand) { return false; }
    virtual ControlState controlState() const { return ControlState::Stopped; }
    void setParameters(const QJsonObject &values);

protected:
    explicit Module(ModuleCallbacks callbacks) : io(std::move(callbacks)) {}
    virtual void parametersChanged(const QJsonObject &) {}
    QJsonObject parameters;
    ModuleCallbacks io;
};

struct ModuleDefinition {
    QString id;
    QString name;
    QString description;
    QList<PortDefinition> inputs;
    QList<PortDefinition> outputs;
    QList<ParameterDefinition> parameters;
    std::unique_ptr<Module> (*create)(ModuleCallbacks) = nullptr;
    QList<PortDefinition> (*dynamicInputs)(const QJsonObject &) = nullptr;
    bool scope = false;
    bool manualOpen = false;
    bool displaysText = false;
    bool recordsWaveform = false;
    QList<PortDefinition> (*dynamicOutputs)(const QJsonObject &) = nullptr;
    bool displaysSpectrum = false;
    bool displaysImage = false;
    QString closedStatus = QStringLiteral("串口已关闭");
    bool displaysPlainText = false;

    bool resizable() const { return scope || recordsWaveform || displaysSpectrum || displaysImage || displaysPlainText; }
};

// Register on the startup thread before the first module lookup or MainWindow construction.
bool registerModule(ModuleDefinition definition, QString &error);
const QList<ModuleDefinition> &moduleDefinitions();
const ModuleDefinition *moduleDefinition(const QString &id);
QJsonObject moduleDefaultParameters(const ModuleDefinition &module);
QList<PortDefinition> modulePorts(const ModuleDefinition &module, const QJsonObject &parameters, bool output);
std::optional<PortDefinition> portDefinition(const ModuleDefinition &module, const QJsonObject &parameters,
                                             bool output, const QString &id);
const ParameterDefinition *parameterDefinition(const ModuleDefinition &module, const QString &id);
bool acceptsParameter(const ParameterDefinition &parameter, const QJsonValue &value);
std::optional<QByteArray> encodeSerialInput(const QString &text, const QJsonObject &parameters, QString &error);
QString formatSerialOutput(const QByteArray &bytes, bool hex);
