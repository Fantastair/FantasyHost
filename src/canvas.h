#pragma once

#include "graph.h"
#include "theme.h"
#include "waveform.h"

#include <QGraphicsView>
#include <QHash>
#include <QSet>
#include <QTimer>
#include <optional>

class NodeItem;
class EdgeItem;
class QThread;

class Canvas : public QGraphicsView {
    Q_OBJECT

public:
    explicit Canvas(Graph &graph, QWidget *parent = nullptr);
    ~Canvas() override;
    void rebuild();
    void restoreGraph(const Graph &previous);
    void finishEdit();
    void addModule(const QString &type);
    void addInsertedNodes(const QList<QUuid> &nodeIds);
    void copySelection();
    void pasteClipboard(QPointF position);
    QRectF contentBounds() const;
    void fitGraph();
    void setSelectionPositionLocked(bool locked);
    void removeSelection();
    QUuid selectedNode() const;
    int selectedConnectionCount() const;
    void selectNode(const QUuid &id);
    void setFailedNode(const QUuid &id, bool failed);
    void setNodeStatus(const QUuid &id, const QString &status);
    void setNodeDisplayText(const QUuid &id, const QString &text);
    void setNodeSpectrum(const QUuid &id, const SpectrumFrame &frame);
    void setNodeImage(const QUuid &id, const QImage &image);
    void setControlState(const QUuid &id, ControlState state);
    QString colorPickerText(const QUuid &id, const QString &format) const;
    void setColorPickerColor(const QUuid &id, const QColor &color);
    QString nodeDisplayText(const QUuid &id) const;
    void sample(const QUuid &id, int channel, const QList<double> &values);
    void updateNodeSettings(const Node &node, const QList<QUuid> &removedEdges);
    bool scopePaused(const QUuid &id) const;
    void setScopePaused(const QUuid &id, bool paused);
    void rearmScope(const QUuid &id);
    qint64 recordingSampleCount(const QUuid &id) const;
    bool recordingFollowing(const QUuid &id) const;
    void setRecordingFollowing(const QUuid &id, bool following);
    void fitRecording(const QUuid &id);
    void clearRecording(const QUuid &id);
    void loadRecordingCsv(const QUuid &id, const QString &path, bool fromFilePort = false);
    void setRecordingFileSource(const QUuid &id, const QString &path);
    WaveformCsvSnapshot recordingCsv(const QUuid &id) const;
    WaveformPacket recordingViewport(const QUuid &id) const;
    bool exportRecordingImage(const QUuid &id, const QString &path, QString &error) const;
    void setTheme(const ThemeColors &theme);
#ifdef FANTASYHOST_OPENGL
    void setOpenGLViewport(bool enabled, bool announceRenderer = true);
#endif

Q_SIGNALS:
    void graphChanged();
    void topologyChanged();
    void selectionChanged();
    void message(const QString &text);
    void zoomChanged(double percent);
    void displayTextPresented(const QUuid &id, const QString &text);
    void recordingUpdated(const QUuid &id, qint64 samples);
    void recordingFollowChanged(const QUuid &id, bool following);
    void recordingViewportChanged(const QUuid &id);
    void recordingCsvLoaded(const QUuid &id, const QString &path, bool success, const QString &error, bool fromFilePort);
    void controlActivated(const QUuid &id, ControlAction action);
    void colorPicked(const QUuid &id, const QColor &color);
    void colorFormatPicked(const QUuid &id, const QString &format);
    void screenColorRequested(const QUuid &id);
    void textEditRequested(const QUuid &id);
    void fileBrowseRequested(const QUuid &id);
    void fileBindingRequested(const QUuid &id, const QString &path);
#ifdef FANTASYHOST_OPENGL
    void openGLViewportChanged(bool enabled);
#endif

protected:
    bool viewportEvent(QEvent *event) override;
    void drawBackground(QPainter *painter, const QRectF &bounds) override;
    void drawForeground(QPainter *painter, const QRectF &) override;
    void wheelEvent(QWheelEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dragLeaveEvent(QDragLeaveEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;

private:
    struct PortHit {
        Endpoint endpoint;
        bool output;
        bool operator==(const PortHit &other) const { return output == other.output && endpoint == other.endpoint; }
    };
    struct WaveformDrag {
        QUuid node;
        WaveformHit hit;
        QPointF previous;
    };
    struct FileDrop {
        QString path;
        QPoint cursor;
        QUuid target;
        bool blocked = false;
    };

    void addModuleAt(const QString &type, QPointF position, const QString &filePath = {});
    void updateFileDrop(const QPoint &position);
    void clearFileDrop();
    void addNodeItem(const Node &node);
    void removeNodeItem(const QUuid &id);
    void addEdgeItem(const Connection &edge);
    void removeEdgeItem(const QUuid &id);
    void updateEdges(const QUuid &node);
    std::optional<PortHit> portAt(const QPoint &position) const;
    QString wireError(const PortHit &target) const;
    void updateWire(const QPoint &position);
    void cancelWire();
    void notifyEdit();
    void resetGestures();
    NodeItem *resizeGripAt(const QPoint &position) const;
    void resizeCard(const QPoint &position);
    void scheduleRepaint(const QUuid &id);
    void scheduleRecordingViewport(const QUuid &id);
    void cancelRecordingCsv(const QUuid &id);
    void updateHover(const QPoint &position);
    void clearWaveformHover();
    void flushSamples();

    Graph &graph;
    ThemeColors colors = themeColors(false);
    QGraphicsScene *workspace;
    QHash<QUuid, NodeItem *> nodes;
    QHash<QUuid, EdgeItem *> edges;
    QMultiHash<QUuid, QUuid> incidentEdges;
    QSet<QUuid> dirtyNodes;
    QTimer repaintTimer;
    QTimer waveformPublishTimer;
#ifdef FANTASYHOST_OPENGL
    std::optional<bool> pendingOpenGLValidation;
#endif
    QSet<QUuid> changedViewports;
    struct CsvLoadSession {
        quint64 number = 0;
        QThread *thread = nullptr;
        bool fromFilePort = false;
    };
    QHash<QUuid, CsvLoadSession> csvLoadSessions;
    quint64 nextCsvLoadSession = 0;
    QList<QThread *> csvLoadThreads;
    QUuid hoveredWaveform;
    std::optional<WaveformDrag> waveformDrag;
    std::optional<FileDrop> fileDrop;
    std::optional<PortHit> wireStart;
    std::optional<PortHit> wireTarget;
    bool wireValid = false;
    QGraphicsPathItem *draftWire = nullptr;
    bool pendingEdit = false;
    QUuid resizingNode;
    QPointF resizeOrigin;
    QSizeF resizeInitialSize;
    QPoint panPosition;
    Qt::MouseButton panButton = Qt::NoButton;
    Qt::MouseButton ignoredDragButton = Qt::NoButton;
    bool spaceHeld = false;
};
