#include "canvas.h"

#include <QApplication>
#include <QEventLoop>
#include <QGraphicsPathItem>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>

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
    const auto mouse = [&](QEvent::Type type, QPointF point) {
        const auto local = canvas.mapFromScene(point);
        QMouseEvent event(type, local, canvas.viewport()->mapToGlobal(local),
                          type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                          type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(canvas.viewport(), &event);
    };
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
    testPlacement();
    testWiring();
    testPresentations();
    return 0;
}
