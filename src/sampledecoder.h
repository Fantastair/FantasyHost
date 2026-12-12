#pragma once

#include "scope.h"

#include <QByteArray>
#include <QtEndian>
#include <cmath>
#include <cstring>
#include <utility>

// One decoder per input port. Only an incomplete frame survives between packets.
class SampleDecoder {
public:
    using Frame = std::array<double, maxScopeChannels>;

    static bool validSample(double value) { return std::isfinite(value) && std::abs(value) <= 1e100; }

    template<typename Consumer>
    qint64 decode(const QByteArray &bytes, const QString &format, int width, qsizetype lineLimit, Consumer consume)
    {
        Q_ASSERT(width > 0 && width <= maxScopeChannels);
        qint64 invalid = 0;
        if (format == "text") {
            for (char byte : bytes) {
                if (byte == '\n') {
                    if (!discardLine && !parseLine(std::move(tail), width, consume))
                        ++invalid;
                    tail.clear();
                    discardLine = false;
                } else if (!discardLine) {
                    if (tail.size() < lineLimit) {
                        tail.append(byte);
                    } else {
                        ++invalid;
                        tail.clear();
                        discardLine = true;
                    }
                }
            }
            return invalid;
        }

        const bool byteFormat = format == "u8";
        const bool floatFormat = format == "f32le";
        const bool unsignedFormat = format == "u16le";
        const int sampleBytes = byteFormat ? 1 : floatFormat ? 4 : 2;
        const int frameBytes = sampleBytes * width;
        const QByteArray block = tail.isEmpty() ? bytes : tail + bytes;
        qsizetype offset = 0;
        for (; offset + frameBytes <= block.size(); offset += frameBytes) {
            Frame frame{};
            bool valid = true;
            for (int i = 0; i < width; ++i) {
                const char *sample = block.constData() + offset + sampleBytes * i;
                if (byteFormat) {
                    frame[i] = static_cast<quint8>(*sample);
                } else if (floatFormat) {
                    const quint32 bits = qFromLittleEndian<quint32>(sample);
                    float value;
                    static_assert(sizeof(value) == sizeof(bits));
                    std::memcpy(&value, &bits, sizeof(value));
                    if (!validSample(value)) {
                        valid = false;
                        break;
                    }
                    frame[i] = value;
                } else if (unsignedFormat) {
                    frame[i] = qFromLittleEndian<quint16>(sample);
                } else {
                    frame[i] = qFromLittleEndian<qint16>(sample);
                }
            }
            if (valid)
                consume(frame);
            else
                ++invalid;
        }
        tail = block.sliced(offset);
        return invalid;
    }

private:
    template<typename Consumer>
    static bool parseLine(QByteArray line, int width, Consumer consume)
    {
        line = line.trimmed();
        if (line.isEmpty())
            return true;
        line.replace(';', ',');
        const QList<QByteArray> fields = line.contains(',') ? line.split(',') : line.simplified().split(' ');
        if (fields.size() != width)
            return false;
        Frame frame{};
        for (int i = 0; i < width; ++i) {
            bool ok = false;
            frame[i] = fields[i].trimmed().toDouble(&ok);
            if (!ok || !validSample(frame[i]))
                return false;
        }
        consume(frame);
        return true;
    }

    QByteArray tail;
    bool discardLine = false;
};
