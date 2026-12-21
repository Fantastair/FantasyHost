#include "canvas.h"
#include "filter.h"
#include "runner.h"

#include <QApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QTemporaryDir>
#include <QtEndian>
#include <cmath>
#include <cstring>
#include <limits>

namespace {
void check(bool ok, const char *message)
{
    if (!ok)
        qFatal("%s", message);
}

QByteArray floats(std::initializer_list<float> values)
{
    QByteArray bytes;
    for (float value : values) {
        quint32 bits;
        std::memcpy(&bits, &value, sizeof(bits));
        bits = qToLittleEndian(bits);
        bytes.append(reinterpret_cast<const char *>(&bits), sizeof(bits));
    }
    return bytes;
}

void testStream()
{
    const auto definition = filterDefinition();
    QMap<QString, QByteArray> output;
    ModuleCallbacks callbacks;
    callbacks.report = [](const QString &) {};
    callbacks.publish = [&](const QString &port, const Packet &packet) {
        output[port] += std::get<QByteArray>(packet);
    };
    auto filter = definition.create(callbacks);
    auto settings = moduleDefaultParameters(definition);
    settings["processType"] = "stream";
    settings["inputLayout"] = "ports";
    settings["filterMode"] = "bypass";
    filter->setParameters(settings);

    const auto a = floats({1.25f, -3.5f});
    const auto b = floats({42});
    filter->receive("ch1", a.left(3));
    filter->receive("ch2", b);
    filter->receive("ch1", a.mid(3));
    check(output["ch1"] == a && output["ch2"] == b, "binary fragments crossed channels");

    output.clear();
    settings["encoding"] = "text";
    filter->setParameters(settings);
    filter->receive("ch2", QByteArray("4"));
    filter->receive("ch1", QByteArray(257, '1'));
    filter->receive("ch2", QByteArray("2\r\n"));
    filter->receive("ch2", QByteArray("1."));
    filter->resetInput("ch1");
    filter->receive("ch2", QByteArray("25\n"));
    check(output["ch2"] == floats({42, 1.25f}), "text or reset crossed channels");

    output.clear();
    settings["encoding"] = "f32le";
    settings["inputLayout"] = "frame";
    settings["filterMode"] = "notch";
    filter->setParameters(settings);
    filter->receive("ch1", floats({1, std::numeric_limits<float>::quiet_NaN(), 2, 3}));
    const auto afterInvalid = output.take("ch1");
    filter->resetInput("ch1");
    filter->receive("ch1", floats({2, 3}));
    check(afterInvalid == output.take("ch1") && afterInvalid.size() == 8, "invalid frame entered IIR history");

    settings["inputLayout"] = "ports";
    settings["filterMode"] = "lowpass";
    filter->setParameters(settings);
    const QByteArray samples = a.repeated(100);
    filter->receive("ch1", samples);
    filter->receive("ch2", samples.left(128));
    filter->resetInput("ch1");
    filter->receive("ch2", samples.mid(128));
    check(output["ch1"] == output["ch2"] && output["ch1"].size() == samples.size(), "FIR history lost at packet boundary");
}

void testFirImpulse()
{
    const auto definition = filterDefinition();
    QByteArray output;
    ModuleCallbacks callbacks;
    callbacks.report = [](const QString &) {};
    callbacks.publish = [&](const QString &, const Packet &packet) { output += std::get<QByteArray>(packet); };
    auto filter = definition.create(callbacks);
    auto settings = moduleDefaultParameters(definition);
    settings["processType"] = "stream";
    settings["channels"] = 2;
    settings["filterMode"] = "lowpass";
    settings["sampleRate"] = 1000;
    settings["cutoff"] = 100;
    for (int taps : {31, 127, 511}) {
        settings["tapCount"] = QString::number(taps);
        filter->setParameters(settings);
        output.clear();
        // Split the impulse across packets, then run beyond the end of the ring.
        const auto input = floats({1, 0}) + floats({0, 0}).repeated(taps);
        filter->receive("ch1", input.left(3));
        filter->receive("ch1", input.mid(3));
        check(output.size() == input.size(), "FIR frame count changed");
        const auto sample = [&](int frame, int channel) {
            const auto bits = qFromLittleEndian<quint32>(output.constData() + (2 * frame + channel) * 4);
            float value;
            std::memcpy(&value, &bits, sizeof(value));
            return value;
        };
        double gain = 0;
        for (int i = 0; i < taps; ++i) {
            check(sample(i, 0) == sample(taps - 1 - i, 0), "FIR impulse is not symmetric");
            check(sample(i, 1) == 0, "FIR impulse crossed channels");
            gain += sample(i, 0);
        }
        check(std::abs(gain - 1) < 1e-6 && std::abs(sample(taps / 2, 0) - 0.2) < 0.001,
              "incorrect FIR gain or delay");
        check(sample(taps, 0) == 0, "expired impulse remained in FIR history");
    }
}

void testScopeInput()
{
    const auto &definition = *moduleDefinition("scope");
    QList<double> channels[2];
    ModuleCallbacks callbacks;
    callbacks.report = [](const QString &) {};
    callbacks.samples = [&](int channel, const QList<double> &values) { channels[channel].append(values); };
    auto scope = definition.create(callbacks);
    auto settings = moduleDefaultParameters(definition);
    settings["layout"] = "frame";
    settings["channels"] = 2;
    settings["encoding"] = "i16le";
    scope->setParameters(settings);
    scope->receive("ch1", QByteArray::fromHex("ff"));
    scope->receive("ch1", QByteArray::fromHex("ff00010080ff7f"));
    check(channels[0] == QList<double>{-1, -32768} && channels[1] == QList<double>{256, 32767}, "split Int16 LE frame");
    settings["encoding"] = "text";
    scope->setParameters(settings);
    scope->receive("ch1", QByteArray("1;2\r\n3,bad\n4 5\n"));
    check(channels[0] == QList<double>{-1, -32768, 1, 4} && channels[1] == QList<double>{256, 32767, 2, 5},
          "text frame validation");
}

void testDynamicPorts()
{
    Graph graph;
    const auto serial = graph.addNode("serial", {});
    const auto filter = graph.addNode("filter", {});
    const auto scope = graph.addNode("scope", {});
    graph.setParameter(filter, "processType", "stream");
    graph.setParameter(filter, "inputLayout", "ports");
    QString error;
    const auto incoming = graph.connect({serial, "out"}, {filter, "ch1"}, nullptr, error);
    const auto outgoing = graph.connect({filter, "ch1"}, {scope, "ch1"}, nullptr, error);
    check(!incoming.isNull() && !outgoing.isNull(), "stream wiring failed");
    QList<QUuid> removed;
    graph.setParameter(filter, "channels", 1, &removed);
    check(removed.isEmpty() && graph.connections().size() == 2, "compatible CH1 wiring lost");
    graph.setParameter(filter, "processType", "waveform", &removed);
    check(removed.contains(incoming) && removed.contains(outgoing) && graph.connections().isEmpty(),
          "changing CH1 type left invalid wiring");
    Graph loaded;
    check(Graph::fromJson(graph.selectionJson(graph.nodes().keys()), loaded, error), "cannot reload changed filter");
}

void testGraphValidation()
{
    Graph graph;
    QString error;
    const auto a = graph.addNode("serial", {});
    const auto b = graph.addNode("serial", {100, 0});
    const auto c = graph.addNode("serial", {200, 0});
    const auto file = graph.addNode("file", {});
    const auto otherFile = graph.addNode("file", {});
    const auto recorder = graph.addNode("recorder", {});
    graph.setParameter(recorder, "channels", 2);
    const auto wire = [&](Endpoint from, Endpoint to) {
        check(!graph.connect(from, to, nullptr, error).isNull(), "valid wire rejected");
    };
    wire({a, "out"}, {b, "in"});
    wire({b, "out"}, {c, "in"});
    wire({file, "read"}, {recorder, "ch1"});
    wire({recorder, "fileDestination"}, {file, "write"});
    const auto data = graph.selectionJson(graph.nodes().keys());
    Graph loaded;
    check(Graph::fromJson(data, loaded, error) && loaded.connections().size() == 4, "file binding treated as a cycle");
    const auto reject = [&](Endpoint from, Endpoint to) {
        check(!graph.connectionError(from, to, false).isEmpty(), "invalid interactive wire accepted");
        auto object = QJsonDocument::fromJson(data).object();
        auto edges = object.value("connections").toArray();
        edges.append(QJsonObject{{"id", QUuid::createUuid().toString()},
                                 {"from", QJsonObject{{"node", from.node.toString()}, {"port", from.port}}},
                                 {"to", QJsonObject{{"node", to.node.toString()}, {"port", to.port}}}});
        object.insert("connections", edges);
        check(!Graph::fromJson(QJsonDocument(object).toJson(), loaded, error)
              && loaded.node(a) && loaded.connections().size() == 4, "invalid file accepted or replaced live graph");
    };
    reject({c, "out"}, {a, "in"});
    reject({a, "out"}, {c, "in"});
    reject({c, "out"}, {recorder, "ch2"});
    reject({recorder, "fileDestination"}, {otherFile, "write"});
    reject({QUuid::createUuid(), "out"}, {a, "in"});

    Graph selection;
    check(selection.paste(graph.selectionJson({a, b, b}), {Graph::nodePositionLimit, 0}, nullptr, error),
          "paste at canvas boundary");
    check(selection.nodes().size() == 2 && selection.connections().size() == 1
          && std::abs(selection.nodes().first().position.x() - selection.nodes().last().position.x()) == 100,
          "paste changed spacing or retained external connections");
    check(selection.insertGraph(selection, {}, nullptr, error) && selection.nodes().size() == 4
          && selection.connections().size() == 2, "self-insertion failed");
}

void testPositionLock()
{
    Graph graph;
    const auto id = graph.addNode("serial", {30, 40});
    const Graph unlocked = graph;
    check(graph.setPositionLocked(id, true) && !graph.setPositionLocked(id, true) && !(graph == unlocked),
          "position lock was not recorded as a single change");
    graph.moveNode(id, {90, 80});
    check(graph.node(id)->position == QPointF(30, 40), "locked node moved");
    QString error;
    Graph pasted;
    check(pasted.paste(graph.selectionJson({id}), {50, 60}, nullptr, error)
          && pasted.nodes().size() == 1 && pasted.nodes().first().positionLocked
          && pasted.nodes().first().position == QPointF(50, 60), "paste lost lock or ignored target position");
    check(graph.setPositionLocked(id, false), "unlock failed");
    graph.moveNode(id, {90, 80});
    check(graph.node(id)->position == QPointF(90, 80), "unlocked node cannot move");

    auto project = QJsonDocument::fromJson(graph.selectionJson({id})).object();
    auto entry = project.value("nodes").toArray().first().toObject();
    entry.insert("positionLocked", "false");
    project.insert("nodes", QJsonArray{entry});
    check(!Graph::fromJson(QJsonDocument(project).toJson(), graph, error) && graph.node(id),
          "non-boolean position lock accepted");
}

void testWaveformRouting()
{
    Graph graph;
    const auto recorder = graph.addNode("recorder", {});
    const auto bundle = graph.addNode("spectrum", {});
    const auto single = graph.addNode("spectrum", {});
    graph.setParameter(recorder, "channels", 2);
    graph.setParameter(recorder, "viewportOutput", "both");
    QString error;
    check(!graph.connect({recorder, "viewport"}, {bundle, "waveform"}, nullptr, error).isNull()
          && !graph.connect({recorder, "ch2"}, {single, "waveform"}, nullptr, error).isNull(), "waveform wiring");

    QHash<QUuid, SpectrumFrame> frames;
    GraphRunner runner;
    QObject::connect(&runner, &GraphRunner::spectrumReceived, [&](const QUuid &id, const SpectrumFrame &frame) {
        frames.insert(id, frame);
    });
    runner.sync(graph);
    graph.addNode("control", {});
    runner.sync(graph);
    QList<QPointF> samples;
    for (int i = 0; i < 16; ++i)
        samples.append({i / 16.0, double(i % 3)});
    runner.publishWaveform(recorder, WaveformViewport::fromSamples({}, {samples, samples}));
    check(frames[bundle].traces.size() == 2 && frames[single].traces.size() == 1
          && frames[single].traces.first().channel == 1, "waveform channel routing changed");
    graph.removeNode(recorder);
    runner.sync(graph);
    check(!runner.hasWaveformReceivers(recorder) && frames[bundle].traces.isEmpty()
          && frames[single].traces.isEmpty(), "removed source retained a spectrum");
}

void testProjectAndCanvas()
{
    QTemporaryDir dir;
    Graph graph;
    const auto serial = graph.addNode("serial", {0, 0});
    const auto scope = graph.addNode("scope", {400, 0});
    graph.setPositionLocked(serial, true);
    QString error;
    check(!graph.connect({serial, "out"}, {scope, "ch1"}, nullptr, error).isNull(), "connect failed");
    const auto path = dir.filePath("中文 工程.fhgraph");
    Graph loaded;
    check(dir.isValid() && graph.save(path, error) && Graph::load(path, loaded, error), "project round trip failed");
    check(loaded.nodes().size() == 2 && loaded.connections().size() == 1, "project contents changed");
    check(loaded == graph, "project did not preserve node settings and position locks");
    Canvas canvas(loaded);
    canvas.rebuild();
    canvas.selectNode(serial);
#ifdef Q_OS_MACOS
    QKeyEvent backspace(QEvent::KeyPress, Qt::Key_Backspace, Qt::NoModifier);
    QApplication::sendEvent(&canvas, &backspace);
    check(!loaded.node(serial) && loaded.connections().isEmpty(), "Mac delete key failed");
    canvas.selectNode(scope);
#endif
    QKeyEvent del(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
    QApplication::sendEvent(&canvas, &del);
    check(!loaded.node(serial) && loaded.connections().isEmpty() && canvas.selectedNode().isNull(), "delete failed");
#ifdef Q_OS_MACOS
    check(loaded.nodes().isEmpty(), "forward delete failed");
#endif
}
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    check(formatSerialOutput({}, true).isEmpty(), "empty HEX preview");
    check(formatSerialOutput(QByteArray::fromHex("000102030405060708090a0b0c0d0e0fff"), true)
              == "00 01 02 03 04 05 06 07 08 09 0A 0B 0C 0D 0E 0F\nFF", "HEX preview line breaks");
    testStream();
    testFirImpulse();
    testScopeInput();
    testDynamicPorts();
    testGraphValidation();
    testPositionLock();
    testWaveformRouting();
    testProjectAndCanvas();
}
