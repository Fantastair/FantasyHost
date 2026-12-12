#pragma once

#include "modules.h"

#include <array>

class QSerialPortInfo;

inline const QString openMvType = QStringLiteral("openmv");
inline const QString openMvFrameMode = QStringLiteral("frameMode");
inline constexpr int openMvDefaultPollMs = 5;

struct OpenMvLed {
    const char *id;
    const char *label;
};

inline const QString openMvRgb = QStringLiteral("ledRgb");
inline const QString openMvInfrared = QStringLiteral("ledInfrared");
inline const QString openMvLegacyRgbInputs = QStringLiteral("legacyRgbInputs");

inline constexpr std::array<OpenMvLed, 3> openMvLegacyRgbLeds{{
    {"ledRed", "红灯"}, {"ledGreen", "绿灯"}, {"ledBlue", "蓝灯"},
}};

int openMvLegacyRgbIndex(const QString &port);
bool migrateOpenMvRgbSettings(QJsonObject &settings, bool hasLegacyWires);
bool isOpenMvPort(const QSerialPortInfo &port);
QList<QSerialPortInfo> availableSerialPorts(bool openMvOnly);
ModuleDefinition openMvDefinition();
QList<ParameterDefinition> openMvParameters();
bool openMvParameterVisible(const ParameterDefinition &parameter, const QJsonObject &settings);
QByteArray openMvCaptureScript(const QJsonObject &settings, QString &error);
