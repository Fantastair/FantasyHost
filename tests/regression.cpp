#include "canvas.h"
#include "filter.h"

#include <QApplication>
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

void testProjectAndCanvas()
{
    QTemporaryDir dir;
    Graph graph;
    const auto serial = graph.addNode("serial", {0, 0});
    const auto scope = graph.addNode("scope", {400, 0});
    QString error;
    check(!graph.connect({serial, "out"}, {scope, "ch1"}, nullptr, error).isNull(), "connect failed");
    const auto path = dir.filePath("中文 工程.fhgraph");
    Graph loaded;
    check(dir.isValid() && graph.save(path, error) && Graph::load(path, loaded, error), "project round trip failed");
    check(loaded.nodes().size() == 2 && loaded.connections().size() == 1, "project contents changed");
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
    testStream();
    testFirImpulse();
    testScopeInput();
    testProjectAndCanvas();
}
