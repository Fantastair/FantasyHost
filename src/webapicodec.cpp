#include "webapicodec.h"

#include "waveform.h"

#include <QBuffer>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>
#include <limits>

namespace {
using Kind = WebApiFormatKind;

const QRegularExpression rgbPattern(QStringLiteral("^#[0-9A-Fa-f]{6}$"));
const QList<QString> controlNames{"start", "pause", "resume", "stop"};
const std::array<ControlCommand, 4> controlCommands{
    ControlCommand::Start, ControlCommand::Pause, ControlCommand::Resume, ControlCommand::Stop};
constexpr qint64 maxImagePixels = 16 * 1024 * 1024;

QJsonValue parseValue(const QByteArray &body)
{
    // Qt 6.5's document parser takes a top-level object or array.
    const QJsonArray values = QJsonDocument::fromJson(QByteArray("[") + body + ']').array();
    return values.size() == 1 ? values.first() : QJsonValue(QJsonValue::Undefined);
}

QByteArray encodeValue(const QJsonValue &value)
{
    const auto array = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return array.mid(1, array.size() - 2);
}

QJsonObject waveformSchema(bool singleChannel)
{
    const QJsonObject point{{"type", "array"}, {"minItems", 2}, {"maxItems", 2},
                            {"items", QJsonObject{{"type", "number"}}}};
    const QJsonObject samples{{"type", "array"}, {"maxItems", maxWebApiWaveformPoints}, {"items", point}};
    const QJsonObject channel{{"type", "object"}, {"required", QJsonArray{"samples"}},
                              {"properties", QJsonObject{{"samples", samples}}}};
    const QJsonObject channels{{"type", "array"}, {"minItems", 1},
                               {"maxItems", singleChannel ? 1 : maxScopeChannels}, {"items", channel}};
    return {{"type", "object"}, {"required", QJsonArray{"channels"}},
            {"properties", QJsonObject{{"channels", channels}}},
            {"description", "Each sample is [time in seconds, value]. Upload times must increase within each channel."}};
}

WaveformPacket decodeWaveform(const QJsonValue &value, bool singleChannel)
{
    const auto channels = value.toObject().value("channels").toArray();
    if (channels.isEmpty() || channels.size() > (singleChannel ? 1 : maxScopeChannels))
        return {};
    const double infinity = std::numeric_limits<double>::infinity();
    WaveformView range{{infinity, -infinity}, {infinity, -infinity}};
    QList<QList<QPointF>> traces;
    for (const auto &channel : channels) {
        const auto rawSamples = channel.toObject().value("samples");
        const auto samples = rawSamples.toArray();
        if (!rawSamples.isArray() || samples.size() > maxWebApiWaveformPoints)
            return {};
        QList<QPointF> trace;
        trace.reserve(samples.size());
        for (const auto &sample : samples) {
            const auto pair = sample.toArray();
            if (pair.size() != 2 || !pair[0].isDouble() || !pair[1].isDouble())
                return {};
            const double time = pair[0].toDouble();
            const double reading = pair[1].toDouble();
            if (!std::isfinite(time) || !std::isfinite(reading) || std::abs(time) > 1e100 || std::abs(reading) > 1e100
                || (!trace.isEmpty() && time <= trace.last().x()))
                return {};
            trace.append({time, reading});
            range.value.low = std::min(range.value.low, reading);
            range.value.high = std::max(range.value.high, reading);
        }
        if (!trace.isEmpty()) {
            range.time.low = std::min(range.time.low, trace.first().x());
            range.time.high = std::max(range.time.high, trace.last().x());
        }
        traces.append(std::move(trace));
    }
    if (range.time.low == infinity)
        return {};
    for (auto *axis : {&range.time, &range.value}) {
        if (axis->low == axis->high) {
            const double padding = std::max(0.5, std::abs(axis->high) * 0.01);
            axis->low -= padding;
            axis->high += padding;
        }
    }
    return WaveformViewport::fromSamples(range, std::move(traces));
}

QByteArray encodeWaveform(const WaveformViewport &waveform, int maxPoints)
{
    QJsonArray channels;
    for (int channel = 0; channel < waveform.channelCount(); ++channel) {
        const qint64 count = waveform.sampleCount(channel);
        const qint64 offset = std::max<qint64>(0, count - maxPoints);
        const auto points = waveform.readChannel(channel, offset, maxPoints);
        QJsonArray samples;
        for (const auto &point : points)
            samples.append(QJsonArray{point.x(), point.y()});
        QJsonObject series{{"channel", waveform.firstSourceChannel() + channel + 1},
                           {"sampleOffset", offset}, {"totalSamples", count}, {"samples", samples}};
        if (points.size() >= 2) {
            const double interval = points.last().x() - points[points.size() - 2].x();
            if (interval > 0 && std::isfinite(1 / interval))
                series.insert("estimatedSampleRateHz", 1 / interval);
        }
        channels.append(series);
    }
    const auto view = waveform.view();
    const QJsonObject result{{"timeRange", QJsonArray{view.time.low, view.time.high}},
                             {"valueRange", QJsonArray{view.value.low, view.value.high}},
                             {"channels", channels}};
    return QJsonDocument(result).toJson(QJsonDocument::Compact);
}
}

const QList<WebApiFormat> &webApiFormats()
{
    static const QList<WebApiFormat> formats{
        {"text", "UTF-8 文本", DataType::Bytes, "text/plain", Kind::Text},
        {"bytes", "原始字节", DataType::Bytes, "application/octet-stream", Kind::Bytes},
        {"number", "数值", DataType::Number, "application/json", Kind::Number},
        {"color", "RGB 颜色", DataType::Color, "application/json", Kind::Color},
        {"control", "启停控制", DataType::Control, "application/json", Kind::Control},
        {"jpeg", "JPEG 图像", DataType::Image, "image/jpeg", Kind::Jpeg},
        {"png", "PNG 图像", DataType::Image, "image/png", Kind::Png},
        {"waveform", "合并波形", DataType::Waveform, "application/json", Kind::Waveform},
        {"waveform-channel", "单通道波形", DataType::WaveformChannel, "application/json", Kind::WaveformChannel},
    };
    return formats;
}

const WebApiFormat *webApiFormat(const QString &id)
{
    for (const auto &format : webApiFormats()) {
        if (format.id == id)
            return &format;
    }
    return nullptr;
}

QJsonObject webApiSchema(const WebApiFormat &format)
{
    switch (format.kind) {
    case Kind::Number:
        return {{"type", "number"}};
    case Kind::Color:
        return {{"type", "string"}, {"minLength", 7}, {"maxLength", 7}, {"pattern", rgbPattern.pattern()}};
    case Kind::Control: {
        QJsonArray names;
        for (const QString &name : controlNames)
            names.append(name);
        return {{"type", "string"}, {"enum", names}};
    }
    case Kind::Waveform:
    case Kind::WaveformChannel:
        return waveformSchema(format.kind == Kind::WaveformChannel);
    default:
        return {};
    }
}

std::optional<Packet> decodeWebApiPacket(const WebApiFormat &format, const QByteArray &body, QString &error)
{
    switch (format.kind) {
    case Kind::Text:
        if (body.isValidUtf8())
            return Packet{body};
        error = "请求正文必须是有效的 UTF-8。";
        break;
    case Kind::Bytes:
        return Packet{body};
    case Kind::Number: {
        const QJsonValue number = parseValue(body);
        if (number.isDouble() && std::isfinite(number.toDouble()))
            return Packet{number.toDouble()};
        error = "请求正文必须是有限的 JSON 数值。";
        break;
    }
    case Kind::Color: {
        const auto value = parseValue(body).toString();
        if (value.size() == 7 && rgbPattern.match(value).hasMatch())
            return Packet{QColor(value)};
        error = "颜色须为 JSON 字符串 \"#RRGGBB\"。";
        break;
    }
    case Kind::Control: {
        const auto index = controlNames.indexOf(parseValue(body).toString());
        if (index >= 0)
            return Packet{controlCommands[index]};
        error = "控制命令须为 JSON 字符串 start、pause、resume 或 stop。";
        break;
    }
    case Kind::Jpeg:
    case Kind::Png: {
        QBuffer buffer;
        buffer.setData(body);
        buffer.open(QIODevice::ReadOnly);
        QImageReader reader(&buffer, format.kind == Kind::Jpeg ? "jpeg" : "png");
        reader.setAutoDetectImageFormat(false);
        const QSize size = reader.size();
        if (size.isValid() && qint64(size.width()) * size.height() <= maxImagePixels) {
            QImage image = reader.read();
            if (!image.isNull())
                return Packet{std::move(image)};
        }
        error = "图像无法解码，或像素数超过上限。";
        break;
    }
    case Kind::Waveform:
    case Kind::WaveformChannel:
        if (auto waveform = decodeWaveform(parseValue(body), format.kind == Kind::WaveformChannel))
            return Packet{std::move(waveform)};
        error = "波形格式无效。每个通道须提供按时间递增的 [秒, 值] 样本。";
        break;
    }
    return std::nullopt;
}

std::optional<QByteArray> encodeWebApiPacket(const WebApiFormat &format, const Packet &packet, int maxPoints)
{
    switch (format.kind) {
    case Kind::Text:
    case Kind::Bytes:
        if (const auto *bytes = std::get_if<QByteArray>(&packet)) {
            if (format.kind == Kind::Bytes || bytes->isValidUtf8())
                return *bytes;
        }
        break;
    case Kind::Number:
        if (const auto *number = std::get_if<double>(&packet); number && std::isfinite(*number))
            return encodeValue(*number);
        break;
    case Kind::Color:
        if (const auto *color = std::get_if<QColor>(&packet); color && color->isValid())
            return encodeValue(color->name());
        break;
    case Kind::Control:
        if (const auto *command = std::get_if<ControlCommand>(&packet)) {
            const auto position = std::find(controlCommands.cbegin(), controlCommands.cend(), *command);
            if (position != controlCommands.cend())
                return encodeValue(controlNames[std::distance(controlCommands.cbegin(), position)]);
        }
        break;
    case Kind::Jpeg:
    case Kind::Png:
        if (const auto *image = std::get_if<QImage>(&packet); image && !image->isNull()) {
            QBuffer bytes;
            bytes.open(QIODevice::WriteOnly);
            const bool jpeg = format.kind == Kind::Jpeg;
            if (image->save(&bytes, jpeg ? "JPEG" : "PNG", jpeg ? 85 : -1))
                return bytes.data();
        }
        break;
    case Kind::Waveform:
    case Kind::WaveformChannel:
        if (const auto *waveform = std::get_if<WaveformPacket>(&packet); waveform && *waveform)
            return encodeWaveform(**waveform, maxPoints);
        break;
    }
    return std::nullopt;
}
