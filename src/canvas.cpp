#include "canvas.h"
#include "colorpicker.h"
#include "filemodule.h"
#include "imageviewer.h"
#include "scope.h"
#include "spectrum.h"
#include "waveform.h"
#include "webapi.h"

#include <QClipboard>
#include <QContextMenuEvent>
#include <QCursor>
#include <QDir>
#include <QDragEnterEvent>
#include <QFileInfo>
#include <QGraphicsPathItem>
#include <QGraphicsScene>
#include <QGraphicsSceneMouseEvent>
#include <QGuiApplication>
#include <QHelpEvent>
#include <QImage>
#include <QKeyEvent>
#include <QLinearGradient>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStyleOptionGraphicsItem>
#include <QTextLayout>
#include <QThread>
#include <QToolTip>
#include <QUrl>
#include <QVarLengthArray>
#include <QWheelEvent>
#ifdef Q_OS_WIN
#include <QFutureWatcher>
#include <QScopeGuard>
#include <QtConcurrentRun>
#include <qt_windows.h>
#include <shobjidl.h>
#include <shlobj.h>
#endif
#ifdef FANTASYHOST_OPENGL
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLWidget>
#include <QPaintEngine>
#include <QPixmapCache>
#include <QPointer>
#endif
#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace {
constexpr qreal portTop = 58;
constexpr qreal portSpacing = 18;
constexpr qreal chartTop = 47;
constexpr qreal recorderChartTop = 73;
constexpr qreal minimumZoom = 0.000015;
constexpr qreal detailZoom = 0.12;
constexpr qreal cardRadius = 10;
constexpr qreal scopeFooter = 56;
constexpr qreal textPaddingX = 14;
constexpr qreal textPaddingY = 9;
constexpr qreal textPortTop = 21;
constexpr qreal textOutputGutter = 78;
constexpr qreal maxTextWidth = 480;
constexpr qreal textPreviewMaxHeight = 226;
constexpr qreal textPreviewPaddingY = 12;
constexpr double initialRecordingSpan = 1.0;
constexpr qreal controlHeight = 40;
constexpr QRectF switchTrack{10, 9, 40, 22};
constexpr QRectF colorPlane{15, 96, 210, 104};
constexpr QRectF hueStrip{15, 212, 210, 14};
constexpr QRectF colorSwatch{15, 237, 26, 17};
constexpr QRectF screenColorButton{15, 51, 30, 30};
constexpr QRectF colorModelTabs{15, 265, 210, 24};
constexpr QSizeF fileCardSize{254, 153};

QString fileDisplayName(const QString &path)
{
    const QString name = QFileInfo(path).fileName();
    return name.isEmpty() ? path : name;
}

QPointF boundedNodePosition(QPointF position)
{
    constexpr double limit = Graph::nodePositionLimit;
    return {std::clamp(position.x(), -limit, limit), std::clamp(position.y(), -limit, limit)};
}

#ifdef Q_OS_WIN
QImage shellThumbnail(const QString &path)
{
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialized))
        return {};
    const auto uninitialize = qScopeGuard([] { CoUninitialize(); });
    const QString nativePath = QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath());
    IShellItemImageFactory *factory = nullptr;
    if (FAILED(SHCreateItemFromParsingName(reinterpret_cast<PCWSTR>(nativePath.utf16()), nullptr, IID_PPV_ARGS(&factory))))
        return {};
    const auto release = qScopeGuard([factory] { factory->Release(); });
    HBITMAP bitmap = nullptr;
    // Only show a cached thumbnail, without asking the Shell to open the bound file.
    const auto flags = SIIGBF_THUMBNAILONLY | SIIGBF_INCACHEONLY | SIIGBF_BIGGERSIZEOK;
    if (FAILED(factory->GetImage({96, 96}, flags, &bitmap)))
        return {};
    const auto destroy = qScopeGuard([bitmap] { DeleteObject(bitmap); });
    return QImage::fromHBITMAP(bitmap);
}
#endif

enum class ColorControl { Plane, Hue, Screen, First, Second, Third };
constexpr std::array componentControls{ColorControl::First, ColorControl::Second, ColorControl::Third};
constexpr std::array sliderModels{ColorModel::Rgb, ColorModel::Hsv, ColorModel::Hsl};
const std::array<QString, 3> sliderFormats{"rgb", "hsv", "hsl"};
const std::array<QString, 3> sliderLabels{"RGB", "HSV", "HSL"};

QRectF componentTrack(int index) { return {43, 306.0 + 24 * index, 137, 6}; }

struct ColorPickerState {
    ColorSelection selection;
    QString outputFormat;
    ColorModel model = ColorModel::Rgb;
    bool screenButtonHovered = false;
    std::optional<ColorControl> pressed;
};

qreal lowestPort(qsizetype inputs, qsizetype outputs)
{
    return portTop + portSpacing * (std::max<qsizetype>(1, std::max(inputs, outputs)) - 1);
}

QSizeF cardSize(const ModuleDefinition &definition, const QJsonObject &parameters, QSizeF customSize = {})
{
    if (definition.id == "control")
        return {hasPauseControl(parameters) ? 128. : 84., controlHeight};
    if (definition.id == colorPickerType)
        return {240, 374};
    if (definition.id == fileModuleType)
        return fileCardSize;
    if (definition.resizable()) {
        if (customSize.isValid())
            return customSize;
        if (definition.displaysSpectrum)
            return {436, 277};
        if (definition.displaysImage)
            return imageViewerDefaultSize;
        if (definition.displaysPlainText)
            return {320, Graph::minTextPreviewHeight};
        return definition.recordsWaveform ? QSizeF(488, 317) : QSizeF(352, 248);
    }
    if (definition.displaysText)
        return {92, 42};
    const qreal last = lowestPort(modulePorts(definition, parameters, false).size(), modulePorts(definition, parameters, true).size());
    return {234, last + 47};
}

QColor portColor(DataType type, const ThemeColors &colors, const QString &id)
{
    if (type == DataType::Control || type == DataType::Switch)
        return colors.control;
    if (type == DataType::Image || type == DataType::ImageOrBytes || type == DataType::Color)
        return colors.image;
    if (type == DataType::WaveformChannel && channelPortIndex(id) >= 0)
        return waveformChannelColor(channelPortIndex(id), colors);
    if (type == DataType::Any || type == DataType::Waveform)
        return colors.accent;
    if (type == DataType::FileRead || type == DataType::FileWrite)
        return colors.number;
    return type == DataType::Number ? colors.number : colors.bytes;
}

QPainterPath wirePath(QPointF from, QPointF to)
{
    const qreal dx = to.x() - from.x();
    const qreal distance = std::clamp(std::abs(dx) * 0.5, dx >= 0 ? 12.0 : 42.0, 220.0);
    QPainterPath path(from);
    path.cubicTo(from + QPointF(distance, 0), to - QPointF(distance, 0), to);
    return path;
}
}

class NodeItem final : public QGraphicsItem {
public:
    static constexpr int Type = UserType + 1;

    NodeItem(const Node &node, const ThemeColors &colors, QFont font)
        : id(node.id), definition(*moduleDefinition(node.type)), colors(colors)
    {
        if (definition.scope)
            capture = std::make_unique<ScopeCapture>();
        if (definition.recordsWaveform)
            recording = std::make_unique<WaveformRecording>();
        if (definition.id == colorPickerType)
            picker.emplace();
        if (definition.displaysText || definition.displaysPlainText) {
            font.setPixelSize(definition.displaysPlainText ? 15 : 19);
            font.setWeight(definition.displaysPlainText ? QFont::Normal : QFont::DemiBold);
            displayLayout.setFont(font);
            displayLayout.setCacheEnabled(true);
            QTextOption options;
            options.setAlignment(Qt::AlignLeft | Qt::AlignAbsolute);
            options.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
            if (definition.displaysPlainText)
                options.setTabStopDistance(QFontMetricsF(font).horizontalAdvance(' ') * 4);
            displayLayout.setTextOption(options);
            if (definition.displaysText)
                layoutDisplayText();
        }
        applySettings(node);
        setFlags(ItemIsSelectable | ItemSendsGeometryChanges);
        if (isConsole() || picker) {
            setAcceptHoverEvents(true);
            setFlag(ItemIsFocusable);
        }
        if (definition.id != fileModuleType)
            setToolTip(definition.description);
        applyPlacement(node);
    }

    int type() const override { return Type; }
    QRectF card() const { return {{0, 0}, dimensions}; }
    QRectF boundingRect() const override { return card().adjusted(-12, -5, 12, 7); }

    bool positionLocked() const { return !flags().testFlag(ItemIsMovable); }
    QRectF lockBadge() const { return {dimensions.width() - 9, -5, 18, 18}; }

    void applyPlacement(const Node &node)
    {
        // Only the model can place a locked card, e.g. when loading or pasting it.
        if (pos() != node.position) {
            setFlag(ItemIsMovable, true);
            setPos(node.position);
        }
        setFlag(ItemIsMovable, !node.positionLocked);
        hitShape.clear();
        update();
    }

    bool onResizeGrip(QPointF position) const
    {
        return resizable() && QRectF(card().bottomRight() - QPointF(25, 25), QSizeF(24, 24)).contains(position);
    }

    QSizeF fittedResize(QSizeF requested) const
    {
        const int lanes = recording ? recordingLanes() : 1;
        const qreal minimumHeight = definition.displaysPlainText ? Graph::minTextPreviewHeight
            : lanes > 1 ? recorderChartTop + 18 + 28 + lanes * 68 : Graph::minScopeHeight;
        const qreal minimumWidth = hasChannelOutputs() ? 332 : Graph::minScopeWidth;
        return {std::clamp(requested.width(), minimumWidth, Graph::maxScopeSize),
                std::clamp(requested.height(), minimumHeight, Graph::maxScopeSize)};
    }

    void setCardSize(QSizeF size)
    {
        if (dimensions != size) {
            prepareGeometryChange();
            invalidateFrame();
            hitShape.clear();
            dimensions = size;
            update();
        }
    }

    void resizeCard(QSizeF size)
    {
        const bool reflow = dimensions.width() != size.width();
        setCardSize(size);
        if (recording)
            invalidateRecordingFrame();
        if (definition.displaysPlainText) {
            textSizePinned = true;
            if (reflow)
                layoutDisplayText();
            else
                textScroll = std::min(textScroll, textScrollLimit());
        }
    }

    QPainterPath shape() const override
    {
        if (hitShape.isEmpty()) {
            hitShape.addRoundedRect(card(), cardRadius, cardRadius);
            if (positionLocked())
                hitShape.addEllipse(lockBadge());
            for (bool output : {false, true}) {
                for (qsizetype index = 0; index < ports(output).size(); ++index)
                    hitShape.addEllipse(portPosition(output, index), 9, 9);
            }
            hitShape.setFillRule(Qt::WindingFill);
        }
        return hitShape;
    }

    const QList<PortDefinition> &ports(bool output) const { return output ? outputPorts : inputPorts; }

    const PortDefinition *port(bool output, const QString &id) const
    {
        for (const auto &candidate : ports(output)) {
            if (candidate.id == id)
                return &candidate;
        }
        return nullptr;
    }

    QPointF portPosition(bool output, const QString &id, DataType *type = nullptr) const
    {
        const auto &list = ports(output);
        for (qsizetype index = 0; index < list.size(); ++index) {
            if (list.at(index).id == id) {
                if (type)
                    *type = list.at(index).type;
                return portPosition(output, index);
            }
        }
        return {};
    }

    QPointF portPosition(bool output, qsizetype index) const
    {
        qreal y = (definition.displaysText ? textPortTop : portTop) + portSpacing * index;
        if (definition.displaysPlainText)
            y = textPortTop;
        if (definition.displaysImage || (output && isConsole()))
            y = dimensions.height() / 2;
        if (output && recording) {
            const auto &id = outputPorts.at(index).id;
            if (id == waveformViewportPort)
                y = 20;
            else if (id != fileDestinationPort)
                y = portTop + portSpacing * (channelPortIndex(id) + 1);
        }
        return {output ? dimensions.width() : 0, y};
    }

    const PortDefinition *nearbyPort(bool output, QPointF position, qreal radius) const
    {
        if (std::abs(position.x() - (output ? dimensions.width() : 0)) > radius)
            return nullptr;
        const auto &list = ports(output);
        const PortDefinition *nearest = nullptr;
        qreal best = radius * radius;
        for (qsizetype i = 0; i < list.size(); ++i) {
            const QPointF offset = position - portPosition(output, i);
            const qreal distance = QPointF::dotProduct(offset, offset);
            if (distance <= best) {
                nearest = &list.at(i);
                best = distance;
            }
        }
        return nearest;
    }

    ~NodeItem() override { invalidateFrame(); }

    void invalidateFrame()
    {
#ifdef FANTASYHOST_OPENGL
        if (frameKey && frameKey->isValid())
            QPixmapCache::remove(*frameKey);
        frameKey.reset();
#endif
    }

    void drawFrame(QPainter *painter) const
    {
        const QRectF frame = card();
        painter->setPen(Qt::NoPen);
        painter->setBrush(colors.shadow);
        painter->drawRoundedRect(frame.translated(0, 3), cardRadius, cardRadius);
        painter->setBrush(colors.card);
        painter->setPen(QPen(failed ? colors.error : isSelected() ? colors.accent : colors.border, isSelected() ? 2 : 1));
        painter->drawRoundedRect(frame, cardRadius, cardRadius);
        const qreal radius = definition.displaysText || definition.displaysImage || definition.displaysPlainText ? 4.5 : 5.5;
        painter->setPen(QPen(colors.canvas, 2));
        for (bool output : {false, true}) {
            const auto &list = ports(output);
            for (qsizetype index = 0; index < list.size(); ++index) {
                const auto &port = list.at(index);
                painter->setBrush(portColor(port.type, colors, port.id));
                painter->drawEllipse(portPosition(output, index), radius, radius);
            }
        }
    }

#ifdef FANTASYHOST_OPENGL
    bool paintCachedFrame(QPainter *painter)
    {
        // Cache only outlines, shadows and ports. Text and data stay in the live pass.
        const QTransform transform = painter->deviceTransform();
        const qreal scale = transform.m11();
        if (scale <= 0 || transform.type() > QTransform::TxScale || scale != transform.m22())
            return false;
        if (cachedScale != scale || cachedSelected != isSelected() || cachedFailed != failed) {
            invalidateFrame();
            cachedScale = scale;
            cachedSelected = isSelected();
            cachedFailed = failed;
            // Don't upload new textures for every step of a wheel gesture.
            return false;
        }
        const QRect pixels = QTransform::fromScale(scale, scale).mapRect(boundingRect()).toAlignedRect();
        // Leave oversized panels on the vector path. Bound a 32-bit layer to 2 MiB.
        constexpr qint64 maxFramePixels = 512 * 1024;
        if (qint64(pixels.width()) * pixels.height() > maxFramePixels)
            return false;

        QPixmap layer;
        if (frameKey) {
            // When Qt evicts us, avoid competing for space again on every repaint.
            if (!QPixmapCache::find(*frameKey, &layer))
                return false;
        } else {
            layer = QPixmap(pixels.size());
            if (layer.isNull())
                return false;
            layer.fill(Qt::transparent);
            QPainter raster(&layer);
            raster.setRenderHint(QPainter::Antialiasing);
            raster.translate(-pixels.topLeft());
            raster.scale(scale, scale);
            drawFrame(&raster);
            raster.end();
            frameKey = QPixmapCache::insert(layer);
        }
        // Snap only the texture origin, never the view transform or wire endpoints.
        const QPointF origin(transform.dx(), transform.dy());
        const QPointF pos = (pixels.topLeft() + origin.toPoint() - origin) / scale;
        painter->drawPixmap(QRectF(pos, QSizeF(pixels.size()) / scale), layer, layer.rect());
        return true;
    }
#endif

    void paint(QPainter *painter, const QStyleOptionGraphicsItem *, QWidget *) override
    {
        painter->setRenderHint(QPainter::Antialiasing);
        const QRectF frame = card();
        const qreal cardWidth = dimensions.width();
        const bool minimalPreview = isConsole() || definition.displaysImage || definition.displaysPlainText;
        const qreal zoom = QStyleOptionGraphicsItem::levelOfDetailFromTransform(painter->worldTransform());
        if (zoom < detailZoom) {
            painter->fillRect(frame, failed ? colors.error : isSelected() ? colors.accent : colors.muted);
            return;
        }
#ifdef FANTASYHOST_OPENGL
        if (painter->paintEngine()->type() != QPaintEngine::OpenGL2 || !paintCachedFrame(painter))
#endif
            drawFrame(painter);

        if (definition.displaysText) {
            painter->setPen(colors.text);
            displayLayout.draw(painter, QPointF(textPaddingX, textPaddingY));
        }

        QFont font = scene()->font();
        if (!definition.displaysText && !minimalPreview) {
            font.setPixelSize(15);
            font.setWeight(QFont::DemiBold);
            painter->setFont(font);
            painter->setPen(colors.text);
            painter->drawText(QRectF(15, 0, cardWidth - 38, 39), Qt::AlignLeft | Qt::AlignVCenter, definition.name);
            if (failed) {
                painter->setPen(Qt::NoPen);
                painter->setBrush(colors.error);
                painter->drawEllipse(QPointF(cardWidth - (port(true, waveformViewportPort) ? 102 : 17), 20), 3.5, 3.5);
            }
            painter->setPen(colors.border);
            painter->drawLine(QPointF(14, 40), QPointF(cardWidth - 14, 40));
        }

        font.setPixelSize(12);
        font.setWeight(QFont::Normal);
        painter->setFont(font);
        for (bool output : {false, true}) {
            if (minimalPreview || (definition.displaysText && !output))
                continue;
            const auto &list = ports(output);
            for (qsizetype index = 0; index < list.size(); ++index) {
                const PortDefinition &port = list.at(index);
                const QPointF position = portPosition(output, index);
                painter->setPen(colors.muted);
                const bool waveInput = (capture || recording || definition.displaysSpectrum) && !output
                    && port.type != DataType::FileRead;
                qreal labelWidth = waveInput ? chartLeft() - 16 : cardWidth / 2 - 13;
                if (definition.displaysText)
                    labelWidth = textOutputGutter - 12;
                else if (output && port.type == DataType::WaveformChannel)
                    labelWidth = 32;
                const QRectF label(output ? cardWidth - 13 - labelWidth : 12, position.y() - 9, labelWidth, 18);
                painter->drawText(label, Qt::AlignVCenter | (output ? Qt::AlignRight : Qt::AlignLeft),
                                  painter->fontMetrics().elidedText(port.label, Qt::ElideRight, label.width()));
            }
        }

        if (capture)
            paintPlot(*painter);
        else if (recording) {
            // Reading samples from disk is only needed for a visible, detailed chart.
            const QRectF chart = recordingChart();
            if (!recordingFrame) {
                const int columns = std::max(1, qRound(waveformPlotRect(chart, recordingLanes()).width()));
                recordingFrame = waveformFrame(*recording, recordingView, recordingChannels(), columns);
            }
            paintWaveform(*painter, chart, *recordingFrame, recordingLayout, colors, recordingHover);
        } else if (definition.displaysSpectrum)
            paintSpectrum(*painter, recordingChart(), spectrum, colors);
        else if (definition.displaysImage)
            paintImage(*painter);
        else if (definition.displaysPlainText)
            paintPlainText(*painter);
        else if (isConsole())
            paintControlConsole(*painter);
        else if (picker)
            paintColorPicker(*painter);
        else if (definition.id == fileModuleType)
            paintFile(*painter);
        else if (!definition.displaysText) {
            painter->setPen(failed ? colors.error : colors.muted);
            const QString label = shownStatus.isEmpty() ? (definition.manualOpen ? definition.closedStatus : QString("等待输入")) : shownStatus;
            painter->drawText(QRectF(14, lowestPort(inputPorts.size(), outputPorts.size()) + 16, cardWidth - 28, 22),
                              Qt::AlignLeft | Qt::AlignVCenter, painter->fontMetrics().elidedText(label, Qt::ElideRight, cardWidth - 28));
        }
        if (resizable() && (!minimalPreview || isSelected())) {
            const QPointF corner = frame.bottomRight();
            painter->setPen(QPen(isSelected() ? colors.accent : colors.muted, 1.35, Qt::SolidLine, Qt::RoundCap));
            painter->drawLine(corner - QPointF(7, 15), corner - QPointF(15, 7));
            painter->drawLine(corner - QPointF(7, 10), corner - QPointF(10, 7));
        }
        if (positionLocked()) {
            const auto badge = lockBadge();
            painter->setPen(Qt::NoPen);
            painter->setBrush(isSelected() ? colors.accent : colors.muted);
            painter->drawEllipse(badge);
            painter->setBrush(Qt::NoBrush);
            paintWorkspaceIcon(*painter, WorkspaceIcon::Lock, badge.adjusted(2, 2, -2, -2),
                               isSelected() ? colors.onAccent : colors.card);
        }
    }

    bool applySettings(const Node &node)
    {
        const auto previousSize = dimensions;
        const auto nextPorts = modulePorts(definition, node.parameters, false);
        const auto nextOutputs = modulePorts(definition, node.parameters, true);
        const auto nextSize = cardSize(definition, node.parameters, node.customSize);
        if (isConsole()) {
            consoleHasPause = hasPauseControl(node.parameters);
            setHoveredControl({});
            pressedControl.reset();
            keyboardControl.reset();
        }
        if (picker) {
            const QString inputFormat = node.parameters.value(colorInputFormat).toString();
            picker->model = inputFormat == "hsv" ? ColorModel::Hsv : inputFormat == "hsl" ? ColorModel::Hsl : ColorModel::Rgb;
            picker->outputFormat = node.parameters.value(colorOutputFormat).toString();
            const QColor stored(node.parameters.value(colorPort).toString());
            if (stored != picker->selection.color())
                picker->selection.setColor(stored);
        }
        if (definition.id == fileModuleType)
            applyFileBinding(node.parameters);
        const bool changed = nextPorts != inputPorts || nextOutputs != outputPorts;
        if (changed) {
            prepareGeometryChange();
            invalidateFrame();
            hitShape.clear();
            inputPorts = nextPorts;
            outputPorts = nextOutputs;
        }
        if (definition.displaysText)
            fitDisplayText();
        else if (!recording)
            setCardSize(nextSize);
        if (definition.displaysPlainText) {
            textSizePinned = node.customSize.isValid();
            layoutDisplayText();
        }
        if (capture) {
            capture->configure(node.parameters);
            if (!paused)
                shownScope = capture->frame();
        }
        if (recording) {
            recordingRate = node.parameters.value("sampleRate").toInt(1000);
            configuredChannels = scopeChannels(node.parameters);
            recordingLayout = node.parameters.value("viewLayout") == "separate" ? WaveformLayout::Separate : WaveformLayout::Overlay;
            resizeCard(fittedResize(nextSize));
        }
        update();
        return changed || dimensions != previousSize;
    }

    void push(int channel, const QList<double> &values, QString &error)
    {
        if (capture && !paused)
            capture->append(channel, values);
        if (recording && !failed && !recording->append(channel, values, recordingRate, error))
            failed = true;
    }

    bool isPaused() const { return paused; }

    void setPaused(bool value)
    {
        if (capture) {
            paused = value;
            if (!paused)
                capture->clear();
            presentValues();
        }
    }

    void rearm()
    {
        if (capture) {
            paused = false;
            capture->rearm();
            presentValues();
        }
    }

    bool setStatus(const QString &status)
    {
        if (shownStatus == status || capture || recording || definition.displaysSpectrum || definition.displaysText
            || isConsole() || picker || definition.id == fileModuleType)
            return false;
        shownStatus = status;
        return (!definition.displaysPlainText || shownText.isEmpty()) && (!definition.displaysImage || image.isNull());
    }
    const QString &displayText() const { return pendingText; }
    void setDisplayText(const QString &text) { pendingText = text; }
    bool scrollPlainText(const QPointF &position, qreal steps)
    {
        if (!definition.displaysPlainText || steps == 0 || !textPreview().contains(position) || textScrollLimit() == 0)
            return false;
        const qreal distance = QFontMetricsF(displayLayout.font()).lineSpacing() * 3 * steps;
        textScroll = std::clamp(textScroll - distance, 0.0, textScrollLimit());
        update();
        return true;
    }
    void setSpectrum(const SpectrumFrame &frame) { spectrum = frame; update(); }
    void setImage(const QImage &frame) { image = frame; update(); }

    void setControlState(ControlState state)
    {
        if (consoleState == state)
            return;
        consoleState = state;
        if (keyboardControl == ControlAction::PauseResume && !controlCommandFor(*keyboardControl, state))
            keyboardControl = ControlAction::RunStop;
        update();
    }

    QString controlToolTip(QPointF position) const
    {
        if (positionLocked() && lockBadge().contains(position))
            return "位置已固定，右键可解除固定";
        if (pickerControlsVisible() && screenColorButton.contains(position))
            return "屏幕取色";
        if (const auto action = controlAt(position)) {
            if (const auto command = controlCommandFor(*action, consoleState))
                return controlCommandLabel(*command);
            return "启动后可暂停";
        }
        return {};
    }

    Qt::CursorShape cursorAt(QPointF position, WaveformHit hit) const
    {
        if (onResizeGrip(position))
            return Qt::SizeFDiagCursor;
        if (nearbyPort(false, position, 9) || nearbyPort(true, position, 9))
            return Qt::CrossCursor;
        if (const auto action = controlAt(position))
            return controlCommandFor(*action, consoleState) ? Qt::PointingHandCursor : Qt::ArrowCursor;
        if (colorModelAt(position) || colorControlAt(position))
            return Qt::PointingHandCursor;
        if (hit.isAxis())
            return hit.region == WaveformRegion::TimeAxis ? Qt::SizeHorCursor : Qt::SizeVerCursor;
        return Qt::ArrowCursor;
    }

    bool presentValues()
    {
        const bool textChanged = shownText != pendingText;
        if (textChanged) {
            if (definition.displaysPlainText && !pendingText.startsWith(shownText))
                textScroll = 0;
            shownText = pendingText;
            layoutDisplayText();
            if (definition.displaysText)
                fitDisplayText();
        }
        if (capture && !paused)
            shownScope = capture->frame();
        if (recording)
            invalidateRecordingFrame();
        update();
        return textChanged;
    }

    QUuid id;
    const ModuleDefinition &definition;
    bool failed = false;
    std::function<void(QPointF)> moved;
    std::function<void(bool)> recordingFollowChanged;
    std::function<void(ControlAction)> controlActivated;
    std::function<void(const QColor &)> colorPicked;
    std::function<void(const QString &)> colorFormatPicked;
    std::function<void()> screenColorRequested;

    QString pickerText(const QString &format) const { return picker ? picker->selection.text(format) : QString(); }

    void setPickerColor(const QColor &color)
    {
        if (picker && color.isValid()) {
            picker->selection.setColor(color);
            publishPickerColor();
        }
    }

    qint64 recordingSamples() const { return recording ? recording->sampleCount() : 0; }
    bool recordingFollowing() const { return recording && followLatest; }

    bool setRecordingFollowing(bool following)
    {
        if (!recording || followLatest == following)
            return false;
        followLatest = following;
        if (recordingFollowChanged)
            recordingFollowChanged(following);
        return true;
    }

    WaveformHit recordingHit(QPointF position) const
    {
        return recording ? waveformHit(recordingChart(), recordingLanes(), position) : WaveformHit{};
    }

    void setRecordingHover(WaveformHover hover)
    {
        if (recordingHover.hit.region != hover.hit.region || recordingHover.hit.lane != hover.hit.lane
            || (hover.hit.region == WaveformRegion::Plot && (recordingHover.position != hover.position || recordingHover.radius != hover.radius))) {
            recordingHover = hover;
            update();
        }
    }

    bool adjustRecording(WaveformHit hit, QPointF position, double steps, bool pan)
    {
        refreshRecordingBounds();
        const WaveformView previous = recordingView;
        const QRectF plot = waveformPlotRect(recordingChart(), recordingLanes(), hit.lane);
        const bool time = hit.region == WaveformRegion::TimeAxis;
        const bool zoomingLive = time && !pan && followLatest;
        const QPointF anchor(zoomingLive ? 1.0 : (position.x() - plot.left()) / plot.width(),
                             (plot.bottom() - position.y()) / plot.height());
        auto limits = recordingGestureLimits();
        if (zoomingLive)
            limits.time.high = std::max(limits.time.high, initialRecordingSpan);
        adjustWaveformView(recordingView, limits, time ? (pan ? WaveformGesture::PanTime : WaveformGesture::ZoomTime)
                                                      : (pan ? WaveformGesture::PanValue : WaveformGesture::ZoomValue),
                           steps, anchor);
        if (time && !(recordingView.time == previous.time)) {
            if (pan)
                setRecordingFollowing(false);
            else
                liveTimeSpan = recordingView.time.span();
        }
        return finishRecordingMove(previous);
    }

    bool dragRecording(WaveformHit hit, QPointF delta)
    {
        refreshRecordingBounds();
        const WaveformView previous = recordingView;
        const QRectF plot = waveformPlotRect(recordingChart(), recordingLanes(), std::min(hit.lane, recordingLanes() - 1));
        const double fraction = hit.region == WaveformRegion::TimeAxis ? -delta.x() / plot.width() : delta.y() / plot.height();
        panWaveformAxis(recordingView, recordingGestureLimits(), hit.region, fraction);
        if (hit.region == WaveformRegion::TimeAxis && !(recordingView.time == previous.time))
            setRecordingFollowing(false);
        return finishRecordingMove(previous);
    }

    void fitRecording()
    {
        if (recording) {
            setRecordingFollowing(false);
            recordingView = recordingLimits = recording->bounds();
            invalidateRecordingFrame();
            update();
        }
    }

    void clearRecording(const Node &node)
    {
        recording->clear();
        recordingView = recordingLimits = {};
        setRecordingFollowing(true);
        failed = false;
        applySettings(node);
    }

    void replaceRecording(std::unique_ptr<WaveformRecording> loaded)
    {
        if (!recording || !loaded)
            return;
        recording = std::move(loaded);
        failed = false;
        recordingHover = {};
        recordingLimits = recording->bounds();
        recordingView = recordingLimits;
        liveTimeSpan = std::max(initialRecordingSpan, recordingView.time.span());
        followLatest = true;
        invalidateRecordingFrame();
        update();
    }

    WaveformCsvSnapshot recordingCsv() const { return recording ? recording->csvSnapshot() : WaveformCsvSnapshot(); }
    bool hasRecordingViewport() const { return recording && (port(true, waveformViewportPort) || hasChannelOutputs()); }
    WaveformPacket recordingViewport() const
    {
        return hasRecordingViewport() ? recording->viewport(recordingView, recordingChannels()) : WaveformPacket{};
    }

    bool exportRecordingImage(const QString &path, QString &error) const
    {
        if (!recording) {
            error = "未找到波形记录器。";
            return false;
        }
        return saveWaveformImage(path, recordingChart().size(), *recording, recordingView, recordingChannels(), recordingLayout, colors, error);
    }

protected:
    void hoverMoveEvent(QGraphicsSceneHoverEvent *event) override
    {
        if (picker)
            setScreenButtonHovered(pickerControlsVisible() && screenColorButton.contains(event->pos()));
        else
            setHoveredControl(controlAt(event->pos()));
        QGraphicsItem::hoverMoveEvent(event);
    }

    void hoverLeaveEvent(QGraphicsSceneHoverEvent *event) override
    {
        if (picker)
            setScreenButtonHovered(false);
        else
            setHoveredControl({});
        QGraphicsItem::hoverLeaveEvent(event);
    }

    void mousePressEvent(QGraphicsSceneMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton) {
            if (const auto model = colorModelAt(event->pos())) {
                selectCardControl();
                if (colorFormatPicked)
                    colorFormatPicked(sliderFormats[*model]);
                event->accept();
                return;
            }
            if (const auto control = colorControlAt(event->pos())) {
                selectCardControl();
                picker->pressed = control;
                if (*control == ColorControl::Screen) {
                    setScreenButtonHovered(true);
                    update(screenColorButton);
                } else {
                    adjustColor(*control, event->pos());
                }
                event->accept();
                return;
            }
            if (const auto action = controlAt(event->pos())) {
                selectCardControl();
                keyboardControl.reset();
                pressedControl = action;
                setHoveredControl(action);
                update();
                event->accept();
                return;
            }
        }
        QGraphicsItem::mousePressEvent(event);
    }

    void mouseMoveEvent(QGraphicsSceneMouseEvent *event) override
    {
        if (picker && picker->pressed) {
            if (*picker->pressed == ColorControl::Screen)
                setScreenButtonHovered(screenColorButton.contains(event->pos()));
            else
                adjustColor(*picker->pressed, event->pos());
            event->accept();
            return;
        }
        if (pressedControl) {
            setHoveredControl(controlAt(event->pos()));
            event->accept();
            return;
        }
        QGraphicsItem::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QGraphicsSceneMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && picker && picker->pressed) {
            const auto control = *std::exchange(picker->pressed, std::nullopt);
            if (control == ColorControl::Screen) {
                setScreenButtonHovered(false);
                update(screenColorButton);
                if (screenColorButton.contains(event->pos()) && screenColorRequested)
                    screenColorRequested();
            } else {
                adjustColor(control, event->pos());
            }
            event->accept();
            return;
        }
        if (event->button() == Qt::LeftButton && pressedControl) {
            const auto action = *pressedControl;
            pressedControl.reset();
            setHoveredControl(controlAt(event->pos()));
            update();
            if (hoveredControl == action && controlCommandFor(action, consoleState) && controlActivated)
                controlActivated(action);
            event->accept();
            return;
        }
        QGraphicsItem::mouseReleaseEvent(event);
    }

    void keyPressEvent(QKeyEvent *event) override
    {
        if (isConsole() && (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right)) {
            keyboardControl = event->key() == Qt::Key_Right && consoleHasPause
                && controlCommandFor(ControlAction::PauseResume, consoleState) ? ControlAction::PauseResume : ControlAction::RunStop;
            update();
            event->accept();
            return;
        }
        if (isConsole() && (event->key() == Qt::Key_Enter || event->key() == Qt::Key_Return)) {
            const auto action = keyboardControl.value_or(ControlAction::RunStop);
            keyboardControl = action;
            update();
            if (!event->isAutoRepeat() && controlCommandFor(action, consoleState) && controlActivated)
                controlActivated(action);
            event->accept();
            return;
        }
        QGraphicsItem::keyPressEvent(event);
    }

    void focusOutEvent(QFocusEvent *event) override
    {
        if (keyboardControl) {
            keyboardControl.reset();
            update();
        }
        QGraphicsItem::focusOutEvent(event);
    }

    bool sceneEvent(QEvent *event) override
    {
        if (event->type() == QEvent::UngrabMouse && picker) {
            if (std::exchange(picker->pressed, std::nullopt) == ColorControl::Screen) {
                setScreenButtonHovered(false);
                update(screenColorButton);
            }
        }
        if (event->type() == QEvent::UngrabMouse && pressedControl) {
            pressedControl.reset();
            setHoveredControl({});
            update();
        }
        return QGraphicsItem::sceneEvent(event);
    }

    QVariant itemChange(GraphicsItemChange change, const QVariant &value) override
    {
        if (change == ItemPositionChange) {
            if (positionLocked())
                return pos();
            const QPointF point = value.toPointF();
            constexpr double limit = Graph::nodePositionLimit;
            return QPointF(std::clamp(point.x(), -limit, limit), std::clamp(point.y(), -limit, limit));
        }
        if (change == ItemPositionHasChanged && moved)
            moved(value.toPointF());
        if (change == ItemSelectedHasChanged)
            setZValue(value.toBool() ? 1 : 0);
        return QGraphicsItem::itemChange(change, value);
    }

private:
    bool isConsole() const { return definition.id == "control"; }

    void selectCardControl()
    {
        if (!isSelected()) {
            scene()->clearSelection();
            setSelected(true);
        }
        setFocus(Qt::MouseFocusReason);
    }

    bool pickerControlsVisible() const
    {
        if (!picker)
            return false;
        const auto views = scene()->views();
        return views.isEmpty() || views.first()->transform().m11() >= detailZoom;
    }

    void setScreenButtonHovered(bool hovered)
    {
        if (picker->screenButtonHovered != hovered) {
            picker->screenButtonHovered = hovered;
            update(screenColorButton);
        }
    }

    std::optional<int> colorModelAt(QPointF point) const
    {
        if (!pickerControlsVisible() || !colorModelTabs.contains(point))
            return std::nullopt;
        return std::clamp(int((point.x() - colorModelTabs.left()) / (colorModelTabs.width() / 3)), 0, 2);
    }

    std::optional<ColorControl> colorControlAt(QPointF point) const
    {
        if (!pickerControlsVisible())
            return std::nullopt;
        if (screenColorButton.contains(point))
            return ColorControl::Screen;
        if (colorPlane.contains(point))
            return ColorControl::Plane;
        if (hueStrip.adjusted(0, -4, 0, 4).contains(point))
            return ColorControl::Hue;
        for (int i = 0; i < 3; ++i) {
            if (componentTrack(i).adjusted(-5, -7, 5, 7).contains(point))
                return componentControls[i];
        }
        return std::nullopt;
    }

    void adjustColor(ColorControl control, QPointF point)
    {
        const ColorModel model = control == ColorControl::Hue || control == ColorControl::Plane ? ColorModel::Hsv : picker->model;
        auto values = picker->selection.components(model);
        const auto horizontal = [point](const QRectF &rect) {
            return std::clamp((point.x() - rect.left()) / rect.width(), 0.0, 1.0);
        };
        if (control == ColorControl::Hue) {
            values[0] = horizontal(hueStrip);
        } else if (control == ColorControl::Plane) {
            values[1] = horizontal(colorPlane);
            values[2] = std::clamp((colorPlane.bottom() - point.y()) / colorPlane.height(), 0.0, 1.0);
        } else {
            const int index = int(control) - int(ColorControl::First);
            const double maximum = model == ColorModel::Rgb ? 255 : index == 0 ? 360 : 100;
            values[index] = qRound(horizontal(componentTrack(index)) * maximum) / maximum;
        }
        if (values != picker->selection.components(model)) {
            picker->selection.setComponents(model, values);
            publishPickerColor();
        }
    }

    void publishPickerColor()
    {
        if (colorPicked)
            colorPicked(picker->selection.color());
        update();
    }

    void paintColorPicker(QPainter &painter) const
    {
        const auto hsv = picker->selection.components(ColorModel::Hsv);
        painter.setPen(colors.border);
        const bool hovered = picker->screenButtonHovered;
        painter.setBrush(hovered ? (picker->pressed == ColorControl::Screen ? colors.selection : colors.hover) : colors.surface);
        painter.drawRoundedRect(screenColorButton, 4, 4);
        const QRectF icon(screenColorButton.center() - QPointF(9, 9), QSizeF(18, 18));
        paintWorkspaceIcon(painter, WorkspaceIcon::Color, icon, colors.text);
        QLinearGradient saturation(colorPlane.topLeft(), colorPlane.topRight());
        saturation.setColorAt(0, Qt::white);
        saturation.setColorAt(1, QColor::fromHsvF(std::fmod(hsv[0], 1.0), 1, 1));
        painter.setPen(Qt::NoPen);
        painter.setBrush(saturation);
        painter.drawRoundedRect(colorPlane, 4, 4);

        QLinearGradient value(colorPlane.topLeft(), colorPlane.bottomLeft());
        value.setColorAt(0, Qt::transparent);
        value.setColorAt(1, Qt::black);
        painter.setBrush(value);
        painter.drawRoundedRect(colorPlane, 4, 4);

        QLinearGradient hue(hueStrip.topLeft(), hueStrip.topRight());
        for (int stop = 0; stop <= 6; ++stop)
            hue.setColorAt(stop / 6.0, QColor::fromHsvF((stop % 6) / 6.0, 1, 1));
        painter.setBrush(hue);
        painter.drawRoundedRect(hueStrip, 4, 4);

        const QPointF selection(colorPlane.left() + hsv[1] * colorPlane.width(),
                                colorPlane.bottom() - hsv[2] * colorPlane.height());
        const qreal hueX = hueStrip.left() + hsv[0] * hueStrip.width();
        const QLineF marker(hueX, hueStrip.top() - 2, hueX, hueStrip.bottom() + 2);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(Qt::black, 3));
        painter.drawEllipse(selection, 5, 5);
        painter.drawLine(marker);
        painter.setPen(QPen(Qt::white, 1.5));
        painter.drawEllipse(selection, 5, 5);
        painter.drawLine(marker);

        painter.setBrush(picker->selection.color());
        painter.setPen(colors.border);
        painter.drawRoundedRect(colorSwatch, 4, 4);
        painter.setPen(colors.text);
        const QRectF label(colorSwatch.right() + 8, colorSwatch.top(),
                           colorPlane.right() - colorSwatch.right() - 8, colorSwatch.height());
        const QString text = formatColorText(picker->selection.color(), picker->outputFormat);
        painter.drawText(label, Qt::AlignLeft | Qt::AlignVCenter,
                         painter.fontMetrics().elidedText(text, Qt::ElideRight, label.width()));
        paintColorComponents(painter);
    }

    void paintColorComponents(QPainter &painter) const
    {
        const ColorModel model = picker->model;
        for (int i = 0; i < 3; ++i) {
            const QRectF tab(colorModelTabs.left() + i * colorModelTabs.width() / 3, colorModelTabs.top(),
                             colorModelTabs.width() / 3, colorModelTabs.height());
            const bool active = sliderModels[i] == model;
            painter.setPen(active ? Qt::NoPen : QPen(colors.border));
            painter.setBrush(active ? colors.accent : colors.surface);
            painter.drawRoundedRect(tab.adjusted(1, 0, -1, 0), 4, 4);
            painter.setPen(active ? colors.onAccent : colors.text);
            painter.drawText(tab, Qt::AlignCenter, sliderLabels[i]);
        }
        const auto values = picker->selection.components(model);
        const QString letters = model == ColorModel::Rgb ? "RGB" : model == ColorModel::Hsv ? "HSV" : "HSL";
        for (int i = 0; i < 3; ++i) {
            const QRectF track = componentTrack(i);
            const QPointF thumb(track.left() + track.width() * values[i], track.center().y());
            painter.setPen(Qt::NoPen);
            painter.setBrush(colors.border);
            painter.drawRoundedRect(track, 3, 3);
            painter.setBrush(colors.accent);
            painter.drawRoundedRect(QRectF(track.left(), track.top(), thumb.x() - track.left(), track.height()), 3, 3);
            painter.setPen(QPen(colors.card, 1.5));
            painter.drawEllipse(thumb, 5, 5);
            painter.setPen(colors.text);
            const QRectF row(colorModelTabs.left(), thumb.y() - 9, colorModelTabs.width(), 18);
            painter.drawText(row, Qt::AlignLeft | Qt::AlignVCenter, letters.mid(i, 1));
            QString number = QString::number(qRound(values[i] * (model == ColorModel::Rgb ? 255 : i == 0 ? 360 : 100)));
            if (model != ColorModel::Rgb)
                number += i == 0 ? QChar(0xb0) : QChar('%');
            painter.drawText(row, Qt::AlignRight | Qt::AlignVCenter, number);
        }
    }

    QRectF controlButton(ControlAction action) const
    {
        if (!consoleHasPause)
            return switchTrack.adjusted(-4, -5, 0, 5);
        return {action == ControlAction::RunStop ? 8. : 42., 6, 28, 28};
    }

    std::optional<ControlAction> controlAt(QPointF position) const
    {
        if (!isConsole())
            return std::nullopt;
        const auto views = scene()->views();
        if (!views.isEmpty() && views.first()->transform().m11() < detailZoom)
            return std::nullopt;
        if (controlButton(ControlAction::RunStop).contains(position))
            return ControlAction::RunStop;
        if (consoleHasPause && controlButton(ControlAction::PauseResume).contains(position))
            return ControlAction::PauseResume;
        return std::nullopt;
    }

    void setHoveredControl(std::optional<ControlAction> action)
    {
        if (hoveredControl == action)
            return;
        hoveredControl = action;
        update();
    }

    void paintControlConsole(QPainter &painter) const
    {
        if (!consoleHasPause) {
            const bool on = consoleState != ControlState::Stopped;
            const bool hovered = hoveredControl == ControlAction::RunStop;
            const QColor track = on ? (hovered ? colors.accentHover : colors.accent)
                                    : (hovered ? colors.muted : colors.disabled);
            painter.setPen(Qt::NoPen);
            painter.setBrush(track);
            painter.drawRoundedRect(switchTrack, 11, 11);
            const QPointF center(on ? 39 : 21, switchTrack.center().y());
            painter.setBrush(on ? colors.onAccent : colors.card);
            const qreal radius = hovered && pressedControl ? 7 : 8;
            painter.drawEllipse(center, radius, radius);
            if (keyboardControl && hasFocus()) {
                painter.setPen(QPen(colors.text, 1));
                painter.setBrush(Qt::NoBrush);
                painter.drawRoundedRect(switchTrack.adjusted(-2, -2, 2, 2), 13, 13);
            }
            painter.setPen(on ? colors.accent : colors.muted);
            const auto label = consoleState == ControlState::Paused ? "暂停" : on ? "开" : "关";
            painter.drawText(QRectF(51, 0, 26, controlHeight), Qt::AlignCenter, label);
            return;
        }
        for (ControlAction action : {ControlAction::RunStop, ControlAction::PauseResume}) {
            const bool primary = action == ControlAction::RunStop;
            const auto command = controlCommandFor(action, consoleState);
            const QRectF button = controlButton(action);
            const bool hovered = command && hoveredControl == action;
            const QColor fill = primary ? (hovered ? colors.accentHover : colors.accent)
                : (hovered && pressedControl == action ? colors.selection : hovered ? colors.hover : colors.surface);
            painter.setPen(QPen(keyboardControl == action && hasFocus() ? colors.text : primary ? fill : colors.border, 1));
            painter.setBrush(fill);
            painter.drawRoundedRect(button, 6, 6);
            const WorkspaceIcon icon = command == ControlCommand::Stop ? WorkspaceIcon::Stop
                : (!command || command == ControlCommand::Pause ? WorkspaceIcon::Pause : WorkspaceIcon::Play);
            const QColor foreground = !command ? colors.disabled : primary ? colors.onAccent : colors.text;
            paintWorkspaceIcon(painter, icon, button.adjusted(5, 5, -5, -5), foreground);
        }
        const qreal left = controlButton(ControlAction::PauseResume).right() + 7;
        painter.setPen(colors.muted);
        painter.drawText(QRectF(left, 0, dimensions.width() - left - 10, controlHeight),
                         Qt::AlignCenter, controlStateLabel(consoleState));
    }

    bool resizable() const { return definition.resizable(); }

    void applyFileBinding(const QJsonObject &parameters)
    {
        const QString path = parameters.value(filePathParameter).toString();
        if (path != boundFile) {
            boundFile = path;
            image = {};
#ifdef Q_OS_WIN
            if (!path.isEmpty()) {
                if (!thumbnailWatcher) {
                    thumbnailWatcher = std::make_unique<QFutureWatcher<QImage>>();
                    QObject::connect(thumbnailWatcher.get(), &QFutureWatcher<QImage>::finished, thumbnailWatcher.get(), [this] {
                        if (thumbnailWatcher->future().resultCount() > 0) {
                            image = thumbnailWatcher->result();
                            update();
                        }
                    });
                }
                thumbnailWatcher->setFuture(QtConcurrent::run(shellThumbnail, path));
            } else if (thumbnailWatcher) {
                thumbnailWatcher->setFuture(QFuture<QImage>{});
            }
#endif
        }
        setToolTip(path.isEmpty() ? "拖入文件或双击选择" : QDir::toNativeSeparators(path));
    }

    void paintFile(QPainter &painter) const
    {
        const bool bound = !boundFile.isEmpty();
        const QRectF panel = card().adjusted(14, 76, -14, -12);
        painter.setBrush(colors.plot);
        painter.setPen(QPen(colors.border, 1, bound ? Qt::SolidLine : Qt::DashLine));
        painter.drawRoundedRect(panel, 6, 6);
        if (!bound) {
            paintWorkspaceIcon(painter, WorkspaceIcon::File, QRectF(panel.center() - QPointF(14, 14), QSizeF(28, 28)),
                               colors.disabled);
            return;
        }
        const QRectF preview(panel.left() + 7, panel.top() + 7, 52, 51);
        if (image.isNull()) {
            paintWorkspaceIcon(painter, WorkspaceIcon::File,
                               QRectF(preview.center() - QPointF(13, 13), QSizeF(26, 26)), colors.muted);
        } else {
            const QSizeF size = QSizeF(image.size()).scaled(preview.size(), Qt::KeepAspectRatio);
            painter.setRenderHint(QPainter::SmoothPixmapTransform);
            painter.drawImage(QRectF(preview.center() - QPointF(size.width() / 2, size.height() / 2), size), image);
        }

        const qreal left = preview.right() + 8;
        const qreal width = panel.right() - left - 8;
        QFont font = painter.font();
        font.setWeight(QFont::DemiBold);
        painter.setFont(font);
        painter.setPen(colors.text);
        painter.drawText(QRectF(left, panel.top(), width, panel.height()), Qt::AlignVCenter,
                         painter.fontMetrics().elidedText(fileDisplayName(boundFile), Qt::ElideMiddle, width));
    }

    void paintImage(QPainter &painter) const
    {
        const QRectF preview = card().adjusted(11, 11, -11, -11);
        if (image.isNull()) {
            paintPreviewStatus(painter, preview, WorkspaceIcon::Image);
            return;
        }
        const QSizeF size = QSizeF(image.size()).scaled(preview.size(), Qt::KeepAspectRatio);
        const QRectF target(preview.center() - QPointF(size.width() / 2, size.height() / 2), size);
        painter.save();
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(target, image);
        painter.restore();
    }

    void paintPreviewStatus(QPainter &painter, const QRectF &preview, WorkspaceIcon icon) const
    {
        if (shownStatus.isEmpty() || shownStatus == QStringLiteral("等待输入")) {
            const qreal size = icon == WorkspaceIcon::Image ? 36 : 22;
            painter.setBrush(Qt::NoBrush);
            paintWorkspaceIcon(painter, icon, QRectF(preview.center() - QPointF(size / 2, size / 2), QSizeF(size, size)),
                               colors.disabled);
            return;
        }
        painter.setPen(colors.muted);
        painter.drawText(preview, Qt::AlignCenter, painter.fontMetrics().elidedText(shownStatus, Qt::ElideRight, preview.width()));
    }

    QRectF textPreview() const { return card().adjusted(15, textPreviewPaddingY, -15, -textPreviewPaddingY); }
    qreal textScrollLimit() const { return std::max(0.0, displayContent.height() - textPreview().height()); }

    void paintPlainText(QPainter &painter) const
    {
        const QRectF preview = textPreview();
        if (shownText.isEmpty()) {
            paintPreviewStatus(painter, preview, WorkspaceIcon::Text);
            return;
        }
        painter.setPen(colors.text);
        painter.save();
        painter.setClipRect(preview);
        displayLayout.draw(&painter, preview.topLeft() - QPointF(0, textScroll), {}, preview);
        painter.restore();
        if (const qreal limit = textScrollLimit(); limit > 0) {
            const qreal extent = std::max(12.0, preview.height() * preview.height() / displayContent.height());
            const qreal top = preview.top() + (preview.height() - extent) * textScroll / limit;
            painter.setPen(Qt::NoPen);
            painter.setBrush(colors.border);
            painter.drawRoundedRect(QRectF(preview.right() + 5, top, 3, extent), 1.5, 1.5);
        }
    }

    qreal chartLeft() const
    {
        const auto *firstChannel = port(false, "ch1");
        return inputPorts.isEmpty() ? 13 : firstChannel && firstChannel->label != "CH1" ? 78 : 47;
    }

    bool hasChannelOutputs() const
    {
        return recording && !outputPorts.isEmpty() && outputPorts.last().type == DataType::WaveformChannel;
    }

    QRectF recordingChart() const
    {
        return card().adjusted(chartLeft(), recording ? recorderChartTop : chartTop, hasChannelOutputs() ? -49 : -13, -18);
    }

    int recordingChannels() const { return std::max(configuredChannels, recording->channelCount()); }
    int recordingLanes() const { return recordingLayout == WaveformLayout::Separate ? recordingChannels() : 1; }

    WaveformView recordingGestureLimits() const
    {
        WaveformView limits = recordingLimits;
        limits.time.high = std::max(recording->latestTime(), recordingView.time.high);
        return limits;
    }

    bool finishRecordingMove(const WaveformView &previous)
    {
        if (recordingView == previous)
            return false;
        invalidateRecordingFrame();
        update();
        return true;
    }

    void refreshRecordingBounds()
    {
        const WaveformView next = recording->bounds();
        if (followLatest) {
            const double right = std::max(liveTimeSpan, recording->latestTime());
            const double left = std::min(right - liveTimeSpan, std::nextafter(right, 0.0));
            recordingView.time = {left, right};
        }
        auto &value = recordingView.value;
        if (value == recordingLimits.value || value.span() >= next.value.span()) {
            value = next.value;
        } else if (value.low < next.value.low || value.high > next.value.high) {
            const double span = value.span();
            value.low = std::clamp(value.low, next.value.low, std::max(next.value.low, next.value.high - span));
            value.high = std::min(next.value.high, value.low + span);
        }
        recordingLimits = next;
    }

    void invalidateRecordingFrame()
    {
        refreshRecordingBounds();
        recordingFrame.reset();
    }

    void layoutDisplayText()
    {
        QString text = shownText;
        text.replace("\r\n", "\n");
        text.replace('\r', '\n');
        text.replace('\n', QChar::LineSeparator);
        if (definition.displaysPlainText && text.endsWith(QChar::LineSeparator))
            text += QChar(0x200B);
        displayLayout.setText(text);
        qreal width = 0;
        qreal height = 0;
        const qreal lineWidth = definition.displaysPlainText ? std::max(1.0, textPreview().width()) : maxTextWidth;
        const qreal lineGap = definition.displaysPlainText ? 2 : 0;
        displayLayout.beginLayout();
        for (QTextLine line = displayLayout.createLine(); line.isValid(); line = displayLayout.createLine()) {
            line.setLineWidth(lineWidth);
            line.setPosition(QPointF(0, height));
            width = std::max(width, line.naturalTextWidth());
            height += line.height() + lineGap;
        }
        displayLayout.endLayout();
        displayContent = {std::ceil(width), std::max(std::ceil(height), QFontMetricsF(displayLayout.font()).height())};
        if (definition.displaysPlainText) {
            if (!textSizePinned) {
                const qreal height = std::clamp(displayContent.height() + 2 * textPreviewPaddingY,
                                                Graph::minTextPreviewHeight, textPreviewMaxHeight);
                setCardSize({dimensions.width(), height});
            }
            textScroll = std::min(textScroll, textScrollLimit());
        }
    }

    void fitDisplayText()
    {
        const qreal contentHeight = displayContent.height() + 2 * textPaddingY;
        const qsizetype portCount = std::max(inputPorts.size(), outputPorts.size());
        const qreal portHeight = portCount == 0 ? 0 : textPortTop + portSpacing * (portCount - 1) + textPaddingY;
        const qreal width = displayContent.width() + 2 * textPaddingX + (outputPorts.isEmpty() ? 0 : textOutputGutter);
        setCardSize({width, std::max(contentHeight, portHeight)});
    }

    void paintPlot(QPainter &painter) const
    {
        const QRectF plot(chartLeft(), chartTop, dimensions.width() - chartLeft() - 13, dimensions.height() - chartTop - scopeFooter);
        const QRectF area = plot.adjusted(4, 4, -4, -4);
        painter.setPen(Qt::NoPen);
        painter.setBrush(colors.plot);
        painter.drawRoundedRect(plot, 6, 6);
        painter.setPen(QPen(colors.border, 0.8));
        for (int division = 0; division <= 10; ++division) {
            const qreal x = area.left() + area.width() * division / 10;
            painter.drawLine(QPointF(x, area.top()), QPointF(x, area.bottom()));
        }
        for (int division = 0; division <= 8; ++division) {
            const qreal y = area.top() + area.height() * division / 8;
            painter.drawLine(QPointF(area.left(), y), QPointF(area.right(), y));
        }
        if (shownScope.samples == 0) {
            painter.setPen(colors.muted);
            painter.drawText(plot, Qt::AlignCenter, shownScope.status);
        }

        const double span = shownScope.upper - shownScope.lower;
        painter.save();
        painter.setClipRect(area);
        painter.setBrush(Qt::NoBrush);
        if (shownScope.triggerPosition) {
            painter.setPen(QPen(waveformChannelColor(shownScope.triggerChannel, colors), 0.8, Qt::DashLine));
            const qreal x = area.left() + area.width() * *shownScope.triggerPosition;
            painter.drawLine(QPointF(x, area.top()), QPointF(x, area.bottom()));
            const qreal y = area.bottom() - area.height() * ((shownScope.triggerLevel - shownScope.lower) / span);
            if (y > area.top() && y < area.bottom())
                painter.drawLine(QPointF(area.left(), y), QPointF(area.right(), y));
        }
        for (qsizetype channel = 0; channel < shownScope.traces.size(); ++channel) {
            QPainterPath trace;
            const auto &points = shownScope.traces[channel];
            if (points.isEmpty())
                continue;
            trace.reserve(points.size());
            const auto position = [&](const QPointF &point) {
                const double value = std::clamp((point.y() - shownScope.lower) / span, -64.0, 65.0);
                return QPointF(area.left() + area.width() * point.x(), area.bottom() - area.height() * value);
            };
            trace.moveTo(position(points.first()));
            for (qsizetype i = 1; i < points.size(); ++i)
                trace.lineTo(position(points.at(i)));
            painter.setPen(QPen(waveformChannelColor(channel, colors), 1.45));
            strokeCanvasCurve(painter, trace, painter.pen());
            painter.drawEllipse(trace.currentPosition(), 1.5, 1.5);
        }
        painter.restore();

        const qreal legendWidth = std::min<qreal>(40, plot.width() / std::max<qsizetype>(1, shownScope.traces.size()));
        for (qsizetype channel = 0; channel < shownScope.traces.size(); ++channel) {
            const qreal x = plot.left() + channel * legendWidth;
            painter.setPen(waveformChannelColor(channel, colors));
            painter.drawText(QRectF(x, plot.bottom() + 6, legendWidth, 16), Qt::AlignLeft | Qt::AlignVCenter,
                             QString("CH%1").arg(channel + 1));
        }
        painter.setPen(colors.muted);
        QString summary = QString("%1 ms/格   ·   %2 单位/格")
            .arg(QString::number(shownScope.millisecondsPerDivision, 'g', 4), QString::number(span / 8, 'g', 4));
        if (paused || shownScope.samples > 0)
            summary += "   ·   " + (paused ? QString("已暂停") : shownScope.status);
        painter.drawText(QRectF(plot.left(), plot.bottom() + 25, plot.width(), 17), Qt::AlignLeft | Qt::AlignVCenter,
                         painter.fontMetrics().elidedText(summary, Qt::ElideRight, plot.width()));
    }

    const ThemeColors &colors;
    QList<PortDefinition> inputPorts;
    QList<PortDefinition> outputPorts;
    ControlState consoleState = ControlState::Stopped;
    bool consoleHasPause = false;
    std::optional<ControlAction> hoveredControl;
    std::optional<ControlAction> pressedControl;
    std::optional<ControlAction> keyboardControl;
    std::optional<ColorPickerState> picker;
    QSizeF dimensions;
    mutable QPainterPath hitShape;
#ifdef FANTASYHOST_OPENGL
    std::optional<QPixmapCache::Key> frameKey;
    qreal cachedScale = 0;
    bool cachedSelected = false;
    bool cachedFailed = false;
#endif
    std::unique_ptr<ScopeCapture> capture;
    std::unique_ptr<WaveformRecording> recording;
    WaveformView recordingView;
    WaveformView recordingLimits;
    bool followLatest = true;
    double liveTimeSpan = initialRecordingSpan;
    std::optional<WaveformFrame> recordingFrame;
    WaveformLayout recordingLayout = WaveformLayout::Overlay;
    WaveformHover recordingHover;
    SpectrumFrame spectrum;
    QImage image;
    QString boundFile;
#ifdef Q_OS_WIN
    std::unique_ptr<QFutureWatcher<QImage>> thumbnailWatcher;
#endif
    int recordingRate = 1000;
    int configuredChannels = 1;
    QString shownStatus;
    QString pendingText;
    QString shownText;
    QTextLayout displayLayout;
    QSizeF displayContent;
    qreal textScroll = 0;
    bool textSizePinned = false;
    ScopeFrame shownScope;
    bool paused = false;
};

class DraftWireItem final : public QGraphicsPathItem {
public:
    void paint(QPainter *painter, const QStyleOptionGraphicsItem *, QWidget *) override
    {
        strokeCanvasCurve(*painter, path(), pen());
    }
};

class EdgeItem final : public QGraphicsPathItem {
public:
    static constexpr int Type = UserType + 2;

    EdgeItem(const Connection &edge, NodeItem &source, NodeItem &target, const ThemeColors &colors)
        : id(edge.id), link(edge), from(source), to(target), colors(colors)
    {
        setFlag(ItemIsSelectable);
        setZValue(-1);
        setPen(QPen(Qt::transparent, 12));
        updatePath();
    }

    int type() const override { return Type; }

    QPainterPath shape() const override
    {
        // QGraphicsPathItem also tests the fill between an open curve and its chord.
        if (stroke.isEmpty())
            stroke = QPainterPathStroker(pen()).createStroke(path());
        return stroke;
    }

    void updatePath()
    {
        const auto previous = dataType;
        setPath(wirePath(from.mapToScene(from.portPosition(true, link.from.port, &dataType)),
                         to.mapToScene(to.portPosition(false, link.to.port))));
        stroke.clear();
        // A dynamic output may change color without moving or losing the connection.
        if (previous != dataType)
            update();
    }

    void paint(QPainter *painter, const QStyleOptionGraphicsItem *, QWidget *) override
    {
        painter->setRenderHint(QPainter::Antialiasing);
        const QColor color = isSelected() ? colors.accent : portColor(dataType, colors, link.from.port);
        strokeCanvasCurve(*painter, path(), QPen(color, isSelected() ? 3.5 : 2.1, Qt::SolidLine, Qt::RoundCap));
    }

    QUuid id;
    Connection link;
    NodeItem &from;
    NodeItem &to;
    DataType dataType = DataType::Bytes;
    const ThemeColors &colors;
    mutable QPainterPath stroke;
};

Canvas::Canvas(Graph &graph, QWidget *parent)
    : QGraphicsView(parent), graph(graph), workspace(new QGraphicsScene(this))
{
    setObjectName("canvas");
    setAccessibleName("数据流画布");
    // Use the same unhinted metrics for cached text and labels at fractional zoom.
    QFont canvasFont = font();
    canvasFont.setHintingPreference(QFont::PreferNoHinting);
    setFont(canvasFont);
    workspace->setFont(canvasFont);
    setRenderHint(QPainter::TextAntialiasing);
    constexpr qreal limit = Graph::canvasLimit;
    workspace->setSceneRect(-limit, -limit, limit * 2, limit * 2);
    workspace->setItemIndexMethod(QGraphicsScene::NoIndex);
    setScene(workspace);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setTransformationAnchor(NoAnchor);
    setResizeAnchor(AnchorViewCenter);
    setDragMode(RubberBandDrag);
    setViewportUpdateMode(BoundingRectViewportUpdate);
    setMouseTracking(true);
    setAcceptDrops(true);
    viewport()->setAcceptDrops(true);
    setFocusPolicy(Qt::StrongFocus);
    setRenderHint(QPainter::Antialiasing);
    repaintTimer.setInterval(32);
    repaintTimer.setSingleShot(true);
    QObject::connect(&repaintTimer, &QTimer::timeout, this, &Canvas::flushSamples);
    waveformPublishTimer.setInterval(100);
    waveformPublishTimer.setSingleShot(true);
    QObject::connect(&waveformPublishTimer, &QTimer::timeout, this, [this] {
        const auto pending = std::exchange(changedViewports, {});
        for (const QUuid &id : pending)
            Q_EMIT recordingViewportChanged(id);
    });
    QObject::connect(workspace, &QGraphicsScene::selectionChanged, this, &Canvas::selectionChanged);
}

Canvas::~Canvas()
{
    for (QThread *thread : std::as_const(csvLoadThreads)) {
        thread->requestInterruption();
        if (!thread->wait(5000))
            QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    }
}

void Canvas::rebuild()
{
    pendingEdit = false;
    resetGestures();
    clearFileDrop();
    repaintTimer.stop();
    changedViewports.clear();
    for (QThread *thread : std::as_const(csvLoadThreads))
        thread->requestInterruption();
    csvLoadSessions.clear();
    waveformPublishTimer.stop();
    nodes.clear();
    edges.clear();
    incidentEdges.clear();
    dirtyNodes.clear();
    workspace->clear();
    for (const Node &node : graph.nodes())
        addNodeItem(node);
    for (const Connection &edge : graph.connections())
        addEdgeItem(edge);
    viewport()->update();
}

void Canvas::restoreGraph(const Graph &previous)
{
    resetGestures();
    clearFileDrop();
    if (auto *grabber = workspace->mouseGrabberItem())
        grabber->ungrabMouse();

    // Keep live previews, recording buffers and viewport state on surviving cards.
    const QSignalBlocker selection(workspace);
    for (const Connection &edge : previous.connections()) {
        if (!graph.connections().contains(edge.id))
            removeEdgeItem(edge.id);
    }
    for (const Node &node : previous.nodes()) {
        if (!graph.node(node.id))
            removeNodeItem(node.id);
    }
    bool inserted = false;
    for (const Node &node : graph.nodes()) {
        const Node *old = previous.node(node.id);
        if (!old) {
            if (!inserted)
                workspace->clearSelection();
            inserted = true;
            addNodeItem(node);
            nodes.value(node.id)->setSelected(true);
            continue;
        }
        NodeItem *item = nodes.value(node.id);
        if (node.position != old->position || node.positionLocked != old->positionLocked)
            item->applyPlacement(node);
        if (node.parameters != old->parameters || node.customSize != old->customSize) {
            if (item->applySettings(node))
                updateEdges(node.id);
            scheduleRecordingViewport(node.id);
        }
    }
    for (const Connection &edge : graph.connections()) {
        if (!previous.connections().contains(edge.id))
            addEdgeItem(edge);
    }
    viewport()->update();
}

void Canvas::setTheme(const ThemeColors &theme)
{
    colors = theme;
    for (auto *node : std::as_const(nodes))
        node->invalidateFrame();
    if (wireStart)
        updateWire(viewport()->mapFromGlobal(QCursor::pos()));
    workspace->invalidate();
    viewport()->update();
}

#ifdef FANTASYHOST_OPENGL
void Canvas::setOpenGLViewport(bool enabled, bool announceRenderer)
{
    if (enabled == (qobject_cast<QOpenGLWidget *>(viewport()) != nullptr))
        return;
    if (enabled) {
        QOpenGLContext probe;
        if (!probe.create()) {
            Q_EMIT openGLViewportChanged(false);
            Q_EMIT message("当前环境无法创建 OpenGL 上下文，画布继续使用软件绘制。");
            return;
        }
    }
    const QPointF center = mapToScene(viewport()->rect().center());
    resetGestures();
    clearFileDrop();
    setViewportUpdateMode(enabled ? FullViewportUpdate : BoundingRectViewportUpdate);
    if (enabled) {
        auto *gl = new QOpenGLWidget;
        QSurfaceFormat format = gl->format();
        format.setSamples(4);
        gl->setFormat(format);
        pendingOpenGLValidation = announceRenderer;
        setViewport(gl);
    } else {
        pendingOpenGLValidation.reset();
        for (auto *node : std::as_const(nodes))
            node->invalidateFrame();
        setViewport(new QWidget);
    }
    viewport()->setMouseTracking(true);
    viewport()->setAcceptDrops(true);
    centerOn(center);
    Q_EMIT openGLViewportChanged(enabled);
}
#endif

void Canvas::addModule(const QString &type)
{
    const auto *definition = moduleDefinition(type);
    if (!definition)
        return;
    const QSizeF size = cardSize(*definition, moduleDefaultParameters(*definition));
    const QRectF visible = mapToScene(viewport()->rect()).boundingRect();
    QPointF position = visible.center() - QPointF(size.width() / 2, size.height() / 2);
    const auto collision = [this, size](QPointF point) -> NodeItem * {
        const QRectF area = QRectF(point, size).adjusted(-20, -20, 20, 20);
        for (auto *item : workspace->items(area, Qt::IntersectsItemBoundingRect)) {
            if (auto *node = qgraphicsitem_cast<NodeItem *>(item))
                return node;
        }
        return nullptr;
    };
    if (NodeItem *center = collision(position)) {
        // Prefer open space around the last card before scrolling the workspace.
        NodeItem *anchor = nodes.value(selectedNode());
        if (!anchor || !visible.intersects(anchor->sceneBoundingRect()))
            anchor = center;
        const QRectF card = anchor->mapRectToScene(anchor->card());
        const qreal left = card.left() - size.width() - 44;
        const qreal right = card.right() + 44;
        const qreal top = card.top() - size.height() - 32;
        const qreal bottom = card.bottom() + 32;
        const qreal margin = 28 / transform().m11();
        const QRectF room = visible.adjusted(12 + margin, 5 + margin, -12 - margin, -7 - margin);
        std::optional<QPointF> nearest;
        qreal leastScroll = 0;
        for (QPointF next : {QPointF(right, card.top()), QPointF(left, card.top()),
                            QPointF(card.left(), bottom), QPointF(card.left(), top),
                            QPointF(right, bottom), QPointF(left, bottom), QPointF(right, top), QPointF(left, top),
                            room.topLeft(), room.topRight() - QPointF(size.width(), 0),
                            room.bottomLeft() - QPointF(0, size.height()), room.bottomRight() - QPointF(size.width(), size.height())}) {
            const auto extent = room.united(QRectF(next, size));
            const qreal scroll = extent.width() - room.width() + extent.height() - room.height();
            if ((!nearest || scroll < leastScroll) && !collision(next)) {
                nearest = next;
                leastScroll = scroll;
                if (scroll == 0)
                    break;
            }
        }
        if (nearest) {
            addModuleAt(type, *nearest);
            return;
        }
        const bool upwards = position.y() > 0;
        while (NodeItem *node = collision(position)) {
            const QRectF blocker = node->sceneBoundingRect();
            position.setY(upwards ? blocker.top() - size.height() - 25 : blocker.bottom() + 25);
        }
    }
    addModuleAt(type, position);
}

void Canvas::addModuleAt(const QString &type, QPointF position, const QString &filePath)
{
    if (type == webApiType && graph.hasWebApi()) {
        Q_EMIT message("当前工程已有 Web API 模块。");
        return;
    }
    const QUuid id = graph.addNode(type, boundedNodePosition(position));
    if (id.isNull())
        return;
    if (!filePath.isEmpty())
        graph.setParameter(id, filePathParameter, filePath);
    addNodeItem(*graph.node(id));
    Q_EMIT topologyChanged();
    selectNode(id);
    if (filePath.isEmpty())
        ensureVisible(nodes.value(id), 28, 28);
    setFocus();
    Q_EMIT graphChanged();
    viewport()->update();
}

void Canvas::addInsertedNodes(const QList<QUuid> &nodeIds)
{
    if (nodeIds.isEmpty())
        return;
    const QSet<QUuid> added(nodeIds.cbegin(), nodeIds.cend());
    for (const QUuid &id : nodeIds) {
        if (!nodes.contains(id)) {
            if (const Node *node = graph.node(id))
                addNodeItem(*node);
        }
    }
    for (const Connection &edge : graph.connections()) {
        if (added.contains(edge.from.node) && added.contains(edge.to.node) && !edges.contains(edge.id))
            addEdgeItem(edge);
    }
    Q_EMIT topologyChanged();
    QSignalBlocker selection(workspace);
    workspace->clearSelection();
    for (const QUuid &id : nodeIds) {
        if (NodeItem *item = nodes.value(id))
            item->setSelected(true);
    }
    selection.unblock();
    Q_EMIT selectionChanged();
    if (NodeItem *first = nodes.value(nodeIds.first()))
        ensureVisible(first, 32, 32);
    Q_EMIT graphChanged();
    viewport()->update();
}

void Canvas::copySelection()
{
    QList<QUuid> ids;
    for (QGraphicsItem *item : workspace->selectedItems()) {
        if (auto *node = qgraphicsitem_cast<NodeItem *>(item))
            ids.append(node->id);
    }
    if (ids.isEmpty()) {
        Q_EMIT message("请先选择要复制的模块。");
        return;
    }
    const QByteArray data = graph.selectionJson(ids);
    auto *mime = new QMimeData;
    mime->setData("application/x-fantasyhost-nodes", data);
    mime->setText(QString::fromUtf8(data));
    QGuiApplication::clipboard()->setMimeData(mime);
    Q_EMIT message(QString("已复制 %1 个模块").arg(ids.size()));
}

void Canvas::pasteClipboard(QPointF position)
{
    const QMimeData *mime = QGuiApplication::clipboard()->mimeData();
    QByteArray data = mime ? mime->data("application/x-fantasyhost-nodes") : QByteArray();
    if (data.isEmpty() && mime) {
        const QByteArray text = mime->text().toUtf8();
        if (text.startsWith('{'))
            data = text;
    }
    if (data.isEmpty()) {
        Q_EMIT message("剪贴板中没有可粘贴的模块。");
        return;
    }
    QList<QUuid> added;
    QString error;
    if (!graph.paste(data, position, &added, error)) {
        Q_EMIT message(error);
        return;
    }
    addInsertedNodes(added);
    Q_EMIT message(QString("已粘贴 %1 个模块").arg(added.size()));
}

QRectF Canvas::contentBounds() const
{
    return workspace->itemsBoundingRect();
}

void Canvas::addNodeItem(const Node &node)
{
    auto *item = new NodeItem(node, colors, workspace->font());
    if (item->definition.recordsWaveform)
        item->recordingFollowChanged = [this, id = node.id](bool following) { Q_EMIT recordingFollowChanged(id, following); };
    if (item->definition.id == "control")
        item->controlActivated = [this, id = node.id](ControlAction action) { Q_EMIT controlActivated(id, action); };
    if (item->definition.id == colorPickerType) {
        item->colorPicked = [this, id = node.id](const QColor &color) { Q_EMIT colorPicked(id, color); };
        item->colorFormatPicked = [this, id = node.id](const QString &format) { Q_EMIT colorFormatPicked(id, format); };
        item->screenColorRequested = [this, id = node.id] { Q_EMIT screenColorRequested(id); };
    }
    item->moved = [this, id = node.id](QPointF position) {
        updateEdges(id);
        if (const Node *node = graph.node(id); node && node->position != position) {
            graph.moveNode(id, position);
            notifyEdit();
        }
    };
    nodes.insert(node.id, item);
    workspace->addItem(item);
    if (item->definition.recordsWaveform) {
        const QString csvPath = node.parameters.value("csvPath").toString();
        if (!csvPath.isEmpty() && QFileInfo(csvPath).isFile()) {
            QTimer::singleShot(0, this, [this, id = node.id, csvPath] {
                const Node *current = graph.node(id);
                if (!current || current->parameters.value("csvPath") != csvPath)
                    return;
                const auto &edges = graph.connections();
                if (std::none_of(edges.cbegin(), edges.cend(), [&](const Connection &edge) {
                        return edge.to.node == id && graph.usesFileSource(edge.from); }))
                    loadRecordingCsv(id, csvPath);
            });
        }
    }
}

void Canvas::removeNodeItem(const QUuid &id)
{
    dirtyNodes.remove(id);
    changedViewports.remove(id);
    cancelRecordingCsv(id);
    delete nodes.take(id);
}

void Canvas::addEdgeItem(const Connection &edge)
{
    auto *item = new EdgeItem(edge, *nodes.value(edge.from.node), *nodes.value(edge.to.node), colors);
    edges.insert(edge.id, item);
    incidentEdges.insert(edge.from.node, edge.id);
    incidentEdges.insert(edge.to.node, edge.id);
    workspace->addItem(item);
}

void Canvas::removeEdgeItem(const QUuid &id)
{
    if (EdgeItem *edge = edges.take(id)) {
        incidentEdges.remove(edge->link.from.node, id);
        incidentEdges.remove(edge->link.to.node, id);
        delete edge;
    }
}

void Canvas::updateEdges(const QUuid &node)
{
    const auto range = incidentEdges.equal_range(node);
    for (auto edge = range.first; edge != range.second; ++edge)
        edges.value(edge.value())->updatePath();
}

void Canvas::setSelectionPositionLocked(bool locked)
{
    bool changed = false;
    for (QGraphicsItem *item : workspace->selectedItems()) {
        auto *node = qgraphicsitem_cast<NodeItem *>(item);
        if (node && graph.setPositionLocked(node->id, locked)) {
            node->applyPlacement(*graph.node(node->id));
            changed = true;
        }
    }
    if (changed)
        Q_EMIT graphChanged();
}

void Canvas::removeSelection()
{
    QSet<QUuid> selectedNodes;
    QSet<QUuid> selectedEdges;
    for (QGraphicsItem *item : workspace->selectedItems()) {
        if (auto *node = qgraphicsitem_cast<NodeItem *>(item)) {
            selectedNodes.insert(node->id);
            const auto linked = incidentEdges.equal_range(node->id);
            for (auto edge = linked.first; edge != linked.second; ++edge)
                selectedEdges.insert(edge.value());
        } else if (auto *edge = qgraphicsitem_cast<EdgeItem *>(item)) {
            selectedEdges.insert(edge->id);
        }
    }
    if (selectedNodes.isEmpty() && selectedEdges.isEmpty())
        return;
    resetGestures();
    QSignalBlocker selection(workspace);
    for (const QUuid &id : selectedEdges) {
        graph.removeConnection(id);
        removeEdgeItem(id);
    }
    for (const QUuid &id : selectedNodes) {
        graph.removeNode(id);
        removeNodeItem(id);
    }
    selection.unblock();
    Q_EMIT topologyChanged();
    Q_EMIT selectionChanged();
    Q_EMIT graphChanged();
    viewport()->update();
}

QUuid Canvas::selectedNode() const
{
    const auto selected = workspace->selectedItems();
    if (selected.size() == 1) {
        if (auto *node = qgraphicsitem_cast<NodeItem *>(selected.first()))
            return node->id;
    }
    return {};
}

int Canvas::selectedConnectionCount() const
{
    const auto selected = workspace->selectedItems();
    return std::count_if(selected.cbegin(), selected.cend(), [](QGraphicsItem *item) { return item->type() == EdgeItem::Type; });
}

void Canvas::selectNode(const QUuid &id)
{
    if (!id.isNull() && selectedNode() == id)
        return;
    QSignalBlocker selection(workspace);
    workspace->clearSelection();
    if (NodeItem *item = nodes.value(id))
        item->setSelected(true);
    selection.unblock();
    Q_EMIT selectionChanged();
}

void Canvas::fitGraph()
{
    resetGestures();
    resetTransform();
    if (nodes.isEmpty()) {
        centerOn(0, 0);
    } else if (viewport()->width() > 80 && viewport()->height() > 80) {
        const QRectF bounds = workspace->itemsBoundingRect();
        const qreal factor = std::clamp(std::min((viewport()->width() - 64) / bounds.width(),
                                                (viewport()->height() - 64) / bounds.height()), minimumZoom, 1.25);
        scale(factor, factor);
        centerOn(bounds.center());
    }
    Q_EMIT zoomChanged(transform().m11() * 100);
}

void Canvas::setFailedNode(const QUuid &id, bool failed)
{
    if (NodeItem *item = nodes.value(id); item && item->failed != failed) {
        item->failed = failed;
        item->update();
    }
}

void Canvas::setNodeStatus(const QUuid &id, const QString &status)
{
    if (NodeItem *item = nodes.value(id); item && item->setStatus(status))
        scheduleRepaint(id);
}

void Canvas::setNodeDisplayText(const QUuid &id, const QString &text)
{
    if (NodeItem *item = nodes.value(id); item && item->displayText() != text) {
        item->setDisplayText(text);
        scheduleRepaint(id);
    }
}

void Canvas::setNodeSpectrum(const QUuid &id, const SpectrumFrame &frame)
{
    if (NodeItem *item = nodes.value(id); item && item->definition.displaysSpectrum)
        item->setSpectrum(frame);
}

void Canvas::setNodeImage(const QUuid &id, const QImage &image)
{
    if (NodeItem *item = nodes.value(id); item && item->definition.displaysImage)
        item->setImage(image);
}

void Canvas::setControlState(const QUuid &id, ControlState state)
{
    if (NodeItem *item = nodes.value(id); item && item->definition.id == "control")
        item->setControlState(state);
}

QString Canvas::colorPickerText(const QUuid &id, const QString &format) const
{
    const NodeItem *item = nodes.value(id);
    return item ? item->pickerText(format) : QString();
}

void Canvas::setColorPickerColor(const QUuid &id, const QColor &color)
{
    if (NodeItem *item = nodes.value(id))
        item->setPickerColor(color);
}

QString Canvas::nodeDisplayText(const QUuid &id) const
{
    const NodeItem *item = nodes.value(id);
    return item ? item->displayText() : QString();
}

void Canvas::sample(const QUuid &id, int channel, const QList<double> &values)
{
    if (NodeItem *item = nodes.value(id); item && !item->isPaused() && !values.isEmpty()) {
        QString error;
        item->push(channel, values, error);
        scheduleRepaint(id);
        scheduleRecordingViewport(id);
        if (!error.isEmpty())
            Q_EMIT message(QString("波形暂存失败：%1").arg(error));
    }
}

void Canvas::updateNodeSettings(const Node &node, const QList<QUuid> &removedEdges)
{
    for (const QUuid &edge : removedEdges)
        removeEdgeItem(edge);
    if (NodeItem *item = nodes.value(node.id); item && item->applySettings(node)) {
        cancelWire();
        updateEdges(node.id);
    }
    scheduleRecordingViewport(node.id);
    notifyEdit();
}

bool Canvas::scopePaused(const QUuid &id) const
{
    const NodeItem *item = nodes.value(id);
    return item && item->isPaused();
}

void Canvas::setScopePaused(const QUuid &id, bool paused)
{
    if (NodeItem *item = nodes.value(id))
        item->setPaused(paused);
}

void Canvas::rearmScope(const QUuid &id)
{
    if (NodeItem *item = nodes.value(id))
        item->rearm();
}

qint64 Canvas::recordingSampleCount(const QUuid &id) const
{
    const NodeItem *item = nodes.value(id);
    return item ? item->recordingSamples() : 0;
}

bool Canvas::recordingFollowing(const QUuid &id) const
{
    const NodeItem *item = nodes.value(id);
    return item && item->recordingFollowing();
}

void Canvas::setRecordingFollowing(const QUuid &id, bool following)
{
    if (NodeItem *item = nodes.value(id); item && item->setRecordingFollowing(following)) {
        item->presentValues();
        scheduleRecordingViewport(id);
    }
}

void Canvas::fitRecording(const QUuid &id)
{
    if (NodeItem *item = nodes.value(id)) {
        item->fitRecording();
        scheduleRecordingViewport(id);
    }
}

void Canvas::clearRecording(const QUuid &id)
{
    if (NodeItem *item = nodes.value(id); item && item->definition.recordsWaveform) {
        cancelRecordingCsv(id);
        item->clearRecording(*graph.node(id));
        Q_EMIT recordingUpdated(id, 0);
        changedViewports.remove(id);
        Q_EMIT recordingViewportChanged(id);
    }
}

void Canvas::setRecordingFileSource(const QUuid &id, const QString &path)
{
    if (!path.isEmpty())
        loadRecordingCsv(id, path, true);
    else if (csvLoadSessions.value(id).fromFilePort)
        cancelRecordingCsv(id);
}

void Canvas::cancelRecordingCsv(const QUuid &id)
{
    if (QThread *thread = csvLoadSessions.take(id).thread)
        thread->requestInterruption();
}

void Canvas::loadRecordingCsv(const QUuid &id, const QString &path, bool fromFilePort)
{
    const Node *node = graph.node(id);
    if (!node || !moduleDefinition(node->type)->recordsWaveform)
        return;
    const int rate = node->parameters.value("sampleRate").toInt(1000);
    cancelRecordingCsv(id);
    const quint64 session = ++nextCsvLoadSession;
    struct Result {
        std::shared_ptr<WaveformCsvImport> import;
        QString error;
    };
    auto result = std::make_shared<Result>();
    auto *thread = QThread::create([result, path, rate] {
        auto import = std::make_shared<WaveformCsvImport>();
        QString error;
        if (import->load(path, rate, error))
            result->import = std::move(import);
        else
            result->error = error;
    });
    csvLoadSessions.insert(id, {session, thread, fromFilePort});
    csvLoadThreads.append(thread);
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    QObject::connect(thread, &QThread::finished, this, [this, thread, result, id, path, session, fromFilePort] {
        csvLoadThreads.removeOne(thread);
        if (csvLoadSessions.value(id).number != session)
            return;
        csvLoadSessions.remove(id);
        if (!result->import) {
            Q_EMIT recordingCsvLoaded(id, path, false, result->error, fromFilePort);
            return;
        }
        auto loaded = WaveformRecording::fromCsv(result->import);
        if (!loaded) {
            Q_EMIT recordingCsvLoaded(id, path, false, QString("CSV 中没有可用的波形样本。"), fromFilePort);
            return;
        }
        NodeItem *item = nodes.value(id);
        if (!item) {
            Q_EMIT recordingCsvLoaded(id, path, false, QString("模块已不存在。"), fromFilePort);
            return;
        }
        item->replaceRecording(std::move(loaded));
        Q_EMIT recordingUpdated(id, item->recordingSamples());
        Q_EMIT recordingFollowChanged(id, item->recordingFollowing());
        scheduleRecordingViewport(id);
        Q_EMIT recordingCsvLoaded(id, path, true, QString(), fromFilePort);
    });
    thread->start();
}

WaveformCsvSnapshot Canvas::recordingCsv(const QUuid &id) const
{
    const NodeItem *item = nodes.value(id);
    return item ? item->recordingCsv() : WaveformCsvSnapshot();
}

WaveformPacket Canvas::recordingViewport(const QUuid &id) const
{
    const NodeItem *item = nodes.value(id);
    return item ? item->recordingViewport() : WaveformPacket{};
}

bool Canvas::exportRecordingImage(const QUuid &id, const QString &path, QString &error) const
{
    if (const NodeItem *item = nodes.value(id))
        return item->exportRecordingImage(path, error);
    error = "未找到波形记录器。";
    return false;
}

void Canvas::scheduleRepaint(const QUuid &id)
{
    dirtyNodes.insert(id);
    if (!repaintTimer.isActive())
        repaintTimer.start();
}

void Canvas::scheduleRecordingViewport(const QUuid &id)
{
    if (NodeItem *item = nodes.value(id); item && item->hasRecordingViewport()) {
        changedViewports.insert(id);
        if (!waveformPublishTimer.isActive())
            waveformPublishTimer.start();
    }
}

void Canvas::flushSamples()
{
    const auto pending = std::exchange(dirtyNodes, {});
    for (const QUuid &id : pending) {
        if (NodeItem *item = nodes.value(id)) {
            const QSizeF size = item->card().size();
            if (item->presentValues()) {
                if (size != item->card().size())
                    updateEdges(id);
                Q_EMIT displayTextPresented(id, item->displayText());
            } else if (item->definition.recordsWaveform) {
                Q_EMIT recordingUpdated(id, item->recordingSamples());
            }
        }
    }
}

void Canvas::drawBackground(QPainter *painter, const QRectF &bounds)
{
    const qreal margin = 2 / transform().m11();
    const QRectF exposed = bounds.adjusted(-margin, -margin, margin, margin);
    painter->fillRect(exposed, colors.canvas);
    qreal spacing = 24;
    while (spacing * transform().m11() < 9.6)
        spacing *= 5;
    const qreal xFirst = std::floor(exposed.left() / spacing) * spacing;
    const qreal yFirst = std::floor(exposed.top() / spacing) * spacing;
    QVarLengthArray<QPointF, 1024> points;
    for (qreal x = xFirst; x <= exposed.right(); x += spacing) {
        for (qreal y = yFirst; y <= exposed.bottom(); y += spacing)
            points.append({x, y});
    }
    QPen pen(colors.grid);
    pen.setCosmetic(true);
    pen.setWidthF(1.5);
    pen.setCapStyle(Qt::RoundCap);
    painter->setPen(pen);
    if (!points.isEmpty())
        painter->drawPoints(points.constData(), points.size());
}

void Canvas::drawForeground(QPainter *painter, const QRectF &)
{
    if (!fileDrop && !nodes.isEmpty())
        return;
    painter->save();
    QRect targetArea;
    if (fileDrop && !fileDrop->blocked) {
        const NodeItem *target = nodes.value(fileDrop->target);
        const QRectF outlined = target ? target->mapRectToScene(target->card())
            : QRectF(boundedNodePosition(mapToScene(fileDrop->cursor)), fileCardSize);
        if (target)
            targetArea = mapFromScene(outlined).boundingRect();
        QPen outline(colors.accent, 2, target ? Qt::SolidLine : Qt::DashLine);
        outline.setCosmetic(true);
        QColor fill = colors.accent;
        fill.setAlpha(36);
        painter->setPen(outline);
        painter->setBrush(fill);
        painter->drawRoundedRect(outlined, cardRadius, cardRadius);
    }
    painter->resetTransform();
    if (!fileDrop) {
        painter->translate(viewport()->rect().center());
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(QPen(colors.grid, 2.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter->setBrush(Qt::NoBrush);
        const QPointF signal[] = {{-44, 0}, {-19, 0}, {-10, -14}, {1, 18}, {10, -6}, {16, 0}, {44, 0}};
        painter->drawPolyline(signal, std::size(signal));
        painter->setBrush(colors.canvas);
        painter->drawEllipse(QPointF(-44, 0), 5, 5);
        painter->drawEllipse(QPointF(44, 0), 5, 5);
    } else {
        const QString action = fileDrop->blocked ? "无法绑定"
            : fileDrop->target.isNull() ? "添加文件" : "替换绑定";
        const int maxWidth = std::min(340, viewport()->width() - 24);
        if (maxWidth > 52) {
            const QFontMetrics metrics = painter->fontMetrics();
            const QString name = metrics.elidedText(fileDisplayName(fileDrop->path), Qt::ElideMiddle, maxWidth - 44);
            const int width = std::min(maxWidth, std::max(metrics.horizontalAdvance(name), metrics.horizontalAdvance(action)) + 44);
            const int x = std::clamp(fileDrop->cursor.x() + 12, 8, viewport()->width() - width - 8);
            int y = fileDrop->cursor.y() >= 60 ? fileDrop->cursor.y() - 56 : fileDrop->cursor.y() + 20;
            if (!targetArea.isNull() && targetArea.top() >= 64)
                y = targetArea.top() - 56;
            else if (!targetArea.isNull() && targetArea.bottom() <= viewport()->height() - 64)
                y = targetArea.bottom() + 8;
            const QRectF badge(x, y, width, 48);
            const QColor border = fileDrop->blocked ? colors.error : colors.accent;
            painter->setRenderHint(QPainter::Antialiasing);
            painter->setPen(QPen(border, 1));
            painter->setBrush(colors.card);
            painter->drawRoundedRect(badge, 7, 7);
            paintWorkspaceIcon(*painter, WorkspaceIcon::File, QRectF(x + 11, y + 13, 22, 22), border);
            painter->setPen(colors.text);
            painter->drawText(badge.adjusted(37, 5, -7, -24), Qt::AlignVCenter,
                              metrics.elidedText(action, Qt::ElideRight, width - 44));
            painter->setPen(colors.muted);
            painter->drawText(badge.adjusted(37, 24, -7, -5), Qt::AlignVCenter, name);
        }
    }
    painter->restore();
}

void Canvas::updateFileDrop(const QPoint &position)
{
    const auto *node = qgraphicsitem_cast<NodeItem *>(itemAt(position));
    fileDrop->cursor = position;
    fileDrop->blocked = node && node->definition.id != fileModuleType;
    fileDrop->target = node && !fileDrop->blocked ? node->id : QUuid{};
    viewport()->update();
}

void Canvas::clearFileDrop()
{
    if (fileDrop) {
        fileDrop.reset();
        viewport()->update();
    }
}

void Canvas::dragEnterEvent(QDragEnterEvent *event)
{
    clearFileDrop();
    const auto urls = event->mimeData()->urls();
    if (urls.size() != 1 || !urls.first().isLocalFile() || !event->possibleActions().testFlag(Qt::CopyAction)) {
        event->ignore();
        return;
    }
    const QString path = urls.first().toLocalFile();
    const auto *parameter = parameterDefinition(*moduleDefinition(fileModuleType), filePathParameter);
    if (path.isEmpty() || !acceptsParameter(*parameter, path) || QFileInfo(path).isDir()) {
        event->ignore();
        return;
    }
    fileDrop.emplace();
    fileDrop->path = path;
    updateFileDrop(event->position().toPoint());
    event->setDropAction(Qt::CopyAction);
    event->accept();
}

void Canvas::dragMoveEvent(QDragMoveEvent *event)
{
    if (fileDrop) {
        updateFileDrop(event->position().toPoint());
        if (!fileDrop->blocked) {
            event->setDropAction(Qt::CopyAction);
            event->accept();
            return;
        }
    }
    event->ignore();
}

void Canvas::dragLeaveEvent(QDragLeaveEvent *event)
{
    clearFileDrop();
    event->accept();
}

void Canvas::dropEvent(QDropEvent *event)
{
    if (!fileDrop) {
        event->ignore();
        return;
    }
    updateFileDrop(event->position().toPoint());
    const FileDrop drop = *fileDrop;
    clearFileDrop();
    if (drop.blocked) {
        event->ignore();
        return;
    }
    if (drop.target.isNull()) {
        addModuleAt(fileModuleType, mapToScene(drop.cursor), drop.path);
    } else {
        Q_EMIT fileBindingRequested(drop.target, drop.path);
        if (selectedNode() != drop.target)
            selectNode(drop.target);
    }
    event->setDropAction(Qt::CopyAction);
    event->accept();
}

bool Canvas::viewportEvent(QEvent *event)
{
    const auto type = event->type();
    const bool press = type == QEvent::MouseButtonPress || type == QEvent::MouseButtonDblClick;
    if (press || type == QEvent::MouseMove || type == QEvent::MouseButtonRelease) {
        auto *mouse = static_cast<QMouseEvent *>(event);
        const auto button = mouse->button();
        // Keep the first drag in control, including when the other button outlasts it.
        constexpr auto dragButtons = Qt::LeftButton | Qt::MiddleButton;
        if (press && ignoredDragButton == Qt::NoButton && dragButtons.testFlag(button)
            && mouse->buttons().testFlags(dragButtons))
            ignoredDragButton = button;
        if (ignoredDragButton != Qt::NoButton) {
            if (button == ignoredDragButton) {
                if (type == QEvent::MouseButtonRelease)
                    ignoredDragButton = Qt::NoButton;
                event->accept();
                return true;
            }
            // Qt keeps the scene mouse grab until the last visible button is released.
            QMouseEvent filtered(type, mouse->position(), mouse->scenePosition(), mouse->globalPosition(),
                                 button, mouse->buttons() & ~ignoredDragButton, mouse->modifiers(),
                                 mouse->source(), mouse->pointingDevice());
            filtered.setTimestamp(mouse->timestamp());
            const bool handled = QGraphicsView::viewportEvent(&filtered);
            event->setAccepted(filtered.isAccepted());
            return handled;
        }
    }
    // A replacement viewport created under a style sheet can miss font inheritance.
    if (event->type() == QEvent::Show)
        viewport()->setFont(workspace->font());
#ifdef FANTASYHOST_OPENGL
    if (event->type() == QEvent::Show && pendingOpenGLValidation) {
        if (auto *gl = qobject_cast<QOpenGLWidget *>(viewport())) {
            const bool announceRenderer = *std::exchange(pendingOpenGLValidation, std::nullopt);
            QTimer::singleShot(180, this, [this, gl = QPointer<QOpenGLWidget>(gl), announceRenderer] {
                if (!gl || viewport() != gl.data())
                    return;
                if (!gl->isValid()) {
                    setOpenGLViewport(false);
                    Q_EMIT message("OpenGL 初始化失败，已切回软件绘制。");
                    return;
                }
                if (!announceRenderer)
                    return;
                gl->makeCurrent();
                const auto *name = gl->context()->functions()->glGetString(GL_RENDERER);
                const QString renderer = name ? QString::fromLatin1(reinterpret_cast<const char *>(name)) : QString();
                gl->doneCurrent();
                Q_EMIT message(renderer.isEmpty() ? "OpenGL 绘制已启用" : QString("OpenGL 绘制 · %1").arg(renderer));
            });
        }
    }
#endif
    if (event->type() == QEvent::Leave && !waveformDrag)
        clearWaveformHover();
    if (event->type() == QEvent::ToolTip) {
        auto *help = static_cast<QHelpEvent *>(event);
        if (const auto hit = portAt(help->pos())) {
            if (const NodeItem *item = nodes.value(hit->endpoint.node)) {
                if (const auto *port = item->port(hit->output, hit->endpoint.port)) {
                    QString label = port->label;
                    if (port->type == DataType::FileRead)
                        label += hit->output ? " · 向相连模块提供文件路径" : " · 接收文件模块提供的路径";
                    else if (port->type == DataType::FileWrite)
                        label += hit->output ? " · 使用相连文件模块的写入路径" : " · 向相连模块提供写入路径";
                    QToolTip::showText(help->globalPos(), label, viewport());
                    return true;
                }
            }
        }
        if (const auto *node = qgraphicsitem_cast<NodeItem *>(itemAt(help->pos()))) {
            const QString label = node->controlToolTip(node->mapFromScene(mapToScene(help->pos())));
            if (!label.isEmpty()) {
                QToolTip::showText(help->globalPos(), label, viewport());
                return true;
            }
        }
    }
    return QGraphicsView::viewportEvent(event);
}

void Canvas::wheelEvent(QWheelEvent *event)
{
    if (!resizingNode.isNull() || waveformDrag) {
        event->accept();
        return;
    }
    const QPoint cursor = event->position().toPoint();
    const QPoint angle = event->angleDelta();
    const QPoint pixel = event->pixelDelta();
    const qreal vertical = angle.y() ? angle.y() / 120.0 : pixel.y() / 90.0;
    const qreal horizontal = angle.x() ? angle.x() / 120.0 : pixel.x() / 90.0;
    if (!spaceHeld && !wireStart && panButton == Qt::NoButton && transform().m11() >= detailZoom) {
        if (auto *node = qgraphicsitem_cast<NodeItem *>(itemAt(cursor))) {
            const QPointF position = node->mapFromScene(mapToScene(cursor));
            if (!event->modifiers().testFlag(Qt::ControlModifier) && node->scrollPlainText(position, vertical)) {
                event->accept();
                return;
            }
            const WaveformHit hit = node->recordingHit(position);
            if (hit.isAxis() && !node->onResizeGrip(position)) {
                const double steps = hit.region == WaveformRegion::TimeAxis && std::abs(horizontal) > std::abs(vertical)
                    ? horizontal : vertical;
                if (steps != 0 && node->adjustRecording(hit, position, steps, event->modifiers().testFlag(Qt::ShiftModifier)))
                    scheduleRecordingViewport(node->id);
                updateHover(cursor);
                event->accept();
                return;
            }
        }
    }
    const qreal steps = vertical;
    if (steps == 0) {
        event->ignore();
        return;
    }
    const QPointF anchor = mapToScene(cursor);
    const qreal current = transform().m11();
    const qreal next = std::clamp(current * std::pow(1.16, steps), minimumZoom, 2.6);
    if (next == current) {
        event->accept();
        return;
    }
    scale(next / current, next / current);
    centerOn(mapToScene(viewport()->rect().center()) + anchor - mapToScene(cursor));
    if (wireStart)
        updateWire(cursor);
    else if (!spaceHeld && panButton == Qt::NoButton)
        updateHover(cursor);
    Q_EMIT zoomChanged(next * 100);
    event->accept();
}

std::optional<Canvas::PortHit> Canvas::portAt(const QPoint &position) const
{
    const qreal zoom = transform().m11();
    if (zoom < detailZoom)
        return std::nullopt;
    const QPointF scenePosition = mapToScene(position);
    // Widen the drop zone while wiring, without stealing clicks from a card.
    const qreal radius = wireStart ? std::clamp(14 / zoom, 9.0, 18.0) : 9.0;
    const QRectF nearby(scenePosition - QPointF(radius, radius), QSizeF(2 * radius, 2 * radius));
    for (QGraphicsItem *item : workspace->items(nearby, Qt::IntersectsItemBoundingRect)) {
        auto *node = qgraphicsitem_cast<NodeItem *>(item);
        if (!node)
            continue;
        const auto local = node->mapFromScene(scenePosition);
        for (bool output : {false, true}) {
            if (const auto *port = node->nearbyPort(output, local, radius))
                return PortHit{{node->id, port->id}, output};
        }
        if (node->card().contains(local))
            break;
    }
    return std::nullopt;
}

QString Canvas::wireError(const PortHit &target) const
{
    if (wireStart->output == target.output)
        return "请连接一个输出端口和一个输入端口。";
    const Endpoint &from = wireStart->output ? wireStart->endpoint : target.endpoint;
    const Endpoint &to = wireStart->output ? target.endpoint : wireStart->endpoint;
    return graph.connectionError(from, to, true);
}

void Canvas::updateWire(const QPoint &position)
{
    auto target = portAt(position);
    if (target == wireStart)
        target.reset();
    if (!(wireTarget == target)) {
        wireTarget = target;
        wireValid = target && wireError(*target).isEmpty();
    }
    const NodeItem *item = nodes.value(wireStart->endpoint.node);
    const bool output = wireStart->output;
    const QPointF start = item->mapToScene(item->portPosition(output, wireStart->endpoint.port));
    QPointF end = mapToScene(position);
    if (target) {
        const NodeItem *other = nodes.value(target->endpoint.node);
        end = other->mapToScene(other->portPosition(target->output, target->endpoint.port));
    }
    const auto *port = item->port(output, wireStart->endpoint.port);
    const QColor color = target && !wireValid ? colors.error : portColor(port->type, colors, port->id);
    draftWire->setPen(QPen(color, 2, wireValid ? Qt::SolidLine : Qt::DashLine, Qt::RoundCap));
    QPainterPath path = output ? wirePath(start, end) : wirePath(end, start);
    if (target)
        path.addEllipse(end, 8.5, 8.5);
    draftWire->setPath(path);
}

void Canvas::cancelWire()
{
    if (!wireStart)
        return;
    wireStart.reset();
    wireTarget.reset();
    wireValid = false;
    delete draftWire;
    draftWire = nullptr;
    viewport()->setCursor(spaceHeld ? Qt::OpenHandCursor : Qt::ArrowCursor);
}

NodeItem *Canvas::resizeGripAt(const QPoint &position) const
{
    auto *node = qgraphicsitem_cast<NodeItem *>(itemAt(position));
    return node && node->onResizeGrip(node->mapFromScene(mapToScene(position))) ? node : nullptr;
}

void Canvas::resizeCard(const QPoint &position)
{
    if (NodeItem *node = nodes.value(resizingNode)) {
        const QPointF delta = mapToScene(position) - resizeOrigin;
        const QSizeF size = node->fittedResize(resizeInitialSize + QSizeF(delta.x(), delta.y()));
        if (size != node->card().size() && graph.resizeNode(node->id, size)) {
            node->resizeCard(size);
            updateEdges(node->id);
            notifyEdit();
        }
    }
}

void Canvas::clearWaveformHover()
{
    if (NodeItem *item = nodes.value(hoveredWaveform))
        item->setRecordingHover({});
    hoveredWaveform = QUuid{};
}

void Canvas::updateHover(const QPoint &position)
{
    auto *node = transform().m11() < detailZoom ? nullptr : qgraphicsitem_cast<NodeItem *>(itemAt(position));
    const QPointF local = node ? node->mapFromScene(mapToScene(position)) : QPointF();
    const auto hit = node ? node->recordingHit(local) : WaveformHit{};
    const auto cursor = node ? node->cursorAt(local, hit) : Qt::ArrowCursor;
    if (viewport()->cursor().shape() != cursor)
        viewport()->setCursor(cursor);
    if (node && cursor != Qt::SizeFDiagCursor && hit.region != WaveformRegion::None) {
        if (hoveredWaveform != node->id)
            clearWaveformHover();
        hoveredWaveform = node->id;
        const qreal radius = std::clamp(18 / transform().m11(), 7.0, 36.0);
        node->setRecordingHover({hit, local, radius});
        return;
    }
    clearWaveformHover();
}

void Canvas::mousePressEvent(QMouseEvent *event)
{
    const QPoint position = event->position().toPoint();
    if (panButton != Qt::NoButton || wireStart || !resizingNode.isNull() || waveformDrag) {
        event->accept();
        return;
    }
    if (event->button() == Qt::MiddleButton || (spaceHeld && event->button() == Qt::LeftButton)) {
        setFocus();
        clearWaveformHover();
        panButton = event->button();
        panPosition = position;
        viewport()->setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && transform().m11() >= detailZoom) {
        if (NodeItem *node = resizeGripAt(position)) {
            setFocus();
            clearWaveformHover();
            resizingNode = node->id;
            if (!node->isSelected())
                selectNode(node->id);
            resizeOrigin = mapToScene(position);
            resizeInitialSize = node->card().size();
            viewport()->setCursor(Qt::SizeFDiagCursor);
            event->accept();
            return;
        }
        if (const auto port = portAt(position)) {
            setFocus();
            clearWaveformHover();
            wireStart = port;
            draftWire = new DraftWireItem;
            workspace->addItem(draftWire);
            draftWire->setZValue(2);
            draftWire->setAcceptedMouseButtons(Qt::NoButton);
            viewport()->setCursor(Qt::CrossCursor);
            updateWire(position);
            event->accept();
            return;
        }
        if (auto *node = qgraphicsitem_cast<NodeItem *>(itemAt(position))) {
            const QPointF local = node->mapFromScene(mapToScene(position));
            const WaveformHit hit = node->recordingHit(local);
            if (hit.isAxis()) {
                setFocus();
                if (!node->isSelected())
                    selectNode(node->id);
                updateHover(position);
                waveformDrag = WaveformDrag{node->id, hit, local};
                viewport()->setCursor(hit.region == WaveformRegion::TimeAxis ? Qt::SizeHorCursor : Qt::SizeVerCursor);
                event->accept();
                return;
            }
        }
    }
    QGraphicsView::mousePressEvent(event);
}

void Canvas::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() == Qt::MiddleButton || (event->button() == Qt::LeftButton && spaceHeld)) {
        mousePressEvent(event);
        return;
    }
    const QPoint point = event->position().toPoint();
    if (event->button() == Qt::LeftButton && panButton == Qt::NoButton && !wireStart && !portAt(point)) {
        auto *node = qgraphicsitem_cast<NodeItem *>(itemAt(point));
        if (node && (node->definition.displaysText || node->definition.displaysPlainText || node->definition.id == fileModuleType)) {
            if (node->definition.displaysText || node->definition.displaysPlainText)
                Q_EMIT textEditRequested(node->id);
            else {
                if (selectedNode() != node->id)
                    selectNode(node->id);
                Q_EMIT fileBrowseRequested(node->id);
            }
            event->accept();
            return;
        }
    }
    QGraphicsView::mouseDoubleClickEvent(event);
}

void Canvas::mouseMoveEvent(QMouseEvent *event)
{
    const QPoint position = event->position().toPoint();
    if (panButton != Qt::NoButton) {
        const QPoint delta = position - panPosition;
        horizontalScrollBar()->setValue(horizontalScrollBar()->value() - delta.x());
        verticalScrollBar()->setValue(verticalScrollBar()->value() - delta.y());
        panPosition = position;
        event->accept();
    } else if (wireStart) {
        updateWire(position);
        event->accept();
    } else if (!resizingNode.isNull()) {
        resizeCard(position);
        event->accept();
    } else if (waveformDrag) {
        if (NodeItem *node = nodes.value(waveformDrag->node)) {
            const QPointF local = node->mapFromScene(mapToScene(position));
            if (node->dragRecording(waveformDrag->hit, local - waveformDrag->previous))
                scheduleRecordingViewport(node->id);
            waveformDrag->previous = local;
        }
        event->accept();
    } else {
        if (!spaceHeld && !event->buttons())
            updateHover(position);
        else if (event->buttons())
            clearWaveformHover();
        QGraphicsView::mouseMoveEvent(event);
    }
}

void Canvas::mouseReleaseEvent(QMouseEvent *event)
{
    if (waveformDrag && event->button() == Qt::LeftButton) {
        const QPoint position = event->position().toPoint();
        if (NodeItem *node = nodes.value(waveformDrag->node)) {
            const QPointF local = node->mapFromScene(mapToScene(position));
            if (node->dragRecording(waveformDrag->hit, local - waveformDrag->previous))
                scheduleRecordingViewport(node->id);
        }
        waveformDrag.reset();
        if (spaceHeld) {
            clearWaveformHover();
            viewport()->setCursor(Qt::OpenHandCursor);
        } else {
            updateHover(position);
        }
        event->accept();
        return;
    }
    if (!resizingNode.isNull() && event->button() == Qt::LeftButton) {
        const QPoint position = event->position().toPoint();
        resizeCard(position);
        resizingNode = QUuid{};
        finishEdit();
        viewport()->setCursor(spaceHeld ? Qt::OpenHandCursor : resizeGripAt(position) ? Qt::SizeFDiagCursor : Qt::ArrowCursor);
        event->accept();
        return;
    }
    if (event->button() == panButton) {
        panButton = Qt::NoButton;
        viewport()->setCursor(spaceHeld ? Qt::OpenHandCursor : Qt::ArrowCursor);
        event->accept();
        return;
    }
    if (wireStart && event->button() == Qt::LeftButton) {
        const auto target = portAt(event->position().toPoint());
        if (target && !(target == wireStart)) {
            QString error = target->output == wireStart->output ? wireError(*target) : QString();
            if (error.isEmpty()) {
                const Endpoint &from = wireStart->output ? wireStart->endpoint : target->endpoint;
                const Endpoint &to = wireStart->output ? target->endpoint : wireStart->endpoint;
                QList<QUuid> replaced;
                const QUuid id = graph.connect(from, to, &replaced, error);
                if (!id.isNull()) {
                    for (const QUuid &edge : replaced)
                        removeEdgeItem(edge);
                    addEdgeItem(graph.connections().value(id));
                    Q_EMIT topologyChanged();
                    Q_EMIT graphChanged();
                    if (!replaced.isEmpty())
                        Q_EMIT message(replaced.size() == 1 ? QString("已替换输入连接")
                            : QString("已切换输入来源，替换 %1 条连线").arg(replaced.size()));
                }
            }
            if (!error.isEmpty())
                Q_EMIT message(error);
        }
        cancelWire();
        event->accept();
        return;
    }
    QGraphicsView::mouseReleaseEvent(event);
    if (event->button() == Qt::LeftButton)
        finishEdit();
}

void Canvas::contextMenuEvent(QContextMenuEvent *event)
{
    if (panButton != Qt::NoButton || wireStart || !resizingNode.isNull() || waveformDrag)
        return;
    QMenu menu(this);
    const auto addPaste = [&] {
        auto *action = menu.addAction("粘贴", this, [this, position = mapToScene(event->pos())] { pasteClipboard(position); });
        action->setShortcut(QKeySequence::Paste);
        const QMimeData *mime = QGuiApplication::clipboard()->mimeData();
        action->setEnabled(mime && (mime->hasFormat("application/x-fantasyhost-nodes") || mime->hasText()));
    };
    if (QGraphicsItem *item = itemAt(event->pos()); item && (item->flags() & QGraphicsItem::ItemIsSelectable)) {
        if (!item->isSelected()) {
            workspace->clearSelection();
            item->setSelected(true);
        }
        if (const auto *node = qgraphicsitem_cast<NodeItem *>(item); node && node->definition.id == fileModuleType) {
            menu.addAction("选择文件…", this, [this, id = node->id] { Q_EMIT fileBrowseRequested(id); });
            if (!graph.node(node->id)->parameters.value(filePathParameter).toString().isEmpty())
                menu.addAction("解除绑定", this, [this, id = node->id] { Q_EMIT fileBindingRequested(id, {}); });
            menu.addSeparator();
        }
        bool canLock = false;
        bool canUnlock = false;
        for (auto *selected : workspace->selectedItems()) {
            if (const auto *node = qgraphicsitem_cast<NodeItem *>(selected)) {
                if (node->positionLocked())
                    canUnlock = true;
                else
                    canLock = true;
            }
        }
        if (canLock)
            menu.addAction("固定位置", this, [this] { setSelectionPositionLocked(true); });
        if (canUnlock)
            menu.addAction("解除固定", this, [this] { setSelectionPositionLocked(false); });
        if (canLock || canUnlock)
            menu.addSeparator();
        auto *copy = menu.addAction("复制", this, &Canvas::copySelection);
        copy->setShortcut(QKeySequence::Copy);
        copy->setEnabled(canLock || canUnlock);
        addPaste();
        menu.addSeparator();
        menu.addAction("删除选中项", this, &Canvas::removeSelection);
    } else {
        const QPointF position = mapToScene(event->pos());
        addPaste();
        menu.addSeparator();
        for (const ModuleDefinition &definition : moduleDefinitions()) {
            auto *action = menu.addAction(definition.name, this, [this, id = definition.id, position] { addModuleAt(id, position); });
            if (definition.id == webApiType && graph.hasWebApi())
                action->setEnabled(false);
        }
    }
    menu.exec(event->globalPos());
}

void Canvas::keyPressEvent(QKeyEvent *event)
{
    if (event->matches(QKeySequence::Copy)) {
        copySelection();
    } else if (event->matches(QKeySequence::Paste)) {
        const QPoint cursor = viewport()->mapFromGlobal(QCursor::pos());
        const QPointF position = viewport()->rect().contains(cursor)
            ? mapToScene(cursor) : mapToScene(viewport()->rect().center());
        pasteClipboard(position);
#ifdef Q_OS_MACOS
    } else if (event->key() == Qt::Key_Backspace && event->modifiers() == Qt::NoModifier) {
        removeSelection();
#endif
    } else if (event->key() == Qt::Key_Delete) {
        removeSelection();
    } else if (event->key() == Qt::Key_Space) {
        if (!event->isAutoRepeat()) {
            spaceHeld = true;
            if (!wireStart && resizingNode.isNull() && panButton == Qt::NoButton && !waveformDrag) {
                clearWaveformHover();
                viewport()->setCursor(Qt::OpenHandCursor);
            }
        }
    } else if (event->key() == Qt::Key_Escape && wireStart) {
        cancelWire();
    } else {
        QGraphicsView::keyPressEvent(event);
        return;
    }
    event->accept();
}

void Canvas::keyReleaseEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Space) {
        if (!event->isAutoRepeat()) {
            spaceHeld = false;
            if (!wireStart && resizingNode.isNull() && panButton == Qt::NoButton && !waveformDrag)
                updateHover(viewport()->mapFromGlobal(QCursor::pos()));
        }
        event->accept();
    } else {
        QGraphicsView::keyReleaseEvent(event);
    }
}

void Canvas::notifyEdit()
{
    // Dragging a group, a resize grip or a color slider produces many changes per gesture.
    if (!resizingNode.isNull() || workspace->mouseGrabberItem())
        pendingEdit = true;
    else
        Q_EMIT graphChanged();
}

void Canvas::finishEdit()
{
    if (std::exchange(pendingEdit, false))
        Q_EMIT graphChanged();
}

void Canvas::resetGestures()
{
    finishEdit();
    ignoredDragButton = Qt::NoButton;
    spaceHeld = false;
    panButton = Qt::NoButton;
    resizingNode = QUuid{};
    waveformDrag.reset();
    clearWaveformHover();
    cancelWire();
    viewport()->unsetCursor();
}

void Canvas::focusOutEvent(QFocusEvent *event)
{
    resetGestures();
    QGraphicsView::focusOutEvent(event);
}
