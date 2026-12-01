#pragma once

#include <QString>

struct ModuleDefinition;

inline const QString formattedTextType = QStringLiteral("text");
inline const QString textDisplayType = QStringLiteral("textDisplay");
inline const QString textInputPort = QStringLiteral("input");

ModuleDefinition formattedTextDefinition();
ModuleDefinition textDisplayDefinition();
