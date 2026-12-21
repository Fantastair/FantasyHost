#include "canvas.h"

#include <QApplication>
#include <QEventLoop>
#include <QGraphicsPathItem>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QTextLayout>

namespace {
void check(bool ok, const char *message)
{
    if (!ok)
        qFatal("%s", message);
}

void testDynamicWire()
{
    ModuleDefinition source;
    source.id = source.name = "test.dynamic";
    source.create = [](ModuleCallbacks) { return std::unique_ptr<Module>{}; };
    source.parameters = {{"mode", "Mode", ParameterKind::Number, 0, 0, 1, 0, false, true}};
    source.dynamicOutputs = [](const QJsonObject &parameters) {
        return QList<PortDefinition>{{"out", "Out", parameters.value("mode").toInt() ? DataType::Number : DataType::Bytes}};
    };
    QString error;
    check(registerModule(source, error), "failed to register dynamic module");
    Graph graph;
    const auto a = graph.addNode(source.id, {});
    const auto b = graph.addNode("text", {400, 0});
    check(!graph.connect({a, "out"}, {b, "value"}, nullptr, error).isNull(), "missing dynamic wire");
    Canvas canvas(graph);
    const auto &colors = themeColors(false);
    canvas.setTheme(colors);
    canvas.rebuild();
    const auto wireColor = [&]() -> QColor {
        for (auto *item : canvas.scene()->items()) {
            if (auto *wire = dynamic_cast<QGraphicsPathItem *>(item)) {
                QImage pixel(1, 1, QImage::Format_ARGB32_Premultiplied);
                pixel.fill(Qt::transparent);
                QPainter painter(&pixel);
                painter.translate(QPointF(.5, .5) - wire->path().pointAtPercent(.5));
                wire->paint(&painter, nullptr, nullptr);
                painter.end();
                return pixel.pixelColor(0, 0);
            }
        }
        return {};
    };
    check(wireColor() == colors.bytes, "wrong initial wire color");
    QList<QUuid> removed;
    check(graph.setParameter(a, "mode", 1, &removed) && removed.isEmpty(), "compatible wire was lost");
    canvas.updateNodeSettings(*graph.node(a), removed);
    check(wireColor() == colors.number, "retained wire did not follow its output type");
}

void testSelection()
{
    Graph graph;
    Canvas canvas(graph);
    QList<QUuid> ids;
    for (int i = 0; i < 100; ++i)
        ids.append(graph.addNode("serial", {300. * (i % 10), 200. * (i / 10)}));
    int changes = 0;
    QObject::connect(&canvas, &Canvas::selectionChanged, [&] { ++changes; });
    canvas.addInsertedNodes(ids);
    check(changes == 1 && canvas.scene()->selectedItems().size() == ids.size(), "insertion exposed partial selections");
    canvas.removeSelection();
    check(changes == 2 && graph.nodes().isEmpty() && canvas.scene()->items().isEmpty(), "deletion exposed partial selections");
}

void testCanvasText()
{
    const QFont appFont = QApplication::font();
    QWidget host;
    QFont font = host.font();
    font.setLetterSpacing(QFont::AbsoluteSpacing, 3);
    host.setFont(font);
    Graph graph;
    const auto id = graph.addNode("text", {});
    Canvas canvas(graph, &host);
    canvas.rebuild();
    host.setStyleSheet(workspaceStyle(themeColors(false)));
    host.show();
    check(canvas.scene()->font().hintingPreference() == QFont::PreferNoHinting
          && canvas.viewport()->font().hintingPreference() == QFont::PreferNoHinting, "canvas font was not applied");
    canvas.setViewport(new QWidget);
    check(canvas.viewport()->font().hintingPreference() == QFont::PreferNoHinting
          && QApplication::font() == appFont && host.font() == font, "canvas font lost or leaked");

    const qreal emptyWidth = canvas.contentBounds().width();
    const QString text = QStringLiteral("CH1 123.45 Hz");
    QEventLoop events;
    QObject::connect(&canvas, &Canvas::displayTextPresented, &events, &QEventLoop::quit);
    canvas.setNodeDisplayText(id, text);
    QTimer::singleShot(2000, &events, &QEventLoop::quit);
    events.exec();
    font.setHintingPreference(QFont::PreferNoHinting);
    font.setWeight(QFont::DemiBold);
    font.setPixelSize(19);
    QTextLayout layout(text, font);
    layout.beginLayout();
    QTextLine line = layout.createLine();
    line.setNumColumns(text.size());
    layout.endLayout();
    check(canvas.contentBounds().width() - emptyWidth == qCeil(line.naturalTextWidth()), "text card measurement mismatch");
}

void testPlacement()
{
    Graph graph;
    Canvas canvas(graph);
    canvas.resize(900, 680);
    canvas.show();
    QApplication::processEvents();
    canvas.centerOn(0, 0);
    const auto view = canvas.mapToScene(canvas.viewport()->rect()).boundingRect();
    QList<QRectF> occupied;
    for (int i = 0; i < 5; ++i) {
        canvas.addModule("serial");
        check(canvas.mapToScene(canvas.viewport()->rect()).boundingRect() == view, "adding a card scrolled past available space");
        const auto rect = canvas.scene()->selectedItems().first()->sceneBoundingRect();
        check(view.contains(rect), "added card is outside the viewport");
        for (const auto &previous : occupied)
            check(!previous.intersects(rect), "added card overlaps an existing card");
        occupied.append(rect);
    }
}

void testRasterCurves()
{
    // A software viewport or a PNG export must still get one native stroke.
    const auto render = [](bool canvas) {
        QImage image(260, 120, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.scale(1.365, 1.365);
        QPainterPath path({6, 16});
        path.cubicTo(98, 16, 92, 51, 182, 51);
        for (auto style : {Qt::SolidLine, Qt::DashLine}) {
            const QPen pen(QColor("#2855b5"), 2.1, style, Qt::RoundCap);
            if (canvas) {
                const QPen previous = painter.pen();
                strokeCanvasCurve(painter, path, pen);
                check(painter.pen() == previous, "curve changed the caller's pen");
            } else {
                painter.setPen(pen);
                painter.drawPath(path);
            }
            painter.translate(0, 24);
        }
        painter.end();
        return image;
    };
    check(render(true) == render(false), "software curves changed");
}

void sendMouse(Canvas &canvas, QEvent::Type type, QPoint local, Qt::MouseButton button, Qt::MouseButtons buttons)
{
    QMouseEvent event(type, local, canvas.viewport()->mapToGlobal(local), button, buttons, Qt::NoModifier);
    QApplication::sendEvent(canvas.viewport(), &event);
}

auto canvasMouse(Canvas &canvas)
{
    return [&canvas](QEvent::Type type, QPointF point) {
        sendMouse(canvas, type, canvas.mapFromScene(point), type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                  type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton);
    };
}

void testIndependentDrags()
{
    Graph graph;
    const auto id = graph.addNode("serial", {});
    Canvas canvas(graph);
    canvas.resize(900, 680);
    canvas.rebuild();
    canvas.show();
    QApplication::processEvents();
    canvas.centerOn(0, 0);
    int edits = 0;
    QObject::connect(&canvas, &Canvas::graphChanged, [&] { ++edits; });
    for (auto first : {Qt::LeftButton, Qt::MiddleButton}) {
        const auto second = first == Qt::LeftButton ? Qt::MiddleButton : Qt::LeftButton;
        for (bool releaseFirst : {true, false}) {
            canvas.selectNode({});
            const auto before = graph.node(id)->position;
            const auto origin = canvas.mapFromScene(QPointF());
            const auto start = canvas.mapFromScene(before + QPointF(60, 20));
            const QPoint delta(16, 9);
            edits = 0;
            sendMouse(canvas, QEvent::MouseButtonPress, start, first, first);
            sendMouse(canvas, QEvent::MouseMove, start + delta, Qt::NoButton, first);
            sendMouse(canvas, QEvent::MouseButtonPress, start + delta, second, first | second);
            sendMouse(canvas, QEvent::MouseMove, start + 2 * delta, Qt::NoButton, first | second);
            if (first == Qt::LeftButton)
                check(canvas.mapFromScene(QPointF()) == origin, "middle button stole an active node drag");
            const auto held = releaseFirst ? second : first;
            sendMouse(canvas, QEvent::MouseButtonRelease, start + 2 * delta, releaseFirst ? first : second, held);
            if (releaseFirst)
                check(!canvas.scene()->mouseGrabberItem(), "released drag left a scene grabber behind");
            sendMouse(canvas, QEvent::MouseMove, start + 3 * delta, Qt::NoButton, held);
            sendMouse(canvas, QEvent::MouseButtonRelease, start + 3 * delta, held, Qt::NoButton);
            check(!canvas.scene()->mouseGrabberItem(), "next drag would still be captured");
            const auto offset = (releaseFirst ? 2 : 3) * delta;
            if (first == Qt::LeftButton) {
                check(canvas.mapFromScene(QPointF()) == origin, "ignored middle press started a delayed pan");
                check(graph.node(id)->position == before + offset && edits == 1, "node drag was interrupted or split");
            } else {
                check(canvas.mapFromScene(QPointF()) == origin + offset, "left button interrupted panning");
                check(graph.node(id)->position == before && edits == 0 && canvas.selectedNode().isNull(),
                      "panning selected or edited a node");
            }
        }
    }

    // A quick second press is delivered as a double-click, even for panning.
    const QPointF before = graph.node(id)->position;
    const QPoint origin = canvas.mapFromScene(QPointF());
    const QPoint delta(-20, 10);
    edits = 0;
    for (auto button : {Qt::MiddleButton, Qt::LeftButton}) {
        if (button == Qt::LeftButton) {
            QKeyEvent space(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
            QApplication::sendEvent(&canvas, &space);
        }
        const auto start = canvas.mapFromScene(before + QPointF(60, 20));
        sendMouse(canvas, QEvent::MouseButtonDblClick, start, button, button);
        sendMouse(canvas, QEvent::MouseMove, start + delta, Qt::NoButton, button);
        sendMouse(canvas, QEvent::MouseButtonRelease, start + delta, button, Qt::NoButton);
    }
    QKeyEvent release(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier);
    QApplication::sendEvent(&canvas, &release);
    check(canvas.mapFromScene(QPointF()) == origin + 2 * delta && graph.node(id)->position == before && edits == 0,
          "repeated pan was passed to a node");
}

void testControlConsole()
{
    Graph graph;
    const auto id = graph.addNode("control", {});
    const auto camera = graph.addNode("openmv", {300, 0});
    QString error;
    check(!graph.connect({id, "control"}, {camera, "control"}, nullptr, error).isNull(), "missing control wire");
    Canvas canvas(graph);
    canvas.resize(900, 680);
    canvas.rebuild();
    canvas.show();
    QApplication::processEvents();
    canvas.centerOn(0, 0);
    QGraphicsPathItem *wire = nullptr;
    for (auto *item : canvas.scene()->items()) {
        if (auto *path = dynamic_cast<QGraphicsPathItem *>(item))
            wire = path;
    }
    check(wire && wire->path().pointAtPercent(0) == QPointF(84, 20), "wrong switch port position");
    const auto mouse = canvasMouse(canvas);
    const auto click = [&](int x) {
        mouse(QEvent::MouseButtonPress, QPointF(x, 20));
        mouse(QEvent::MouseButtonRelease, QPointF(x, 20));
    };
    QList<ControlAction> actions;
    QObject::connect(&canvas, &Canvas::controlActivated, [&](const QUuid &, ControlAction action) {
        actions.append(action);
    });
    click(30);
    check(actions == QList{ControlAction::RunStop}, "switch did not emit exactly one action");
    check(graph.setParameter(id, "controlMode", "extended"), "cannot enable pause");
    canvas.updateNodeSettings(*graph.node(id), {});
    check(wire->path().pointAtPercent(0) == QPointF(128, 20), "wire did not follow extended controls");
    click(56);
    check(actions.size() == 1, "pause was enabled before start");
    canvas.setControlState(id, ControlState::Running);
    click(56);
    check(actions == QList{ControlAction::RunStop, ControlAction::PauseResume}, "pause button did not work");
    canvas.setControlState(id, ControlState::Paused);
    check(graph.setParameter(id, "controlMode", "basic"), "cannot restore switch");
    canvas.updateNodeSettings(*graph.node(id), {});
    check(wire->path().pointAtPercent(0) == QPointF(84, 20), "wire did not return to switch");
    // The paused label reaches the left edge of the drag area.
    click(53);
    check(actions.size() == 2, "clicking the paused label sent a command");
    mouse(QEvent::MouseButtonPress, {53, 20});
    mouse(QEvent::MouseMove, {83, 60});
    mouse(QEvent::MouseButtonRelease, {83, 60});
    const QPointF position = graph.node(id)->position;
    check(!position.isNull() && actions.size() == 2, "dragging the label must only move the switch");
    check(wire->path().pointAtPercent(0) == position + QPointF(84, 20), "wire lost after dragging switch");
    mouse(QEvent::MouseButtonPress, position + QPointF(30, 20));
    mouse(QEvent::MouseButtonRelease, position + QPointF(30, 20));
    check(actions.size() == 3 && actions.last() == ControlAction::RunStop, "cannot stop after moving switch");
}

void testWiring()
{
    Graph graph;
    const auto a = graph.addNode("serial", {-400, -300});
    const auto b = graph.addNode("serial", {150, 100});
    Canvas canvas(graph);
    canvas.resize(900, 680);
    canvas.rebuild();
    canvas.show();
    QApplication::processEvents();
    canvas.centerOn(0, 0);
    const auto mouse = canvasMouse(canvas);
    const QPointF source = graph.node(a)->position + QPointF(234, 58);
    const QPointF drop = graph.node(b)->position + QPointF(-12, 58);
    mouse(QEvent::MouseButtonPress, source);
    mouse(QEvent::MouseMove, drop);
    check(canvas.scene()->items().size() == 3, "missing wire preview");
    QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(&canvas, &escape);
    mouse(QEvent::MouseButtonRelease, drop);
    check(graph.connections().isEmpty() && canvas.scene()->items().size() == 2, "cancelled draft persisted");
    mouse(QEvent::MouseButtonPress, source);
    mouse(QEvent::MouseMove, drop);
    mouse(QEvent::MouseButtonRelease, drop);
    check(graph.connections().size() == 1 && graph.connections().first().to.node == b, "port snap failed");
    QGraphicsPathItem *wire = nullptr;
    for (auto *item : canvas.scene()->items()) {
        if (auto *path = dynamic_cast<QGraphicsPathItem *>(item))
            wire = path;
    }
    check(wire && wire->contains(wire->path().pointAtPercent(.5)), "wire stroke cannot be selected");
    const auto path = wire->path();
    const auto chord = QLineF(path.pointAtPercent(0), path.pointAtPercent(1));
    check(!wire->contains((path.pointAtPercent(.25) + chord.pointAt(.25)) / 2), "blank space selects wire");
}

void testPresentations()
{
    Graph graph;
    const auto id = graph.addNode("recorder", {});
    Canvas canvas(graph);
    canvas.rebuild();
    QEventLoop events;
    QList<qint64> counts;
    QObject::connect(&canvas, &Canvas::recordingUpdated, [&](const QUuid &node, qint64 count) {
        counts.append(count);
        if (count == 1)
            canvas.sample(node, 0, {2.0});
        else
            events.quit();
    });
    canvas.sample(id, 0, {1.0});
    QTimer::singleShot(2000, &events, &QEventLoop::quit);
    events.exec();
    check(counts == QList<qint64>{1, 2}, "samples queued during presentation were lost");
    for (int i = 0; i < 3; ++i)
        canvas.setNodeStatus(id, "Ready");
    QTimer::singleShot(80, &events, &QEventLoop::quit);
    events.exec();
    check(counts.size() == 2, "status-only changes reread recorder samples");
}
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    testDynamicWire();
    testSelection();
    testCanvasText();
    testPlacement();
    testRasterCurves();
    testIndependentDrags();
    testControlConsole();
    testWiring();
    testPresentations();
    return 0;
}
