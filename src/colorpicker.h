#pragma once

#include "modules.h"

inline const QString colorPickerType = QStringLiteral("colorPicker");
inline const QString colorPort = QStringLiteral("color");
inline const QString colorTextPort = QStringLiteral("formatted");
inline const QString colorInputFormat = QStringLiteral("inputFormat");
inline const QString colorOutputFormat = QStringLiteral("outputFormat");

ModuleDefinition colorPickerDefinition();
QColor parseColorText(QString text, QString format = {});
QString formatColorText(const QColor &color, const QString &format);
