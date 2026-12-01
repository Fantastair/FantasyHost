#include "textdisplay.h"

#include "filemodule.h"
#include "modules.h"

#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHash>
#include <QSet>
#include <QStringConverter>
#include <QtConcurrentRun>
#include <algorithm>
#include <iterator>
#include <map>

namespace {
constexpr qsizetype maxTemplateLength = 16 * 1024;
constexpr qsizetype maxDisplayLength = 32 * 1024;
const QString templateKey = QStringLiteral("template");

class TextTemplate {
public:
    explicit TextTemplate(QStringView source = {})
    {
        QSet<QString> seen;
        QString literal;
        for (qsizetype i = 0; i < source.size();) {
            const QChar ch = source[i];
            if ((ch == '{' || ch == '}') && i + 1 < source.size() && source[i + 1] == ch) {
                literal += ch;
                i += 2;
                continue;
            }
            if (ch == '{') {
                qsizetype end = i + 1;
                while (end < source.size() && source[end] != '{' && source[end] != '}' && source[end] != '\n' && source[end] != '\r')
                    ++end;
                if (end < source.size() && source[end] == '}') {
                    const QStringView candidate = source.sliced(i + 1, end - i - 1);
                    const qsizetype equal = candidate.indexOf('=');
                    const QStringView identifier = (equal < 0 ? candidate : candidate.first(equal)).trimmed();
                    if (isName(identifier)) {
                        if (!literal.isEmpty()) {
                            parts.append({std::move(literal), {}});
                            literal.clear();
                        }
                        const QString name = identifier.toString();
                        if (equal >= 0) {
                            if (!constants.contains(name))
                                outputs.append(name);
                            constants.insert(name, candidate.sliced(equal + 1).trimmed().toString());
                        } else if (!seen.contains(name)) {
                            seen.insert(name);
                            names.append(name);
                        }
                        parts.append({source.sliced(i, end - i + 1).toString(), name});
                        i = end + 1;
                        continue;
                    }
                }
            }
            literal += ch;
            ++i;
        }
        if (!literal.isEmpty())
            parts.append({std::move(literal), {}});
        names.removeIf([this](const QString &name) { return constants.contains(name); });
    }

    const QList<QString> &placeholders() const { return names; }
    const QList<QString> &constantNames() const { return outputs; }
    const QHash<QString, QString> &constantValues() const { return constants; }

    QString render(const QHash<QString, QString> &values) const
    {
        QString result;
        for (const Part &part : parts) {
            const auto constant = constants.constFind(part.name);
            const auto value = values.constFind(part.name);
            const QString &segment = constant != constants.cend() ? constant.value()
                : value != values.cend() ? value.value() : part.text;
            const qsizetype room = maxDisplayLength - result.size();
            if (segment.size() <= room) {
                result += segment;
                continue;
            }
            result += QStringView(segment).first(room);
            result.chop(1);
            if (!result.isEmpty() && result.back().isHighSurrogate())
                result.chop(1);
            result += QChar(0x2026);
            break;
        }
        return result;
    }

private:
    static bool isName(QStringView name)
    {
        return !name.isEmpty() && std::all_of(name.cbegin(), name.cend(), [](QChar ch) {
            return ch.isLetterOrNumber() || ch == '_' || ch == '.' || ch == '-';
        });
    }

    struct Part { QString text; QString name; };
    QList<Part> parts;
    QList<QString> names;
    QList<QString> outputs;
    QHash<QString, QString> constants;
};

class FormattedText final : public Module {
public:
    explicit FormattedText(ModuleCallbacks callbacks) : Module(std::move(callbacks)) {}

    std::optional<Packet> currentOutput(const QString &port) const override
    {
        const auto &constants = format.constantValues();
        const auto value = constants.constFind(port);
        if (value == constants.cend())
            return std::nullopt;
        return Packet{value->toUtf8()};
    }

    void receive(const QString &port, const Packet &packet) override
    {
        if (!ports.contains(port))
            return;
        QString value;
        if (const auto *bytes = std::get_if<QByteArray>(&packet)) {
            QStringDecoder &decoder = decoders.try_emplace(port, QStringDecoder::Utf8).first->second;
            value = decoder(*bytes);
            if (value.isEmpty() && !bytes->isEmpty())
                return;
        } else if (const auto *number = std::get_if<double>(&packet)) {
            decoders.erase(port);
            value = QString::number(*number, 'g', 15);
        } else if (const auto *color = std::get_if<QColor>(&packet); color && color->isValid()) {
            decoders.erase(port);
            value = color->name().toUpper();
        } else
            return;
        if (value.size() > maxDisplayLength + 1)
            value.truncate(maxDisplayLength + 1);
        const auto previous = values.constFind(port);
        if (previous == values.cend() || previous.value() != value) {
            values.insert(port, std::move(value));
            publishText();
        }
    }

    void resetInput(const QString &port) override
    {
        decoders.erase(port);
        if (values.remove(port))
            publishText();
    }

private:
    void parametersChanged(const QJsonObject &) override
    {
        const auto previousConstants = format.constantValues();
        const QString text = parameters.value(templateKey).toString();
        format = TextTemplate(text);
        const auto &names = format.placeholders();
        ports = QSet<QString>(names.cbegin(), names.cend());
        for (auto it = values.begin(); it != values.end();)
            it = ports.contains(it.key()) ? std::next(it) : values.erase(it);
        for (auto it = decoders.begin(); it != decoders.end();)
            it = ports.contains(it->first) ? std::next(it) : decoders.erase(it);
        publishText();
        if (io.publish) {
            const auto &constants = format.constantValues();
            for (const QString &name : format.constantNames()) {
                const QString &value = constants.constFind(name).value();
                const auto previous = previousConstants.constFind(name);
                if (previous == previousConstants.cend() || previous.value() != value)
                    io.publish(name, value.toUtf8());
            }
        }
    }

    void publishText() const { io.displayText(format.render(values)); }

    TextTemplate format;
    QSet<QString> ports;
    QHash<QString, QString> values;
    std::map<QString, QStringDecoder> decoders;
};

struct TextFile {
    QString contents;
    QString error;
    bool truncated = false;
};

TextFile readTextFile(const QString &path)
{
    constexpr qint64 maxBytes = 256 * 1024;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {{}, file.errorString()};
    QByteArray bytes = file.read(maxBytes + 1);
    if (file.error() != QFile::NoError)
        return {{}, file.errorString()};
    const bool truncated = bytes.size() > maxBytes;
    if (truncated)
        bytes.chop(1);
    QStringDecoder decoder(QStringConverter::encodingForData(bytes).value_or(QStringConverter::Utf8));
    QString text = decoder(bytes);
    if (truncated)
        text += QStringLiteral("\n…");
    return {std::move(text), {}, truncated};
}

class TextDisplay final : public Module {
public:
    explicit TextDisplay(ModuleCallbacks callbacks) : Module(std::move(callbacks))
    {
        QObject::connect(&fileText, &QFutureWatcher<TextFile>::finished, &fileText, [this] {
            if (path.isEmpty() || fileText.future().resultCount() == 0)
                return;
            const TextFile result = fileText.result();
            const QString name = QFileInfo(path).fileName();
            if (!result.error.isEmpty()) {
                io.report(QString("无法读取 %1：%2").arg(name, result.error));
                return;
            }
            io.displayText(result.contents);
            io.report(result.truncated ? QString("%1 · 前 256 KiB").arg(name)
                : result.contents.isEmpty() ? QString("%1 · 空文件").arg(name) : name);
        });
    }

    void receive(const QString &port, const Packet &packet) override
    {
        if (port != textInputPort)
            return;
        if (const auto *reference = std::get_if<FileReference>(&packet)) {
            loadFile(reference->path);
            return;
        }
        const auto *bytes = std::get_if<QByteArray>(&packet);
        if (!bytes)
            return;
        const QString decoded = decoder(*bytes);
        if (decoded.isEmpty())
            return;
        liveText += decoded;
        if (liveText.size() > maxDisplayLength) {
            liveText.remove(0, liveText.size() - maxDisplayLength);
            if (liveText.front().isLowSurrogate())
                liveText.remove(0, 1);
        }
        io.displayText(liveText);
        io.report("实时文本");
    }

    void resetInput(const QString &port) override
    {
        if (port != textInputPort)
            return;
        if (!path.isEmpty()) {
            path.clear();
            fileText.setFuture(QFuture<TextFile>{});
        }
        liveText.clear();
        decoder.resetState();
        io.displayText({});
        io.report("等待输入");
    }

private:
    void loadFile(const QString &nextPath)
    {
        if (nextPath == path)
            return;
        if (nextPath.isEmpty()) {
            resetInput(textInputPort);
            return;
        }
        path = nextPath;
        io.displayText({});
        io.report(QString("正在读取 %1…").arg(QFileInfo(path).fileName()));
        fileText.setFuture(QtConcurrent::run(readTextFile, nextPath));
    }

    QString path;
    QString liveText;
    QStringDecoder decoder{QStringConverter::Utf8};
    QFutureWatcher<TextFile> fileText;
};

QList<PortDefinition> textInputs(const QJsonObject &parameters)
{
    const QString source = parameters.value(templateKey).toString();
    const TextTemplate format(source);
    QList<PortDefinition> inputs;
    for (const QString &name : format.placeholders())
        inputs.append({name, name, DataType::Any});
    return inputs;
}

QList<PortDefinition> textOutputs(const QJsonObject &parameters)
{
    const QString source = parameters.value(templateKey).toString();
    const TextTemplate format(source);
    QList<PortDefinition> outputs;
    for (const QString &name : format.constantNames())
        outputs.append({name, name, DataType::Bytes});
    return outputs;
}
}

ModuleDefinition formattedTextDefinition()
{
    return {formattedTextType, "格式化文本", "用 {name} 显示输入，用 {value=42} 输出常量。", {}, {}, {
        {templateKey, "文本模板", ParameterKind::TextTemplate, "{value}", 0, maxTemplateLength, 0, true, true, {}},
    }, [](ModuleCallbacks callbacks) -> std::unique_ptr<Module> {
        return std::make_unique<FormattedText>(std::move(callbacks));
    }, &textInputs, false, false, true, false, &textOutputs};
}

ModuleDefinition textDisplayDefinition()
{
    ModuleDefinition definition{
        textDisplayType, "文本显示", "显示 UTF-8 文本流或绑定的纯文本文件。",
        {{textInputPort, "输入", DataType::Bytes, true}}, {}, {},
        [](ModuleCallbacks callbacks) -> std::unique_ptr<Module> {
            return std::make_unique<TextDisplay>(std::move(callbacks));
        },
    };
    definition.displaysPlainText = true;
    return definition;
}
