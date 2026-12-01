#pragma once

#include "modules.h"

inline const QString fileModuleType = QStringLiteral("file");
inline const QString filePathParameter = QStringLiteral("path");
inline const QString fileWritePort = QStringLiteral("write");
inline const QString fileReadPort = QStringLiteral("read");
inline const QString fileDestinationPort = QStringLiteral("fileDestination");

ModuleDefinition fileDefinition();
