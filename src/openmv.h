#pragma once

#include "modules.h"

class QSerialPortInfo;

inline const QString openMvType = QStringLiteral("openmv");
inline const QString openMvFrameMode = QStringLiteral("frameMode");

bool isOpenMvPort(const QSerialPortInfo &port);
ModuleDefinition openMvDefinition();
QList<ParameterDefinition> openMvParameters();
bool openMvParameterVisible(const ParameterDefinition &parameter, const QJsonObject &settings);
QByteArray openMvCaptureScript(const QJsonObject &settings, QString &error);
