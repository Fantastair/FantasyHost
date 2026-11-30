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

QString formatHsx(const QString &format, const ColorComponents &components)
{
    return QString("%1(%2, %3%, %4%)").arg(format, formatComponent(components[0] * 360),
        formatComponent(components[1] * 100), formatComponent(components[2] * 100));
}
}

void ColorSelection::setColor(const QColor &color)
{
    rgb = QColor::fromRgb(color.rgb());
    const QColor hsvColor = color.toHsv();
    const QColor hslColor = color.toHsl();
    const double hue = color.spec() == QColor::Hsl ? hslColor.hslHueF() : hsvColor.hsvHueF();
    if (hue >= 0)
        hsv[0] = hsl[0] = hue;

    hsv[2] = hsvColor.valueF();
    hsl[2] = hslColor.lightnessF();
    // Black in HSV and black/white in HSL do not encode saturation in RGB.
    if (hsv[2] > 0 || color.spec() == QColor::Hsv)
        hsv[1] = hsvColor.hsvSaturationF();
    if ((hsl[2] > 0 && hsl[2] < 1) || color.spec() == QColor::Hsl)
        hsl[1] = hslColor.hslSaturationF();
    if (hsv[2] == 0 && color.spec() == QColor::Hsl)
        hsv[1] = hsl[1];
    else if (hsl[2] == 0 && color.spec() == QColor::Hsv)
        hsl[1] = hsv[1];
}

void ColorSelection::setComponents(ColorModel model, const ColorComponents &values)
{
    if (model == ColorModel::Rgb) {
        setColor(QColor(qRound(values[0] * 255), qRound(values[1] * 255), qRound(values[2] * 255)));
        return;
    }
    const double hue = std::fmod(values[0], 1.0);
    if (model == ColorModel::Hsv) {
        setColor(QColor::fromHsvF(hue, values[1], values[2]));
        hsv = values;
    } else {
        setColor(QColor::fromHslF(hue, values[1], values[2]));
        hsl = values;
    }
    hsv[0] = hsl[0] = values[0];
}

ColorComponents ColorSelection::components(ColorModel model) const
{
    if (model == ColorModel::Hsv)
        return hsv;
    if (model == ColorModel::Hsl)
        return hsl;
    return {rgb.redF(), rgb.greenF(), rgb.blueF()};
}

QString ColorSelection::text(const QString &format) const
{
    if (format == "hsv")
        return formatHsx(format, hsv);
    if (format == "hsl")
        return formatHsx(format, hsl);
    return formatColorText(rgb, format);
}

ModuleDefinition colorPickerDefinition()
{
    const QList<ParameterChoice> formats{
        {"hex", "HEX (#RRGGBB)"}, {"rgb", "RGB"}, {"hsv", "HSV"},
        {"hsl", "HSL"}, {"packed", "打包 RGB (0xRRGGBB)"},
    };
    return {colorPickerType, "颜色选择器", "在画布上用色板或 RGB、HSV、HSL 分量滑块调色。", {},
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
    return format == "hsv" ? QColor::fromHsvF(h, *saturation / 100, *level / 100)
                           : QColor::fromHslF(h, *saturation / 100, *level / 100);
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
        return formatHsx(format, {std::max(qreal(0), hue), saturation, level});
    }
    return color.name().toUpper();
}
