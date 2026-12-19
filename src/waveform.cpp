#include "waveform.h"
#include "theme.h"

#include <QDir>
#include <QImage>
#include <QImageWriter>
#include <QPainter>
#include <QPainterPath>
#include <QSaveFile>
#include <QThread>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>

namespace {
constexpr double panPerStep = 0.12;

QString temporarySamplePath()
{
    return QDir::temp().filePath(QString("FantasyHost-waveform-%1.bin")
        .arg(QUuid::createUuid().toString(QUuid::WithoutBraces)));
}

bool interrupted()
{
    return QThread::currentThread()->isInterruptionRequested();
}
}

WaveformStorage::~WaveformStorage()
{
    if (!path.isEmpty())
        QFile::remove(path);
}

bool WaveformRecording::append(int channel, const QList<double> &values, int sampleRate, QString &error)
{
    if (channel < 0 || channel >= int(tracks.size()) || sampleRate <= 0 || values.isEmpty())
        return true;
    Series &series = tracks[channel];
    QList<WaveformSamplePoint> points;
    points.reserve(values.size());
    const double step = 1.0 / sampleRate;
    for (double value : values) {
        if (std::isfinite(value))
            points.append({series.nextTime + points.size() * step, value});
    }
    return writePoints(channel, points, step, error);
}

bool WaveformRecording::writePoints(int channel, const QList<WaveformSamplePoint> &points, double step, QString &error)
{
    if (points.isEmpty())
        return true;
    Series &series = tracks[channel];
    if (!series.storage)
        series.storage = std::make_shared<WaveformStorage>(temporarySamplePath());
    if (!series.writer) {
        auto writer = std::make_unique<QFile>(series.storage->path);
        if (!writer->open(QIODevice::ReadWrite)) {
            error = writer->errorString();
            return false;
        }
        series.writer = std::move(writer);
    }
    const qint64 offset = series.samples * sizeof(WaveformSamplePoint);
    const qint64 size = points.size() * sizeof(WaveformSamplePoint);
    if (!series.writer->seek(offset)
        || series.writer->write(reinterpret_cast<const char *>(points.constData()), size) != size
        || !series.writer->flush()) {
        error = series.writer->errorString();
        return false;
    }

    for (const WaveformSamplePoint &sample : points) {
        if (series.blocks.isEmpty() || series.blocks.last().count == waveformBlockSize)
            series.blocks.append({qint64(series.samples * sizeof(WaveformSamplePoint)), 0, sample.time, sample.time, sample, sample});
        WaveformBlock &block = series.blocks.last();
        ++block.count;
        block.lastTime = sample.time;
        if (sample.value < block.minimum.value) block.minimum = sample;
        if (sample.value > block.maximum.value) block.maximum = sample;
        if (!series.samples)
            series.minimum = series.maximum = sample.value;
        else {
            series.minimum = std::min(series.minimum, sample.value);
            series.maximum = std::max(series.maximum, sample.value);
        }
        ++series.samples;
    }
    series.nextTime = points.last().time + step;
    return true;
}

void WaveformRecording::clear()
{
    // A CSV export already in progress retains its own reference to these files.
    tracks = {};
}

WaveformView WaveformRecording::bounds() const
{
    double start = std::numeric_limits<double>::infinity();
    double time = 0;
    double minimum = std::numeric_limits<double>::infinity();
    double maximum = -minimum;
    for (const Series &series : tracks) {
        if (series.samples) {
            start = std::min(start, series.blocks.first().firstTime);
            time = std::max(time, series.samples > 1 ? series.blocks.last().lastTime : series.nextTime);
            minimum = std::min(minimum, series.minimum);
            maximum = std::max(maximum, series.maximum);
        }
    }
    if (!std::isfinite(minimum))
        return {};
    if (!(time > start))
        time = start + std::max(1e-9, std::abs(start) * 1e-6);
    const double pad = minimum == maximum ? std::max(1e-9, std::abs(minimum) * 0.05)
                                         : std::max((maximum - minimum) * 0.04, 1e-12);
    return {{start, time}, {minimum - pad, maximum + pad}};
}

double WaveformRecording::latestTime() const
{
    double time = 0;
    for (const Series &series : tracks) {
        if (series.samples)
            time = std::max(time, series.blocks.last().lastTime);
    }
    return time;
}

qint64 WaveformRecording::sampleCount() const
{
    qint64 total = 0;
    for (const Series &series : tracks)
        total += series.samples;
    return total;
}

int WaveformRecording::channelCount() const
{
    for (int k = int(tracks.size()); k > 0; --k) {
        if (tracks[k - 1].samples)
            return k;
    }
    return 0;
}

QByteArray WaveformRecording::readBlock(const Series &series, const WaveformBlock &block) const
{
    if (!series.storage)
        return {};
    if (!series.reader) {
        auto reader = std::make_unique<QFile>(series.storage->path);
        if (!reader->open(QIODevice::ReadOnly))
            return {};
        series.reader = std::move(reader);
    }
    if (!series.reader->seek(block.offset))
        return {};
    return series.reader->read(block.count * sizeof(WaveformSamplePoint));
}

qint64 WaveformRecording::sampleBoundary(const Series &series, double time, bool afterEqual) const
{
    const auto precedes = [time, afterEqual](double point) { return point < time || (afterEqual && point == time); };
    const auto block = std::partition_point(series.blocks.cbegin(), series.blocks.cend(),
                                            [&](const WaveformBlock &candidate) { return precedes(candidate.lastTime); });
    if (block == series.blocks.cend())
        return series.samples;
    if (!precedes(block->firstTime))
        return block->offset / sizeof(WaveformSamplePoint);

    const QByteArray bytes = readBlock(series, *block);
    for (qsizetype offset = 0; offset + qsizetype(sizeof(WaveformSamplePoint)) <= bytes.size();
         offset += sizeof(WaveformSamplePoint)) {
        WaveformSamplePoint sample;
        std::memcpy(&sample, bytes.constData() + offset, sizeof(WaveformSamplePoint));
        if (!precedes(sample.time))
            return (block->offset + offset) / sizeof(WaveformSamplePoint);
    }
    return block->offset / sizeof(WaveformSamplePoint) + block->count;
}

std::shared_ptr<const WaveformViewport> WaveformRecording::viewport(WaveformView view, int channels) const
{
    auto result = std::make_shared<WaveformViewport>();
    result->range = view;
    result->channels = std::clamp(channels, 0, int(tracks.size()));
    for (int channel = 0; channel < result->channels; ++channel) {
        const Series &series = tracks[channel];
        if (!series.samples)
            continue;
        const qint64 first = sampleBoundary(series, view.time.low, false);
        const qint64 end = sampleBoundary(series, view.time.high, true);
        if (end > first)
            result->tracks[channel] = {series.storage, series.storage->path, first, end - first, {}};
    }
    return result;
}

qint64 WaveformViewport::sampleCount(int channel) const
{
    return channel >= 0 && channel < channels ? tracks[channel].count : 0;
}

std::shared_ptr<const WaveformViewport> WaveformViewport::fromSamples(WaveformView view, QList<QList<QPointF>> samples)
{
    if (samples.isEmpty() || samples.size() > maxScopeChannels)
        return {};
    auto result = std::make_shared<WaveformViewport>();
    result->range = view;
    result->channels = int(samples.size());
    for (int channel = 0; channel < result->channels; ++channel) {
        auto &track = result->tracks[channel];
        track.count = samples[channel].size();
        track.reader = std::make_shared<const ReadSamples>(
            [points = std::move(samples[channel])](qint64 offset, qsizetype count) {
                return points.sliced(qsizetype(offset), count);
            });
    }
    return result;
}

std::shared_ptr<const WaveformViewport> WaveformViewport::singleChannel(int channel) const
{
    if (channel < 0 || channel >= channels)
        return {};
    auto result = std::make_shared<WaveformViewport>();
    result->range = range;
    result->channels = 1;
    result->sourceOffset = sourceOffset + channel;
    result->tracks[0] = tracks[channel];
    return result;
}

std::shared_ptr<const WaveformViewport> WaveformViewport::withChannelReaders(const std::array<Reader, maxScopeChannels> &readers) const
{
    auto result = std::make_shared<WaveformViewport>();
    result->range = range;
    result->channels = channels;
    result->sourceOffset = sourceOffset;
    for (int channel = 0; channel < channels; ++channel) {
        if (readers[channel])
            result->tracks[channel] = {{}, {}, 0, tracks[channel].count, readers[channel]};
    }
    return result;
}

bool WaveformViewport::sameSamples(const WaveformViewport &other, int channel) const
{
    const qint64 count = sampleCount(channel);
    if (!count)
        return other.sampleCount(channel) == 0;
    if (count != other.sampleCount(channel))
        return false;
    const Channel &left = tracks[channel];
    const Channel &right = other.tracks[channel];
    return left.reader || right.reader ? left.reader == right.reader
                                       : left.storage == right.storage && left.first == right.first;
}

QList<QPointF> WaveformViewport::readChannel(int channel, qint64 offset, qsizetype count) const
{
    if (offset < 0 || count <= 0 || offset >= sampleCount(channel))
        return {};
    const Channel &series = tracks[channel];
    const qint64 length = std::min<qint64>({count, series.count - offset,
                                            std::numeric_limits<qsizetype>::max() / sizeof(WaveformSamplePoint)});
    if (series.reader)
        return (*series.reader)(offset, length);
    QFile file(series.path);
    if (!file.open(QIODevice::ReadOnly) || !file.seek((series.first + offset) * sizeof(WaveformSamplePoint)))
        return {};
    const QByteArray bytes = file.read(length * sizeof(WaveformSamplePoint));
    if (bytes.size() != length * qint64(sizeof(WaveformSamplePoint)))
        return {};
    QList<QPointF> samples;
    samples.reserve(length);
    for (qsizetype position = 0; position < bytes.size(); position += sizeof(WaveformSamplePoint)) {
        WaveformSamplePoint sample;
        std::memcpy(&sample, bytes.constData() + position, sizeof(WaveformSamplePoint));
        samples.append({sample.time, sample.value});
    }
    return samples;
}

QList<QPointF> WaveformRecording::trace(int channel, WaveformRange time, int columns) const
{
    QList<QPointF> result;
    if (channel < 0 || channel >= int(tracks.size()))
        return result;
    const Series &series = tracks.at(channel);
    if (!series.samples || !(time.span() > 0) || columns < 1)
        return result;

    constexpr int noColumn = -2;
    int column = noColumn;
    WaveformSamplePoint minimum{}, maximum{};
    const auto flush = [&] {
        if (minimum.time < maximum.time) {
            result.append({minimum.time, minimum.value});
            result.append({maximum.time, maximum.value});
        } else {
            result.append({maximum.time, maximum.value});
            if (maximum.time != minimum.time)
                result.append({minimum.time, minimum.value});
        }
    };
    const auto put = [&](const WaveformSamplePoint &sample) {
        const int pixel = int(std::clamp((sample.time - time.low) / time.span() * columns, -1.0, double(columns)));
        if (pixel != column) {
            if (column != noColumn)
                flush();
            column = pixel;
            minimum = maximum = sample;
        } else {
            if (sample.value < minimum.value) minimum = sample;
            if (sample.value > maximum.value) maximum = sample;
        }
    };
    std::optional<WaveformSamplePoint> before;
    const auto addVisible = [&](const WaveformSamplePoint &sample) {
        if (before) {
            put(*before);
            before.reset();
        }
        put(sample);
    };

    const auto first = std::lower_bound(series.blocks.cbegin(), series.blocks.cend(), time.low,
                                        [](const WaveformBlock &block, double start) { return block.lastTime < start; });
    for (auto it = first == series.blocks.cbegin() ? first : std::prev(first); it != series.blocks.cend(); ++it) {
        const WaveformBlock &block = *it;
        if (block.firstTime >= time.low && block.lastTime <= time.high
            && (block.lastTime - block.firstTime) / time.span() * columns < 1 && block.count > 2) {
            const bool ordered = block.minimum.time <= block.maximum.time;
            addVisible(ordered ? block.minimum : block.maximum);
            addVisible(ordered ? block.maximum : block.minimum);
            continue;
        }
        const QByteArray bytes = readBlock(series, block);
        for (qsizetype offset = 0; offset + qsizetype(sizeof(WaveformSamplePoint)) <= bytes.size();
             offset += sizeof(WaveformSamplePoint)) {
            WaveformSamplePoint sample;
            std::memcpy(&sample, bytes.constData() + offset, sizeof(WaveformSamplePoint));
            if (sample.time < time.low) {
                before = sample;
                continue;
            }
            addVisible(sample);
            if (sample.time > time.high)
                break;
        }
        if (block.lastTime > time.high)
            break;
    }
    if (column != noColumn)
        flush();
    return result;
}

WaveformCsvSnapshot WaveformRecording::csvSnapshot() const
{
    WaveformCsvSnapshot result;
    for (int channel = 0; channel < int(tracks.size()); ++channel) {
        const Series &series = tracks[channel];
        if (series.samples)
            result.channels[channel] = {series.storage, series.storage->path, series.samples};
    }
    return result;
}

bool WaveformCsvSnapshot::save(const QString &path, QString &error) const
{
    QSaveFile file(path);
    const QByteArray header("time_s,channel,value\n");
    if (!file.open(QIODevice::WriteOnly) || file.write(header) != header.size()) {
        error = file.errorString();
        return false;
    }
    for (int channel = 0; channel < int(channels.size()); ++channel) {
        const Channel &series = channels[channel];
        if (!series.samples)
            continue;
        QFile source(series.path);
        if (!source.open(QIODevice::ReadOnly)) {
            error = source.errorString();
            return false;
        }
        const QByteArray label = ",CH" + QByteArray::number(channel + 1) + ',';
        for (qint64 remaining = series.samples; remaining > 0;) {
            if (QThread::currentThread()->isInterruptionRequested()) {
                error = "CSV 导出已取消。";
                return false;
            }
            const qint64 count = std::min<qint64>(remaining, 4096);
            const auto byteCount = count * qint64(sizeof(WaveformSamplePoint));
            const QByteArray bytes = source.read(byteCount);
            if (bytes.size() != byteCount) {
                error = "无法读取暂存的波形数据。";
                return false;
            }
            QByteArray rows;
            rows.reserve(count * 45);
            for (qsizetype offset = 0; offset < bytes.size(); offset += sizeof(WaveformSamplePoint)) {
                WaveformSamplePoint sample;
                std::memcpy(&sample, bytes.constData() + offset, sizeof(WaveformSamplePoint));
                rows += QByteArray::number(sample.time, 'g', 17) + label + QByteArray::number(sample.value, 'g', 17) + '\n';
            }
            if (file.write(rows) != rows.size()) {
                error = file.errorString();
                return false;
            }
            remaining -= count;
        }
    }
    if (!file.commit()) {
        error = file.errorString();
        return false;
    }
    return true;
}

WaveformCsvImport::~WaveformCsvImport()
{
    for (auto &writer : writers) {
        if (writer) {
            writer->flush();
            writer->close();
            writer.reset();
        }
    }
    for (int channel = 0; channel < maxScopeChannels; ++channel) {
        if (!adopted[channel] && !tracks[channel].path.isEmpty())
            QFile::remove(tracks[channel].path);
    }
}

qint64 WaveformCsvImport::sampleCount() const
{
    qint64 total = 0;
    for (const Channel &track : tracks)
        total += track.samples;
    return total;
}

int WaveformCsvImport::channelCount() const
{
    for (int channel = int(tracks.size()); channel > 0; --channel) {
        if (tracks[channel - 1].samples)
            return channel;
    }
    return 0;
}

bool WaveformCsvImport::append(int channel, const QList<WaveformSamplePoint> &points, QString &error)
{
    if (channel < 0 || channel >= int(tracks.size()) || points.isEmpty())
        return true;
    Channel &track = tracks[channel];
    if (!writers[channel]) {
        track.path = temporarySamplePath();
        auto writer = std::make_unique<QFile>(track.path);
        if (!writer->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            error = writer->errorString();
            return false;
        }
        writers[channel] = std::move(writer);
    }
    const QByteArray bytes(reinterpret_cast<const char *>(points.constData()),
                           points.size() * qsizetype(sizeof(WaveformSamplePoint)));
    if (writers[channel]->write(bytes) != bytes.size()) {
        error = writers[channel]->errorString();
        return false;
    }
    for (const WaveformSamplePoint &sample : points) {
        if (track.blocks.isEmpty() || track.blocks.last().count == waveformBlockSize)
            track.blocks.append({qint64(track.samples * sizeof(WaveformSamplePoint)), 0, sample.time, sample.time, sample, sample});
        WaveformBlock &block = track.blocks.last();
        ++block.count;
        block.lastTime = sample.time;
        if (sample.value < block.minimum.value) block.minimum = sample;
        if (sample.value > block.maximum.value) block.maximum = sample;
        if (!track.samples)
            track.minimum = track.maximum = sample.value;
        else {
            track.minimum = std::min(track.minimum, sample.value);
            track.maximum = std::max(track.maximum, sample.value);
        }
        ++track.samples;
    }
    return true;
}

bool WaveformCsvImport::load(const QString &path, int sampleRate, QString &error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        error = file.errorString();
        return false;
    }
    const double step = 1.0 / std::max(1, sampleRate);
    std::array<QList<WaveformSamplePoint>, maxScopeChannels> pending;
    std::array<double, maxScopeChannels> lastTime;
    lastTime.fill(-std::numeric_limits<double>::infinity());
    bool firstLine = true;
    qint64 invalidRows = 0;

    const auto flush = [this, &pending, &error]() -> bool {
        for (int channel = 0; channel < maxScopeChannels; ++channel) {
            if (pending[channel].isEmpty())
                continue;
            if (!append(channel, pending[channel], error))
                return false;
            pending[channel].clear();
        }
        return true;
    };
    const auto readLine = [&](QByteArray line) -> bool {
        if (line.startsWith("\xEF\xBB\xBF"))
            line.remove(0, 3);
        line = line.trimmed();
        if (line.isEmpty())
            return true;
        const QList<QByteArray> fields = line.split(',');
        if (fields.size() < 3) {
            ++invalidRows;
            return true;
        }
        bool timeOk = false;
        const double time = fields.at(0).trimmed().toDouble(&timeOk);
        if (firstLine) {
            firstLine = false;
            if (!timeOk)
                return true;  // time_s,channel,value header
        }
        bool valueOk = false;
        const double value = fields.at(2).trimmed().toDouble(&valueOk);
        const QByteArray label = fields.at(1).trimmed();
        int channel = -1;
        for (const char character : label) {
            if (character < '0' || character > '9')
                continue;
            channel = (channel < 0 ? 0 : channel * 10) + (character - '0');
            if (channel > maxScopeChannels)
                break;
        }
        if (!timeOk || !valueOk || !std::isfinite(time) || !std::isfinite(value)
            || channel < 1 || channel > maxScopeChannels || time < lastTime[channel - 1]) {
            ++invalidRows;
            return true;
        }
        lastTime[channel - 1] = time;
        QList<WaveformSamplePoint> &points = pending[channel - 1];
        points.append({time, value});
        if (points.size() >= 4096 && !flush())
            return false;
        return true;
    };

    constexpr qsizetype chunkSize = 1024 * 1024;
    QByteArray tail;
    while (true) {
        if (interrupted()) {
            error = "读取 CSV 已取消。";
            return false;
        }
        const QByteArray chunk = file.read(chunkSize);
        if (chunk.isEmpty()) {
            if (file.error() != QFile::NoError) {
                error = file.errorString();
                return false;
            }
            break;
        }
        tail += chunk;
        qsizetype start = 0;
        while (true) {
            const qsizetype newline = tail.indexOf('\n', start);
            if (newline < 0)
                break;
            if (!readLine(tail.mid(start, newline - start)))
                return false;
            start = newline + 1;
        }
        if (start > 0)
            tail.remove(0, start);
        if (tail.size() > 4 * 1024 * 1024) {
            tail.clear();
            ++invalidRows;
        }
    }
    if (!tail.isEmpty() && !readLine(tail))
        return false;
    if (!flush())
        return false;
    for (auto &writer : writers) {
        if (!writer)
            continue;
        if (!writer->flush()) {
            error = writer->errorString();
            return false;
        }
        writer->close();
        writer.reset();
    }
    if (sampleCount() == 0) {
        error = invalidRows > 0
            ? QString("CSV 中没有可用的波形样本（已跳过 %1 行）。").arg(invalidRows)
            : QString("CSV 中没有可用的波形样本。");
        return false;
    }
    for (int channel = 0; channel < maxScopeChannels; ++channel) {
        if (tracks[channel].samples)
            tracks[channel].nextTime = lastTime[channel] + step;
    }
    return true;
}

std::unique_ptr<WaveformRecording> WaveformRecording::fromCsv(std::shared_ptr<WaveformCsvImport> data)
{
    if (!data || data->sampleCount() == 0)
        return {};
    auto recording = std::make_unique<WaveformRecording>();
    for (int channel = 0; channel < maxScopeChannels; ++channel) {
        WaveformCsvImport::Channel &source = data->tracks[channel];
        if (!source.samples)
            continue;
        Series &series = recording->tracks[channel];
        series.storage = std::make_shared<WaveformStorage>(source.path);
        series.blocks = source.blocks;
        series.samples = source.samples;
        series.nextTime = source.nextTime;
        series.minimum = source.minimum;
        series.maximum = source.maximum;
        data->adopted[channel] = true;
    }
    return recording;
}

void adjustWaveformView(WaveformView &view, const WaveformView &bounds, WaveformGesture gesture, double steps, QPointF anchor)
{
    if (steps == 0 || !std::isfinite(steps))
        return;
    const bool horizontal = gesture == WaveformGesture::ZoomTime || gesture == WaveformGesture::PanTime;
    const bool zoom = gesture == WaveformGesture::ZoomTime || gesture == WaveformGesture::ZoomValue;
    WaveformRange &axis = horizontal ? view.time : view.value;
    const WaveformRange limit = horizontal ? bounds.time : bounds.value;
    const double ratio = std::clamp(horizontal ? anchor.x() : anchor.y(), 0.0, 1.0);
    const double span = zoom ? axis.span() * std::exp2(-steps * 0.28) : axis.span();
    if (span >= limit.span()) {
        axis = limit;
    } else if (span > 0) {
        const double wanted = zoom ? axis.low + ratio * (axis.span() - span) : axis.low + span * steps * panPerStep;
        const double low = std::clamp(wanted, limit.low, std::max(limit.low, limit.high - span));
        const double high = std::min(limit.high, low + span);
        if (high > low)
            axis = {low, high};
    }
}

void panWaveformAxis(WaveformView &view, const WaveformView &bounds, WaveformRegion axis, double fraction)
{
    const bool time = axis == WaveformRegion::TimeAxis;
    adjustWaveformView(view, bounds, time ? WaveformGesture::PanTime : WaveformGesture::PanValue, fraction / panPerStep, {});
}

QRectF waveformPlotRect(const QRectF &chart, int lanes, int lane)
{
    if (lanes == 1)
        return chart.adjusted(61, 12, -16, -48);

    constexpr qreal gap = 12;
    const QRectF plots = chart.adjusted(96, 12, -16, -28);
    const qreal height = (plots.height() - (lanes - 1) * gap) / lanes;
    return {plots.left(), plots.top() + lane * (height + gap), plots.width(), height};
}

namespace {
QRectF timeAxisRect(const QRectF &chart, const QRectF &plot)
{
    return {plot.left() - 8, plot.bottom(), chart.right() - plot.left() + 5, 22};
}

QRectF valueAxisRect(const QRectF &chart, const QRectF &plot, int lanes)
{
    const qreal left = chart.left() + (lanes > 1 ? 36 : 2);
    return {left, plot.top() - 4, plot.left() - left, plot.height() + 8};
}
}

WaveformHit waveformHit(const QRectF &chart, int lanes, QPointF position)
{
    if (!chart.contains(position))
        return {};
    if (timeAxisRect(chart, waveformPlotRect(chart, lanes, lanes - 1)).contains(position))
        return {WaveformRegion::TimeAxis, lanes - 1};
    for (int lane = 0; lane < lanes; ++lane) {
        const QRectF plot = waveformPlotRect(chart, lanes, lane);
        if (valueAxisRect(chart, plot, lanes).contains(position))
            return {WaveformRegion::ValueAxis, lane};
        if (plot.contains(position))
            return {WaveformRegion::Plot, lane};
    }
    return {};
}

QColor waveformChannelColor(int channel, const ThemeColors &colors)
{
    static const std::array<QColor, maxScopeChannels> light{
        QColor("#177971"), QColor("#2855b5"), QColor("#a45012"), QColor("#a53771"),
        QColor("#6c4aa6"), QColor("#587318"), QColor("#ad3d3d"), QColor("#266a85"),
    };
    static const std::array<QColor, maxScopeChannels> dark{
        QColor("#75d6cb"), QColor("#a0bfff"), QColor("#f4b778"), QColor("#eea1ce"),
        QColor("#c6a8f2"), QColor("#b4d77a"), QColor("#ffa2a2"), QColor("#89cde8"),
    };
    return (colors.canvas.lightness() < 128 ? dark : light).at(channel);
}

WaveformFrame waveformFrame(const WaveformRecording &recording, const WaveformView &view, int channels, int columns)
{
    WaveformFrame frame{view, {}, recording.sampleCount() > 0};
    for (int channel = 0; channel < channels; ++channel)
        frame.traces.append(recording.trace(channel, view.time, columns));
    return frame;
}

namespace {
QPointF samplePosition(const QRectF &plot, const WaveformView &view, QPointF point)
{
    const double x = std::clamp((point.x() - view.time.low) / view.time.span(), -64.0, 65.0);
    const double y = std::clamp((point.y() - view.value.low) / view.value.span(), -64.0, 65.0);
    return {plot.left() + x * plot.width(), plot.bottom() - y * plot.height()};
}

void paintTrace(QPainter &painter, const QRectF &plot, const WaveformView &view, const QList<QPointF> &points, const QColor &color)
{
    if (points.isEmpty())
        return;
    QPainterPath trace(samplePosition(plot, view, points.first()));
    trace.reserve(points.size());
    for (qsizetype i = 1; i < points.size(); ++i)
        trace.lineTo(samplePosition(plot, view, points.at(i)));
    painter.setPen(QPen(color, 1.35));
    if (points.size() == 1)
        painter.drawEllipse(trace.currentPosition(), 1.7, 1.7);
    else
        strokeCanvasCurve(painter, trace, painter.pen());
}

void paintCrosshair(QPainter &painter, const QRectF &chart, const WaveformFrame &frame, int lanes,
                    const ThemeColors &colors, const WaveformHover &hover)
{
    const QRectF plot = waveformPlotRect(chart, lanes, hover.hit.lane);
    const auto &view = frame.view;
    const qreal secondsPerPixel = view.time.span() / plot.width();
    const qreal time = view.time.low + (hover.position.x() - plot.left()) * secondsPerPixel;
    const qreal halfWidth = hover.radius * secondsPerPixel;
    const int first = lanes > 1 ? hover.hit.lane : 0;
    const int end = lanes > 1 ? first + 1 : int(frame.traces.size());
    double distance = std::numeric_limits<double>::infinity();
    int channel = -1;
    QPointF best;
    for (int index = first; index < end; ++index) {
        const auto &points = frame.traces[index];
        auto point = std::lower_bound(points.cbegin(), points.cend(), time - halfWidth,
                                      [](QPointF sample, double left) { return sample.x() < left; });
        for (; point != points.cend() && point->x() <= time + halfWidth; ++point) {
            const QPointF position = samplePosition(plot, view, *point);
            if (!plot.contains(position))
                continue;
            const QPointF delta = position - hover.position;
            const double squared = QPointF::dotProduct(delta, delta);
            if (squared < distance) {
                distance = squared;
                channel = index;
                best = *point;
            }
        }
    }
    if (channel < 0)
        return;

    const QPointF marker = samplePosition(plot, view, best);
    const QColor color = waveformChannelColor(channel, colors);
    painter.setPen(QPen(color, 0.9, Qt::DashLine));
    for (int lane = 0; lane < lanes; ++lane) {
        const QRectF row = waveformPlotRect(chart, lanes, lane);
        painter.drawLine(QPointF(marker.x(), row.top()), QPointF(marker.x(), row.bottom()));
    }
    painter.drawLine(QPointF(plot.left(), marker.y()), QPointF(plot.right(), marker.y()));
    painter.setPen(QPen(colors.plot, 1));
    painter.setBrush(color);
    painter.drawEllipse(marker, 3.6, 3.6);

    const QString label = QString("CH%1   %2 s   %3").arg(channel + 1)
        .arg(QString::number(best.x(), 'g', 12), QString::number(best.y(), 'g', 9));
    const qreal width = painter.fontMetrics().horizontalAdvance(label) + 14;
    constexpr qreal height = 19;
    const qreal left = std::clamp(marker.x() + 9, chart.left() + 4, std::max(chart.left() + 4, chart.right() - width - 4));
    const qreal top = marker.y() - height - 7 >= chart.top() ? marker.y() - height - 7 : marker.y() + 7;
    const QRectF bubble(left, top, width, height);
    painter.setPen(QPen(color, 0.9));
    painter.setBrush(colors.card);
    painter.drawRoundedRect(bubble, 4, 4);
    painter.setPen(colors.text);
    painter.drawText(bubble, Qt::AlignCenter, label);
}
}

void paintWaveform(QPainter &painter, const QRectF &chart, const WaveformFrame &frame, WaveformLayout layout,
                   const ThemeColors &colors, const WaveformHover &hover)
{
    const WaveformView &view = frame.view;
    const int channels = int(frame.traces.size());
    const bool separate = layout == WaveformLayout::Separate && channels > 1;
    const int lanes = separate ? channels : 1;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(colors.plot);
    painter.drawRoundedRect(chart, 7, 7);
    QFont font = painter.font();
    font.setPixelSize(10);
    font.setWeight(QFont::Normal);
    painter.setFont(font);
    const QPen grid(colors.border, 0.8);
    for (int lane = 0; lane < lanes; ++lane) {
        const QRectF plot = waveformPlotRect(chart, lanes, lane);
        if (hover.hit.isAxis() && hover.hit.lane == lane) {
            const bool time = hover.hit.region == WaveformRegion::TimeAxis;
            painter.setPen(Qt::NoPen);
            painter.setBrush(colors.selection);
            painter.drawRoundedRect(time ? timeAxisRect(chart, plot) : valueAxisRect(chart, plot, lanes), 4, 4);
            painter.setPen(QPen(colors.accent, 1.2));
            painter.drawLine(time ? plot.bottomLeft() : plot.topLeft(), time ? plot.bottomRight() : plot.bottomLeft());
        }
        const int horizontalTicks = std::max(2, qFloor(plot.width() / 78));
        for (int tick = 0; tick <= horizontalTicks; ++tick) {
            const double ratio = double(tick) / horizontalTicks;
            const double x = plot.left() + ratio * plot.width();
            painter.setPen(grid);
            painter.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
            if (lane == lanes - 1) {
                QString label = QString::number(view.time.low + ratio * view.time.span(), 'g', 7);
                if (separate && tick == horizontalTicks)
                    label += " 秒";
                painter.setPen(colors.muted);
                const qreal halfLabel = painter.fontMetrics().horizontalAdvance(label) / 2.0;
                const qreal center = std::min(x, chart.right() - halfLabel - 4);
                painter.drawText(QRectF(center - 38, plot.bottom() + 4, 76, 15), Qt::AlignCenter, label);
            }
        }
        const int verticalTicks = separate ? std::clamp(qFloor(plot.height() / 25), 1, 4) : 4;
        const qreal valueLabelLeft = chart.left() + (separate ? 39 : 2);
        for (int tick = 0; tick <= verticalTicks; ++tick) {
            const double ratio = double(tick) / verticalTicks;
            const double y = plot.bottom() - ratio * plot.height();
            // Suppress rounding residue at the zero crossing without changing sample precision.
            const double value = view.value.low + ratio * view.value.span();
            const bool zero = tick > 0 && tick < verticalTicks && std::abs(value) < view.value.span() * 1e-9;
            painter.setPen(grid);
            painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
            painter.setPen(colors.muted);
            painter.drawText(QRectF(valueLabelLeft, y - 8, plot.left() - valueLabelLeft - 5, 16), Qt::AlignRight | Qt::AlignVCenter,
                             zero ? QStringLiteral("0") : QString::number(value, 'g', 5));
        }
        if (separate) {
            painter.setPen(waveformChannelColor(lane, colors));
            painter.drawText(QRectF(chart.left() + 8, plot.top(), 28, plot.height()), Qt::AlignVCenter | Qt::AlignLeft,
                             QString("CH%1").arg(lane + 1));
        }

        painter.save();
        painter.setClipRect(plot);
        painter.setBrush(Qt::NoBrush);
        const int first = separate ? lane : 0;
        const int end = separate ? lane + 1 : channels;
        for (int channel = first; channel < end; ++channel)
            paintTrace(painter, plot, view, frame.traces.at(channel), waveformChannelColor(channel, colors));
        if (!frame.hasSamples) {
            painter.setPen(colors.muted);
            painter.drawText(plot, Qt::AlignCenter, "等待样本");
        }
        painter.restore();
    }

    if (!separate) {
        const QRectF plot = waveformPlotRect(chart, lanes);
        const qreal legendWidth = std::min<qreal>(36, (plot.width() - 22) / std::max(1, channels));
        for (int channel = 0; channel < channels; ++channel) {
            const double x = plot.left() + channel * legendWidth;
            painter.setPen(waveformChannelColor(channel, colors));
            painter.drawText(QRectF(x, chart.bottom() - 22, legendWidth, 16), Qt::AlignLeft | Qt::AlignVCenter, QString("CH%1").arg(channel + 1));
        }
        painter.setPen(colors.muted);
        painter.drawText(QRectF(plot.right() - 22, chart.bottom() - 22, 22, 16), Qt::AlignRight | Qt::AlignVCenter, "秒");
    }
    if (hover.hit.region == WaveformRegion::Plot && hover.hit.lane < lanes)
        paintCrosshair(painter, chart, frame, lanes, colors, hover);
    painter.restore();
}

bool saveWaveformImage(const QString &path, QSizeF size, const WaveformRecording &recording,
                       const WaveformView &view, int channels, WaveformLayout layout, const ThemeColors &colors, QString &error)
{
    constexpr double maxExportPixels = 64000000;
    const double scale = std::min(300.0 / 96.0, std::sqrt(maxExportPixels / (size.width() * size.height())));
    const QSize pixels = (size * scale).toSize();
    QImage image(pixels, QImage::Format_RGB32);
    if (image.isNull()) {
        error = "无法分配高分辨率图像。";
        return false;
    }
    image.setDotsPerMeterX(11811);
    image.setDotsPerMeterY(11811);
    image.fill(colors.plot);
    QPainter painter(&image);
    painter.scale(scale, scale);
    const QRectF chart(QPointF(), size);
    const int lanes = layout == WaveformLayout::Separate ? channels : 1;
    const auto frame = waveformFrame(recording, view, channels, std::max(1, qRound(waveformPlotRect(chart, lanes).width() * scale)));
    paintWaveform(painter, chart, frame, layout, colors);
    painter.end();
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        error = file.errorString();
        return false;
    }
    QImageWriter writer(&file, "png");
    if (!writer.write(image)) {
        error = writer.errorString();
        return false;
    }
    if (!file.commit()) {
        error = file.errorString();
        return false;
    }
    return true;
}
