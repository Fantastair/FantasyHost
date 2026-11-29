#pragma once

#include "modules.h"

class QSerialPortInfo;

bool isOpenMvPort(const QSerialPortInfo &port);
ModuleDefinition openMvDefinition();
QList<ParameterDefinition> openMvParameters();
bool openMvParameterVisible(const ParameterDefinition &parameter, const QJsonObject &settings);
QByteArray openMvCaptureScript(const QJsonObject &settings, QString &error);
