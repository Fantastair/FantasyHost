#pragma once

#include "modules.h"

#include <QSizeF>

inline const QString imageViewerType = QStringLiteral("imageViewer");
inline const QSizeF imageViewerDefaultSize(360, 353);

ModuleDefinition imageViewerDefinition();
