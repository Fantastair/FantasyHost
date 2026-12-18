#include "runner.h"
#include "filemodule.h"
#include "spectrum.h"
#include "waveform.h"
#include "webapi.h"

#include <QSet>
#include <QTimer>
#include <array>

GraphRunner::GraphRunner(QObject *parent) : QObject(parent) {}

GraphRunner::~GraphRunner() { reset(); }

WebApiModule *GraphRunner::webApi(const QUuid &id)
{
    const auto found = modules.find(id);
    return found == modules.end() ? nullptr : dynamic_cast<WebApiModule *>(found->second.module.get());
}

void GraphRunner::sync(const Graph &graph)
{
    for (auto entry = modules.begin(); entry != modules.end();) {
        if (graph.nodes().contains(entry->first)) {
            ++entry;
        } else {
            entry->second.active = false;
            entry->second.module->close();
            statuses.remove(entry->first);
            entry = modules.erase(entry);
        }
    }
    for (const Node &node : graph.nodes()) {
        if (modules.find(node.id) == modules.end())
            add(node);
    }

    // Adding or removing an isolated node leaves the shared connection map intact.
    if (connections.isSharedWith(graph.connections()))
        return;

    QMultiHash<QUuid, QString> inputsToReset;
    QList<Connection> connectionsToReplay;
    const auto addEndpoint = [](QMultiHash<QUuid, QString> &endpoints, const Endpoint &endpoint) {
        if (!endpoints.contains(endpoint.node, endpoint.port))
            endpoints.insert(endpoint.node, endpoint.port);
    };
    // Install routes before resetting inputs, since a reset can propagate through a filter.
    for (const Connection &edge : std::as_const(connections)) {
        if (!graph.connections().contains(edge.id) && !fileWriters.contains(edge.to.node))
            addEndpoint(inputsToReset, edge.to);
    }
    routes.clear();
    routes.reserve(graph.connections().size());
    QMap<QUuid, Connection> nextFileWriters;
    QSet<QUuid> waveformSources;
    for (const Connection &edge : graph.connections()) {
        if (graph.node(edge.to.node)->type == fileModuleType && edge.to.port == fileWritePort) {
            nextFileWriters.insert(edge.to.node, edge);
            continue;
        }
        if (!connections.contains(edge.id)) {
            addEndpoint(inputsToReset, edge.to);
            if (moduleDefinition(graph.node(edge.from.node)->type)->recordsWaveform)
                waveformSources.insert(edge.from.node);
            else
                connectionsToReplay.append(edge);
        }
        routes.insert(edge.from.node, edge);
    }
    connections = graph.connections();
    const auto previousFileWriters = std::exchange(fileWriters, std::move(nextFileWriters));
    for (const Connection &edge : previousFileWriters) {
        if (!connections.contains(edge.id))
            updateFileDestination(edge, false);
    }
    for (const Connection &edge : std::as_const(fileWriters)) {
        if (previousFileWriters.value(edge.to.node).id != edge.id)
            updateFileDestination(edge, true);
    }
    for (auto target = inputsToReset.cbegin(); target != inputsToReset.cend(); ++target)
        resetInput({target.key(), target.value()});
    for (const Connection &edge : std::as_const(connectionsToReplay)) {
        const auto entry = modules.find(edge.from.node);
        if (entry != modules.end() && entry->second.active && !entry->second.closing) {
            if (const auto packet = entry->second.module->currentOutput(edge.from.port))
                pending.enqueue({edge.to, *packet});
        }
    }
    deliverPending();
    for (const QUuid &source : waveformSources)
        Q_EMIT waveformRequested(source);
}

void GraphRunner::add(const Node &node)
{
    const QUuid id = node.id;
    const ModuleDefinition &definition = *moduleDefinition(node.type);
    auto module = definition.create({
        [this, id](const QString &output, const Packet &packet) { publish(id, output, packet); },
        [this, id](const QString &status) { setStatus(id, status); },
        [this, id](int channel, const QList<double> &values) { Q_EMIT samplesReceived(id, channel, values); },
        [this, id](const QByteArray &bytes) { if (isOpen(id)) Q_EMIT serialReceived(id, bytes); },
        [this, id](const QString &message) { fail(id, message); },
        [this, id](const QString &text) { Q_EMIT textReceived(id, text); },
        [this, id](const SpectrumFrame &frame) { Q_EMIT spectrumReceived(id, frame); },
        [this, id](const QImage &image) { Q_EMIT imageReceived(id, image); },
        [this, id](const QString &output) { resetOutputs(id, output); },
        [this, id](const QString &path) { Q_EMIT recordingFileSourceChanged(id, path); },
        [this, id](const QString &path) { Q_EMIT recordingFileDestinationChanged(id, path); },
    });
    setStatus(id, definition.manualOpen ? definition.closedStatus : QString("等待输入"));
    module->setParameters(node.parameters);
    modules.emplace(id, Entry{std::move(module), definition.manualOpen, !definition.manualOpen, definition.closedStatus});
}

void GraphRunner::reset()
{
    // Closing a device can clear outputs. Never propagate those into a closing graph.
    routes.clear();
    pending.clear();
    for (auto &entry : modules) {
        entry.second.active = false;
        entry.second.module->close();
    }
    modules.clear();
    connections.clear();
    fileWriters.clear();
    statuses.clear();
}

bool GraphRunner::open(const QUuid &id, QString &error)
{
    const auto found = modules.find(id);
    if (found == modules.end() || !found->second.manualOpen)
        return false;
    Entry &entry = found->second;
    if (entry.closing) {
        error = "设备正在关闭，请稍后再试。";
        return false;
    }
    if (entry.active)
        return true;
    if (!entry.module->open(error)) {
        setStatus(id, error);
        return false;
    }
    entry.active = true;
    entry.session = ++nextSession;
    resetOutputs(id);

    // Persistent input values are replayed when the device opens.
    for (const Connection &connection : std::as_const(connections)) {
        if (connection.to.node != id)
            continue;
        const auto source = modules.find(connection.from.node);
        if (source == modules.end() || !source->second.active || source->second.closing)
            continue;
        const auto packet = source->second.module->currentOutput(connection.from.port);
        if (packet && (std::holds_alternative<QColor>(*packet) || std::holds_alternative<FileReference>(*packet)))
            pending.enqueue({connection.to, *packet});
    }
    deliverPending();
    return true;
}

void GraphRunner::close(const QUuid &id)
{
    const auto found = modules.find(id);
    if (found == modules.end() || !found->second.manualOpen)
        return;
    Entry &entry = found->second;
    entry.active = false;
    entry.closing = false;
    entry.module->close();
    resetOutputs(id);
    setStatus(id, entry.closedStatus);
}

bool GraphRunner::isOpen(const QUuid &id) const
{
    const auto found = modules.find(id);
    return found != modules.end() && found->second.manualOpen && found->second.active && !found->second.closing;
}

void GraphRunner::updateParameters(const Node &node)
{
    const auto found = modules.find(node.id);
    if (found != modules.end())
        found->second.module->setParameters(node.parameters);
    const auto writer = fileWriters.constFind(node.id);
    if (writer != fileWriters.cend())
        updateFileDestination(writer.value(), true);
}

void GraphRunner::updateFileDestination(const Connection &edge, bool connected)
{
    const auto writer = modules.find(edge.from.node);
    if (writer == modules.end())
        return;
    const auto file = modules.find(edge.to.node);
    const auto reference = connected && file != modules.end()
        ? file->second.module->fileReference() : std::nullopt;
    writer->second.module->setFileDestination(edge.from.port, reference);
}

void GraphRunner::republishOutputs(const QUuid &id)
{
    const auto entry = modules.find(id);
    if (entry == modules.end() || !entry->second.active || entry->second.closing)
        return;
    const auto range = routes.equal_range(id);
    for (auto route = range.first; route != range.second; ++route) {
        if (const auto packet = entry->second.module->currentOutput(route->from.port))
            pending.enqueue({route->to, *packet});
    }
    deliverPending();
}

bool GraphRunner::applyParameters(const QUuid &id, QString &error)
{
    if (!isOpen(id)) {
        error = "连接设备后即可应用设置。";
        return false;
    }
    return modules.at(id).module->applyParameters(error);
}

bool GraphRunner::hasWaveformReceivers(const QUuid &id) const
{
    const auto range = routes.equal_range(id);
    for (auto route = range.first; route != range.second; ++route) {
        if (route->from.port == waveformViewportPort || channelPortIndex(route->from.port) >= 0)
            return true;
    }
    return false;
}

void GraphRunner::publishWaveform(const QUuid &id, const WaveformPacket &packet)
{
    // Reuse the connected port IDs and build each channel view only once per frame.
    bool bundled = false;
    std::array<QString, maxScopeChannels> outputs;
    const auto range = routes.equal_range(id);
    for (auto route = range.first; route != range.second; ++route) {
        if (route->from.port == waveformViewportPort)
            bundled = true;
        else if (const int channel = channelPortIndex(route->from.port); channel >= 0)
            outputs[channel] = route->from.port;
    }
    if (bundled)
        publish(id, waveformViewportPort, packet);
    for (int channel = 0; channel < maxScopeChannels; ++channel) {
        if (!outputs[channel].isEmpty())
            publish(id, outputs[channel], packet ? packet->singleChannel(channel) : WaveformPacket{});
    }
}

bool GraphRunner::sendManual(const QUuid &id, const QString &text, QString &error)
{
    if (!isOpen(id)) {
        error = "打开此模块的串口后即可发送。";
        return false;
    }
    return modules.at(id).module->sendManual(text, error);
}

bool GraphRunner::triggerControl(const QUuid &id, ControlCommand command)
{
    const auto entry = modules.find(id);
    if (entry == modules.end() || !entry->second.active || entry->second.closing || !entry->second.module->triggerControl(command))
        return false;
    Q_EMIT controlStateChanged(id, entry->second.module->controlState());
    return true;
}

void GraphRunner::activateControl(const QUuid &id, ControlAction action)
{
    const auto entry = modules.find(id);
    if (entry != modules.end()) {
        if (const auto command = controlCommandFor(action, entry->second.module->controlState()))
            triggerControl(id, *command);
    }
}

void GraphRunner::publish(const QUuid &id, const QString &output, const Packet &packet)
{
    const auto source = modules.find(id);
    if (source == modules.end() || !source->second.active || source->second.closing)
        return;
    const auto range = routes.equal_range(id);
    for (auto route = range.first; route != range.second; ++route) {
        if (route->from.port == output)
            pending.enqueue({route->to, packet});
    }
    deliverPending();
}

void GraphRunner::deliverPending()
{
    if (delivering)
        return;

    delivering = true;
    while (!pending.isEmpty()) {
        const Delivery delivery = pending.dequeue();
        const auto target = modules.find(delivery.target.node);
        if (target != modules.end() && target->second.active && !target->second.closing)
            target->second.module->receive(delivery.target.port, delivery.packet);
    }
    delivering = false;
}

void GraphRunner::resetInput(const Endpoint &target)
{
    const auto found = modules.find(target.node);
    if (found != modules.end())
        found->second.module->resetInput(target.port);
}

void GraphRunner::resetOutputs(const QUuid &source, const QString &output)
{
    const auto range = routes.equal_range(source);
    for (auto route = range.first; route != range.second; ++route) {
        if (output.isEmpty() || route->from.port == output)
            resetInput(route->to);
    }
}

void GraphRunner::setStatus(const QUuid &id, const QString &status)
{
    if (statuses.value(id) != status) {
        statuses.insert(id, status);
        Q_EMIT statusChanged(id, status);
    }
}

void GraphRunner::fail(const QUuid &id, const QString &message)
{
    if (!isOpen(id))
        return;
    Entry &entry = modules.at(id);
    entry.closing = true;
    // An error can arrive from inside QSerialPort's own signal handler.
    QTimer::singleShot(0, this, [this, id, message, session = entry.session] {
        const auto found = modules.find(id);
        if (found == modules.end() || !found->second.closing || found->second.session != session)
            return;
        found->second.active = false;
        found->second.closing = false;
        found->second.module->close();
        resetOutputs(id);
        setStatus(id, message);
        Q_EMIT failed(id, message);
    });
}
