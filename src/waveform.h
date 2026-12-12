#pragma once

#include "scope.h"

#include <QFile>
#include <QRectF>
#include <functional>
#include <memory>

class QColor;
class QPainter;
struct ThemeColors;

struct WaveformRange {
    double low;
    double high;
    double span() const { return high - low; }
    bool operator==(const WaveformRange &other) const { return low == other.low && high == other.high; }
};

struct WaveformView {
    WaveformRange time{0, 1};
    WaveformRange value{-1, 1};
    bool operator==(const WaveformView &other) const { return time == other.time && value == other.value; }
};

enum class WaveformGesture { ZoomValue, PanValue, ZoomTime, PanTime };
enum class WaveformLayout { Overlay, Separate };
enum class WaveformRegion { None, Plot, TimeAxis, ValueAxis };

struct WaveformHit {
    WaveformRegion region = WaveformRegion::None;
    int lane = 0;
    bool isAxis() const { return region == WaveformRegion::TimeAxis || region == WaveformRegion::ValueAxis; }
};

struct WaveformHover {
    WaveformHit hit;
    QPointF position;
    qreal radius = 20;
};

struct WaveformFrame {
    WaveformView view;
    QList<QList<QPointF>> traces;
    bool hasSamples = false;
};

struct WaveformSamplePoint {
    double time;
    double value;
};

struct WaveformBlock {
    qint64 offset = 0;
    int count = 0;
    double firstTime = 0;
    double lastTime = 0;
    WaveformSamplePoint minimum{};
    WaveformSamplePoint maximum{};
};

inline constexpr int waveformBlockSize = 256;

// Owns a temporary sample file and removes it once the recording and every
// waveform viewport or CSV snapshot that references it are gone.
struct WaveformStorage {
    explicit WaveformStorage(QString filePath) : path(std::move(filePath)) {}
    ~WaveformStorage();
    WaveformStorage(const WaveformStorage &) = delete;
    WaveformStorage &operator=(const WaveformStorage &) = delete;
    QString path;
};
using WaveformStoragePtr = std::shared_ptr<WaveformStorage>;

class WaveformCsvImport;
class WaveformCsvSnapshot;
class WaveformViewport;

class WaveformRecording {
public:
    bool append(int channel, const QList<double> &values, int sampleRate, QString &error);
    void clear();
    WaveformView bounds() const;
    double latestTime() const;
    qint64 sampleCount() const;
    int channelCount() const;
    QList<QPointF> trace(int channel, WaveformRange time, int columns) const;
    WaveformCsvSnapshot csvSnapshot() const;
    std::shared_ptr<const WaveformViewport> viewport(WaveformView view, int channels) const;
    static std::unique_ptr<WaveformRecording> fromCsv(std::shared_ptr<WaveformCsvImport> data);

private:
    friend class WaveformCsvSnapshot;
    friend class WaveformViewport;
    struct Series {
        WaveformStoragePtr storage;
        std::unique_ptr<QFile> writer;
        mutable std::unique_ptr<QFile> reader;
        QList<WaveformBlock> blocks;
        qint64 samples = 0;
        double nextTime = 0;
        double minimum = 0;
        double maximum = 0;
    };

    bool writePoints(int channel, const QList<WaveformSamplePoint> &points, double step, QString &error);
    QByteArray readBlock(const Series &series, const WaveformBlock &block) const;
    qint64 sampleBoundary(const Series &series, double time, bool afterEqual) const;
    std::array<Series, maxScopeChannels> tracks;
};

// A CSV file parsed on a worker thread. The temporary sample files stay alive
// until WaveformRecording::fromCsv adopts them.
class WaveformCsvImport {
public:
    ~WaveformCsvImport();
    WaveformCsvImport() = default;
    WaveformCsvImport(const WaveformCsvImport &) = delete;
    WaveformCsvImport &operator=(const WaveformCsvImport &) = delete;

    bool load(const QString &path, int sampleRate, QString &error);
    qint64 sampleCount() const;
    int channelCount() const;

private:
    friend class WaveformRecording;
    struct Channel {
        QString path;
        qint64 samples = 0;
        double nextTime = 0;
        double minimum = 0;
        double maximum = 0;
        QList<WaveformBlock> blocks;
    };

    bool append(int channel, const QList<WaveformSamplePoint> &points, QString &error);

    std::array<Channel, maxScopeChannels> tracks;
    std::array<std::unique_ptr<QFile>, maxScopeChannels> writers;
    bool adopted[maxScopeChannels] = {};
};

// A stable time slice of the original samples. Consumers can read each channel in chunks.
class WaveformViewport {
public:
    using ReadSamples = std::function<QList<QPointF>(qint64, qsizetype)>;
    using Reader = std::shared_ptr<const ReadSamples>;

    WaveformView view() const { return range; }
    int channelCount() const { return channels; }
    int firstSourceChannel() const { return sourceOffset; }
    static std::shared_ptr<const WaveformViewport> fromSamples(WaveformView view, QList<QList<QPointF>> samples);
    std::shared_ptr<const WaveformViewport> singleChannel(int channel) const;
    std::shared_ptr<const WaveformViewport> withChannelReaders(const std::array<Reader, maxScopeChannels> &readers) const;
    qint64 sampleCount(int channel) const;
    bool sameSamples(const WaveformViewport &other, int channel) const;
    QList<QPointF> readChannel(int channel, qint64 offset, qsizetype count) const;

private:
    friend class WaveformRecording;
    struct Channel {
        WaveformStoragePtr storage;
        QString path;
        qint64 first = 0;
        qint64 count = 0;
        Reader reader;
    };
    std::array<Channel, maxScopeChannels> tracks;
    WaveformView range;
    int channels = 0;
    int sourceOffset = 0;
};

class WaveformCsvSnapshot {
public:
    bool save(const QString &path, QString &error) const;

private:
    friend class WaveformRecording;
    struct Channel {
        WaveformStoragePtr storage;
        QString path;
        qint64 samples = 0;
    };
    std::array<Channel, maxScopeChannels> channels;
};

void adjustWaveformView(WaveformView &view, const WaveformView &bounds, WaveformGesture gesture, double steps, QPointF anchor);
void panWaveformAxis(WaveformView &view, const WaveformView &bounds, WaveformRegion axis, double fraction);
QRectF waveformPlotRect(const QRectF &chart, int lanes, int lane = 0);
WaveformHit waveformHit(const QRectF &chart, int lanes, QPointF position);
QColor waveformChannelColor(int channel, const ThemeColors &colors);
WaveformFrame waveformFrame(const WaveformRecording &recording, const WaveformView &view, int channels, int columns);
void paintWaveform(QPainter &painter, const QRectF &chart, const WaveformFrame &frame, WaveformLayout layout,
                   const ThemeColors &colors, const WaveformHover &hover = {});
bool saveWaveformImage(const QString &path, QSizeF size, const WaveformRecording &recording,
                       const WaveformView &view, int channels, WaveformLayout layout, const ThemeColors &colors, QString &error);
