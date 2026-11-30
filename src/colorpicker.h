#pragma once

#include "modules.h"
#include <array>

inline const QString colorPickerType = QStringLiteral("colorPicker");
inline const QString colorPort = QStringLiteral("color");
inline const QString colorTextPort = QStringLiteral("formatted");
inline const QString colorInputFormat = QStringLiteral("inputFormat");
inline const QString colorOutputFormat = QStringLiteral("outputFormat");

enum class ColorModel { Rgb, Hsv, Hsl };
using ColorComponents = std::array<double, 3>; // Normalized RGB or hue, saturation, level.

class ColorSelection {
public:
    void setColor(const QColor &color);
    void setComponents(ColorModel model, const ColorComponents &components);
    ColorComponents components(ColorModel model) const;
    const QColor &color() const { return rgb; }
    QString text(const QString &format) const;

private:
    QColor rgb;
    ColorComponents hsv{};
    ColorComponents hsl{};
};

ModuleDefinition colorPickerDefinition();
QColor parseColorText(QString text, QString format = {});
QString formatColorText(const QColor &color, const QString &format);
