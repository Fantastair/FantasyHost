#pragma once

#include "webapi.h"

inline constexpr int maxWebApiWaveformPoints = 4096;

enum class WebApiFormatKind { Text, Bytes, Number, Color, Control, Jpeg, Png, Waveform, WaveformChannel };

struct WebApiFormat {
    QString id;
    QString label;
    DataType portType;
    const char *mediaType;
    WebApiFormatKind kind;
};

const QList<WebApiFormat> &webApiFormats();
const WebApiFormat *webApiFormat(const QString &id);
QJsonObject webApiSchema(const WebApiFormat &format);
std::optional<Packet> decodeWebApiPacket(const WebApiFormat &format, const QByteArray &body, QString &error);
std::optional<QByteArray> encodeWebApiPacket(const WebApiFormat &format, const Packet &packet, int maxPoints);
