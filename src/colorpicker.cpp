#include "colorpicker.h"

#include <QRegularExpression>
#include <QStringList>
#include <algorithm>
#include <cmath>

namespace {
constexpr quint32 maxPackedRgb = 0xffffff;

class ColorPicker final : public Module {
public:
    explicit ColorPicker(ModuleCallbacks callbacks) : Module(std::move(callbacks)) {}

    std::optional<Packet> currentOutput(const QString &port) const override
    {
        const QColor color(parameters.value(colorPort).toString());
        if (!color.isValid())
            return std::nullopt;
        if (port == colorPort)
            return Packet{color};
        if (port == colorTextPort)
            return Packet{formatColorText(color, parameters.value(colorOutputFormat).toString()).toUtf8()};
        return std::nullopt;
    }

private:
    void parametersChanged(const QJsonObject &previous) override
    {
        const bool colorChanged = previous.value(colorPort) != parameters.value(colorPort);
        if (colorChanged) {
            if (const auto color = currentOutput(colorPort)) {
                io.report(std::get<QColor>(*color).name().toUpper());
                io.publish(colorPort, *color);
            }
        }
        if (colorChanged || previous.value(colorOutputFormat) != parameters.value(colorOutputFormat)) {
            if (const auto text = currentOutput(colorTextPort))
                io.publish(colorTextPort, *text);
        }
    }
};

std::optional<double> colorComponent(QString text, double maximum, bool percentage = false)
{
    text = text.trimmed();
    if (percentage && text.endsWith('%'))
        text.chop(1);
    bool ok = false;
    const double value = text.toDouble(&ok);
    if (!ok || !std::isfinite(value) || value < 0 || value > maximum)
        return std::nullopt;
    return value;
}

QString formatComponent(double value)
{
    QString text = QString::number(value, 'f', 2);
    while (text.endsWith('0'))
        text.chop(1);
    if (text.endsWith('.'))
        text.chop(1);
    return text;
}
}

ModuleDefinition colorPickerDefinition()
{
    const QList<ParameterChoice> formats{
        {"hex", "HEX (#RRGGBB)"}, {"rgb", "RGB"}, {"hsv", "HSV"},
        {"hsl", "HSL"}, {"packed", "打包 RGB (0xRRGGBB)"},
    };
    return {colorPickerType, "颜色选择器", "在画布的色带和色板上拖动，实时输出颜色。", {},
        {{colorPort, "颜色", DataType::Color}, {colorTextPort, "格式化文本", DataType::Bytes}}, {
            {colorInputFormat, "输入格式", ParameterKind::Choice, "hex", 0, 0, 0, true, false, formats},
            {colorPort, "颜色值", ParameterKind::Color, "#4285f4", 0, 0, 0, true},
            {colorOutputFormat, "文本输出格式", ParameterKind::Choice, "hex", 0, 0, 0, true, false, formats},
        }, [](ModuleCallbacks callbacks) -> std::unique_ptr<Module> {
            return std::make_unique<ColorPicker>(std::move(callbacks));
        }};
}

QColor parseColorText(QString text, QString format)
{
    text = text.trimmed().toLower();
    if (text.startsWith('#'))
        return text.size() == 4 || text.size() == 7 ? QColor(text) : QColor{};
    if (text.startsWith("0x") || format == "packed") {
        const bool hexadecimal = text.startsWith("0x");
        bool ok = false;
        const quint32 value = hexadecimal ? text.sliced(2).toUInt(&ok, 16) : text.toUInt(&ok, 10);
        if (ok && value <= maxPackedRgb)
            return QColor::fromRgb(value);
        if (hexadecimal)
            return {};
    }

    static const QRegularExpression function(R"(^(rgb|hsv|hsl)\s*\(([^()]*)\)$)");
    const auto match = function.match(text);
    if (match.hasMatch()) {
        format = match.captured(1);
        text = match.captured(2);
    }
    if (format == "hex" && text.size() == 6)
        return QColor('#' + text);
    if (format != "rgb" && format != "hsv" && format != "hsl")
        return {};

    const QStringList parts = text.split(',');
    if (parts.size() != 3)
        return {};
    if (format == "rgb") {
        const auto red = colorComponent(parts[0], 255);
        const auto green = colorComponent(parts[1], 255);
        const auto blue = colorComponent(parts[2], 255);
        if (red && green && blue)
            return QColor(qRound(*red), qRound(*green), qRound(*blue));
        return {};
    }
    const auto hue = colorComponent(parts[0], 360);
    const auto saturation = colorComponent(parts[1], 100, true);
    const auto level = colorComponent(parts[2], 100, true);
    if (!hue || !saturation || !level)
        return {};
    const double h = std::fmod(*hue, 360) / 360;
    return format == "hsv" ? QColor::fromHsvF(h, *saturation / 100, *level / 100).toRgb()
                           : QColor::fromHslF(h, *saturation / 100, *level / 100).toRgb();
}

QString formatColorText(const QColor &color, const QString &format)
{
    if (format == "packed")
        return "0x" + color.name().sliced(1).toUpper();
    if (format == "rgb")
        return QString("rgb(%1, %2, %3)").arg(color.red()).arg(color.green()).arg(color.blue());
    if (format == "hsv" || format == "hsl") {
        const bool hsv = format == "hsv";
        const qreal hue = hsv ? color.hsvHueF() : color.hslHueF();
        const qreal saturation = hsv ? color.hsvSaturationF() : color.hslSaturationF();
        const qreal level = hsv ? color.valueF() : color.lightnessF();
        return QString("%1(%2, %3%, %4%)").arg(format, formatComponent(std::max(qreal(0), hue) * 360),
            formatComponent(saturation * 100), formatComponent(level * 100));
    }
    return color.name().toUpper();
}
