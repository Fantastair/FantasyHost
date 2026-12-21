#include "graph.h"
#include "filemodule.h"
#include "imageviewer.h"
#include "openmv.h"
#include "scope.h"
#include "textdisplay.h"
#include "webapi.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMultiHash>
#include <QRectF>
#include <QSaveFile>
#include <QSet>
#include <cmath>
#include <algorithm>

namespace {
QString uuidText(const QUuid &id) { return id.toString(QUuid::WithoutBraces); }

bool validPosition(QPointF position)
{
    return std::abs(position.x()) <= Graph::nodePositionLimit && std::abs(position.y()) <= Graph::nodePositionLimit;
}

bool fileDestination(const Node &target, const QString &port)
{
    return port == fileWritePort && target.type == fileModuleType;
}

// Dynamic definitions (notably text templates) may parse the entire parameter
// set to produce their ports. Resolve each side once per graph edit or load.
class PortLookup {
public:
    QString error(const Graph &graph, const Endpoint &from, const Endpoint &to);

private:
    using Ports = QHash<QString, PortDefinition>;
    QHash<QUuid, Ports> inputs, outputs;

    std::optional<PortDefinition> find(const Node *node, bool output, const QString &name)
    {
        if (!node)
            return std::nullopt;
        const auto &definition = *moduleDefinition(node->type);
        if (!(output ? definition.dynamicOutputs : definition.dynamicInputs))
            return portDefinition(definition, node->parameters, output, name);
        auto &cache = output ? outputs : inputs;
        auto it = cache.find(node->id);
        if (it == cache.end()) {
            it = cache.insert(node->id, Ports{});
            for (const auto &port : modulePorts(definition, node->parameters, output))
                it->insert(port.id, port);
        }
        const auto port = it->constFind(name);
        if (port == it->cend())
            return std::nullopt;
        return *port;
    }
};

QJsonObject endpointJson(const Endpoint &endpoint)
{
    return {{"node", uuidText(endpoint.node)}, {"port", endpoint.port}};
}

Endpoint readEndpoint(const QJsonValue &value)
{
    const QJsonObject object = value.toObject();
    return {QUuid(object.value("node").toString()), object.value("port").toString()};
}

void normalizeParameters(const ModuleDefinition &definition, QJsonObject &parameters)
{
    if (definition.scope && parameters.value("triggerChannel").toInt() > scopeChannels(parameters))
        parameters.insert("triggerChannel", scopeChannels(parameters));
}

bool validNodeSize(QSizeF size, const ModuleDefinition &definition)
{
    const double minimumHeight = definition.displaysPlainText ? Graph::minTextPreviewHeight : Graph::minScopeHeight;
    return size.width() >= Graph::minScopeWidth && size.width() <= Graph::maxScopeSize
        && size.height() >= minimumHeight && size.height() <= Graph::maxScopeSize;
}

QPointF migratedViewerPosition(const Graph &graph, const Node &camera, QSizeF size)
{
    constexpr double distance = 280;
    const double x = camera.position.x() + distance <= Graph::nodePositionLimit
        ? camera.position.x() + distance : camera.position.x() - size.width() - 46;
    const double yStep = (size.height() + 32) * (camera.position.y() > 0 ? -1 : 1);
    QPointF position(x, camera.position.y());
    while (std::abs(position.y()) <= Graph::nodePositionLimit) {
        const QRectF candidate = QRectF(position, size).adjusted(-12, -12, 12, 12);
        const bool overlaps = std::any_of(graph.nodes().cbegin(), graph.nodes().cend(), [&](const Node &node) {
            const QSizeF footprint = node.customSize.isValid() ? node.customSize : QSizeF(488, 353);
            return node.id != camera.id && candidate.intersects(QRectF(node.position, footprint));
        });
        if (!overlaps)
            return position;
        position.ry() += yStep;
    }
    return {x, camera.position.y()};
}
}

const Node *Graph::node(const QUuid &id) const
{
    const auto found = nodes_.constFind(id);
    return found == nodes_.cend() ? nullptr : &found.value();
}

bool Graph::hasWebApi() const
{
    return std::any_of(nodes_.cbegin(), nodes_.cend(), [](const Node &node) { return node.type == webApiType; });
}

QUuid Graph::addNode(const QString &type, QPointF position)
{
    const ModuleDefinition *definition = moduleDefinition(type);
    if (!definition || !validPosition(position) || (type == webApiType && hasWebApi()))
        return {};
    const QUuid id = QUuid::createUuid();
    nodes_.insert(id, Node{id, type, position, moduleDefaultParameters(*definition), {}});
    return id;
}

void Graph::moveNode(const QUuid &id, QPointF position)
{
    const auto found = nodes_.find(id);
    if (found != nodes_.end() && !found->positionLocked && validPosition(position))
        found->position = position;
}

bool Graph::setPositionLocked(const QUuid &id, bool locked)
{
    const auto found = nodes_.find(id);
    if (found == nodes_.end() || found->positionLocked == locked)
        return false;
    found->positionLocked = locked;
    return true;
}

bool Graph::resizeNode(const QUuid &id, QSizeF size)
{
    const auto found = nodes_.find(id);
    if (found == nodes_.end() || found->customSize == size)
        return false;
    const auto *definition = moduleDefinition(found->type);
    if (!definition->resizable() || !validNodeSize(size, *definition))
        return false;
    found->customSize = size;
    return true;
}

bool Graph::setParameter(const QUuid &id, const QString &name, const QJsonValue &value, QList<QUuid> *removed)
{
    const auto found = nodes_.find(id);
    if (found == nodes_.end())
        return false;
    const ModuleDefinition &definition = *moduleDefinition(found->type);
    const auto *parameter = parameterDefinition(definition, name);
    if (!parameter || !acceptsParameter(*parameter, value) || found->parameters.value(name) == value)
        return false;
    found->parameters.insert(name, value);
    normalizeParameters(definition, found->parameters);
    if (parameter->affectsPorts) {
        PortLookup lookup;
        QList<QUuid> invalid;
        for (const Connection &edge : std::as_const(connections_)) {
            // A dynamic port can keep its ID while changing type (e.g. filter CH1).
            if ((edge.to.node == id || edge.from.node == id) && !lookup.error(*this, edge.from, edge.to).isEmpty())
                invalid.append(edge.id);
        }
        for (const QUuid &edge : std::as_const(invalid))
            connections_.remove(edge);
        if (removed)
            removed->append(invalid);
    }
    return true;
}

void Graph::removeNode(const QUuid &id)
{
    QList<QUuid> incident;
    for (const Connection &edge : std::as_const(connections_)) {
        if (edge.from.node == id || edge.to.node == id)
            incident.append(edge.id);
    }
    nodes_.remove(id);
    for (const QUuid &edge : std::as_const(incident))
        connections_.remove(edge);
}

void Graph::removeConnection(const QUuid &id) { connections_.remove(id); }

bool Graph::usesFileSource(const Endpoint &output) const
{
    const Node *source = node(output.node);
    return source && source->type == fileModuleType && output.port == fileReadPort;
}

bool Graph::conflictsWithInput(const Connection &existing, const Endpoint &from, const Endpoint &to) const
{
    if (existing.to.node != to.node)
        return false;
    return existing.to.port == to.port
        || (moduleDefinition(node(to.node)->type)->recordsWaveform && (usesFileSource(existing.from) || usesFileSource(from)));
}

QString PortLookup::error(const Graph &graph, const Endpoint &from, const Endpoint &to)
{
    const Node *target = graph.node(to.node);
    const auto output = find(graph.node(from.node), true, from.port);
    const auto input = find(target, false, to.port);
    if (!output || !input)
        return "请连接一个输出端口和一个输入端口。";
    const bool scalarInput = input->type == DataType::Any
        && (output->type == DataType::Bytes || output->type == DataType::Number || output->type == DataType::Color);
    const bool singleToBundle = input->type == DataType::Waveform && output->type == DataType::WaveformChannel;
    const bool imageInput = input->type == DataType::ImageOrBytes && (output->type == DataType::Image || output->type == DataType::Bytes);
    const bool fileInput = input->acceptsFile && output->type == DataType::FileRead;
    const bool switchInput = input->type == DataType::Switch
        && (output->type == DataType::Number || output->type == DataType::Bytes || output->type == DataType::Control);
    const bool colorInput = input->type == DataType::Color
        && (output->type == DataType::Number || output->type == DataType::Bytes || output->type == DataType::Control);
    if (output->type != input->type && !scalarInput && !singleToBundle && !imageInput && !fileInput && !switchInput && !colorInput) {
        if (input->type == DataType::FileWrite || output->type == DataType::FileWrite
            || input->type == DataType::FileRead || output->type == DataType::FileRead)
            return "请选择对应的文件路径端口。";
        if (input->type == DataType::Switch)
            return "开关输入接受数值、开关字节或启停控制信号。";
        if (input->type == DataType::Color)
            return "RGB 输入接受颜色、RGB 数值或字节，以及启停控制信号。";
        if (input->type == DataType::Control || output->type == DataType::Control)
            return "控制信号需要连接控制输出与控制输入。";
        if (input->type == DataType::Waveform)
            return "该输入只接受「视口波形」：请接到波形记录器的视口波形输出或前一个滤波器的输出。";
        if (output->type == DataType::Waveform)
            return "「视口波形」只能接到频谱分析仪的波形输入，或下一个滤波器。";
        if (input->type == DataType::ImageOrBytes)
            return "图像查看器接受图像帧、图片数据或文件绑定。";
        return "端口的数据类型不匹配。";
    }
    if (from.node == to.node)
        return "端口必须属于不同的模块。";
    if (output->type == DataType::FileWrite && !fileDestination(*target, to.port))
        return "请把写入模块连接到文件模块的「写入」端口。";
    return {};
}

QString Graph::connectionError(const Endpoint &from, const Endpoint &to, bool replaceInput) const
{
    if (const auto problem = PortLookup{}.error(*this, from, to); !problem.isEmpty())
        return problem;
    const Node &target = *node(to.node);
    const bool writer = fileDestination(target, to.port);
    bool hasIncoming = false;
    bool hasOutgoing = false;
    for (const Connection &connection : connections_) {
        if (conflictsWithInput(connection, from, to)) {
            if (connection.to == to && connection.from == from)
                return "这两个端口已经相连。";
            if (!replaceInput)
                return connection.to == to ? "每个输入端口只能连接一个输出。" : "波形记录器只能连接一种输入来源。";
            continue;
        }
        if (writer && connection.from == from)
            return "每个文件写入输出只能绑定一个目标。";
        hasIncoming |= connection.to.node == from.node;
        hasOutgoing |= connection.from.node == to.node;
    }
    // The usual source-to-sink drag cannot close a loop. Avoid building a
    // reachability index on every mouse move in that case.
    if (!hasIncoming || !hasOutgoing || writer || target.type == webApiType)
        return {};

    QMultiHash<QUuid, QUuid> downstream;
    for (const Connection &connection : connections_) {
        const Node &otherTarget = *node(connection.to.node);
        // A file target binding and an API snapshot both terminate downstream delivery.
        if (otherTarget.type == webApiType || fileDestination(otherTarget, connection.to.port))
            continue;
        downstream.insert(connection.from.node, connection.to.node);
    }

    QList<QUuid> pending{to.node};
    QSet<QUuid> visited{to.node};
    while (!pending.isEmpty()) {
        const QUuid current = pending.takeLast();
        if (current == from.node)
            return "这条连接会形成反馈环路。";
        const auto range = downstream.equal_range(current);
        for (auto next = range.first; next != range.second; ++next) {
            if (!visited.contains(*next)) {
                visited.insert(*next);
                pending.append(*next);
            }
        }
    }
    return {};
}

QString Graph::topologyError() const
{
    // During a load, validate the complete topology once, independent of file order.
    PortLookup lookup;
    QSet<std::pair<QUuid, QString>> inputs, writers;
    QHash<QUuid, bool> recorderFileInputs;
    QMultiHash<QUuid, QUuid> downstream;
    QHash<QUuid, qsizetype> indegree;
    for (const Connection &edge : connections_) {
        if (const auto problem = lookup.error(*this, edge.from, edge.to); !problem.isEmpty())
            return problem;
        const auto input = std::make_pair(edge.to.node, edge.to.port);
        if (inputs.contains(input))
            return "每个输入端口只能连接一个输出。";
        inputs.insert(input);
        const Node &target = *node(edge.to.node);
        if (moduleDefinition(target.type)->recordsWaveform) {
            const auto previous = recorderFileInputs.constFind(target.id);
            const bool file = usesFileSource(edge.from);
            if (previous != recorderFileInputs.cend() && (*previous || file))
                return "波形记录器只能连接一种输入来源。";
            recorderFileInputs.insert(target.id, file);
        }
        if (fileDestination(target, edge.to.port)) {
            const auto output = std::make_pair(edge.from.node, edge.from.port);
            if (writers.contains(output))
                return "每个文件写入输出只能绑定一个目标。";
            writers.insert(output);
        } else if (target.type != webApiType) {
            downstream.insert(edge.from.node, edge.to.node);
            ++indegree[edge.to.node];
        }
    }

    QList<QUuid> ready;
    for (const Node &node : nodes_) {
        if (!indegree.contains(node.id))
            ready.append(node.id);
    }
    qsizetype visited = 0;
    while (!ready.isEmpty()) {
        const auto range = downstream.equal_range(ready.takeLast());
        ++visited;
        for (auto next = range.first; next != range.second; ++next) {
            if (--indegree[*next] == 0)
                ready.append(*next);
        }
    }
    return visited == nodes_.size() ? QString() : QStringLiteral("这条连接会形成反馈环路。");
}

QUuid Graph::connect(const Endpoint &from, const Endpoint &to, QList<QUuid> *replaced, QString &error)
{
    error = connectionError(from, to, replaced != nullptr);
    if (!error.isEmpty())
        return {};

    // A caller may have taken the endpoint directly from the connection being replaced.
    const Connection edge{QUuid::createUuid(), from, to};
    if (replaced) {
        replaced->clear();
        for (auto it = connections_.begin(); it != connections_.end();) {
            if (conflictsWithInput(it.value(), edge.from, edge.to)) {
                replaced->append(it.key());
                it = connections_.erase(it);
            } else {
                ++it;
            }
        }
    }
    connections_.insert(edge.id, edge);
    return edge.id;
}

QByteArray Graph::toJson(const QList<QUuid> *selection) const
{
    QJsonArray nodes;
    const auto appendNode = [&](const Node &node) {
        QJsonObject entry{{"id", uuidText(node.id)}, {"type", node.type},
                          {"x", node.position.x()}, {"y", node.position.y()}, {"parameters", node.parameters}};
        if (node.customSize.isValid())
            entry.insert("size", QJsonObject{{"width", node.customSize.width()}, {"height", node.customSize.height()}});
        if (node.positionLocked)
            entry.insert("positionLocked", true);
        nodes.append(entry);
    };
    QSet<QUuid> seen;
    if (selection) {
        for (const QUuid &id : *selection) {
            if (const Node *item = node(id); item && !seen.contains(id)) {
                seen.insert(id);
                appendNode(*item);
            }
        }
    } else {
        for (const Node &item : nodes_)
            appendNode(item);
    }
    QJsonArray connections;
    for (const Connection &edge : connections_) {
        if (selection && !(seen.contains(edge.from.node) && seen.contains(edge.to.node)))
            continue;
        connections.append(QJsonObject{{"id", uuidText(edge.id)}, {"from", endpointJson(edge.from)},
                                       {"to", endpointJson(edge.to)}});
    }
    const QJsonDocument document(QJsonObject{{"format", "FantasyHost"}, {"version", 1},
                                             {"nodes", nodes}, {"connections", connections}});
    return document.toJson(QJsonDocument::Compact);
}

bool Graph::save(const QString &path, QString &error) const
{
    const QByteArray data = toJson(nullptr);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        error = file.errorString();
        return false;
    }
    return true;
}

bool Graph::load(const QString &path, Graph &graph, QString &error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        error = file.errorString();
        return false;
    }
    const QByteArray data = file.readAll();
    if (file.error() != QFile::NoError) {
        error = file.errorString();
        return false;
    }
    return fromJson(data, graph, error);
}

bool Graph::fromJson(const QByteArray &data, Graph &graph, QString &error)
{
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(data, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        error = QString("工程文件 JSON 无法解析：%1").arg(parseError.errorString());
        return false;
    }
    const QJsonObject root = document.object();
    if (root.value("format") != QJsonValue("FantasyHost") || root.value("version") != QJsonValue(1)
        || !root.value("nodes").isArray() || !root.value("connections").isArray()) {
        error = "无法识别工程格式或版本。";
        return false;
    }

    Graph candidate;
    QMap<QUuid, QSizeF> legacyCameraPreviews;
    QSet<QUuid> legacyRgbTargets;
    QSet<QUuid> legacyFiles;
    const QJsonArray edges = root.value("connections").toArray();
    for (const QJsonValue &entry : edges) {
        const Endpoint target = readEndpoint(entry.toObject().value("to"));
        if (openMvLegacyRgbIndex(target.port) >= 0)
            legacyRgbTargets.insert(target.node);
    }
    for (const QJsonValue &entry : root.value("nodes").toArray()) {
        const QJsonObject object = entry.toObject();
        const QUuid id(object.value("id").toString());
        const QString type = object.value("type").toString();
        const ModuleDefinition *definition = moduleDefinition(type);
        if (!definition) {
            error = QString("工程包含未知模块类型：%1").arg(type);
            return false;
        }
        if (type == webApiType && candidate.hasWebApi()) {
            error = "每个工程只能包含一个 Web API 模块。";
            return false;
        }
        const QJsonValue x = object.value("x");
        const QJsonValue y = object.value("y");
        if (id.isNull() || candidate.nodes_.contains(id) || !x.isDouble() || !y.isDouble()
            || !validPosition({x.toDouble(), y.toDouble()})
            || !object.value("parameters").isObject()) {
            error = QString("模块 %1 的标识、坐标或参数格式无效。").arg(definition->name);
            return false;
        }
        QJsonObject parameters = moduleDefaultParameters(*definition);
        QJsonObject values = object.value("parameters").toObject();
        if (type == fileModuleType)
            values.remove("access");
        if (type == fileModuleType && (values.contains("fileMode") || values.contains("writeMode"))) {
            const QJsonValue mode = values.take("fileMode");
            const QJsonValue writeMode = values.take("writeMode");
            if ((!mode.isUndefined() && mode != "read" && mode != "write")
                || (!writeMode.isUndefined() && writeMode != "append" && writeMode != "truncate")) {
                error = "工程包含无效的文件模式。";
                return false;
            }
            legacyFiles.insert(id);
        }
        const bool camera = type == openMvType;
        if (camera && !migrateOpenMvRgbSettings(values, legacyRgbTargets.contains(id))) {
            error = "工程包含无效的 OpenMV RGB 灯参数。";
            return false;
        }
        const QJsonValue oldFrameMode = values.value(openMvFrameMode);
        const bool legacyPreview = camera && (oldFrameMode.isUndefined() || oldFrameMode == "both" || oldFrameMode == "preview");
        if (legacyPreview || (camera && oldFrameMode == "output"))
            values.insert(openMvFrameMode, "on");
        for (auto it = values.constBegin(); it != values.constEnd(); ++it) {
            const auto *parameter = parameterDefinition(*definition, it.key());
            if (!parameter || !acceptsParameter(*parameter, it.value())) {
                error = QString("模块 %1 的参数 %2 无效。").arg(definition->name, it.key());
                return false;
            }
            parameters.insert(it.key(), it.value());
        }
        normalizeParameters(*definition, parameters);
        const QJsonValue positionLocked = object.value("positionLocked");
        if (!positionLocked.isUndefined() && !positionLocked.isBool()) {
            error = QString("模块 %1 的位置固定状态无效。").arg(definition->name);
            return false;
        }
        QSizeF size;
        const QJsonValue layoutSize = object.value("size");
        if (!layoutSize.isUndefined()) {
            const QJsonObject dimensions = layoutSize.toObject();
            size = {dimensions.value("width").toDouble(), dimensions.value("height").toDouble()};
            if ((!definition->resizable() && !camera) || !validNodeSize(size, *definition)) {
                error = QString("模块 %1 的画布尺寸无效。").arg(definition->name);
                return false;
            }
        }
        if (legacyPreview)
            legacyCameraPreviews.insert(id, size);
        candidate.nodes_.insert(id, Node{id, type, {x.toDouble(), y.toDouble()}, parameters,
                                         camera ? QSizeF{} : size, positionLocked.toBool()});
    }

    QHash<QUuid, QString> legacyFileInputs;
    for (const QJsonValue &entry : edges) {
        const QJsonObject object = entry.toObject();
        const Endpoint to = readEndpoint(object.value("to"));
        const Node *target = candidate.node(to.node);
        if (to.port != "fileSource" || !target || !candidate.usesFileSource(readEndpoint(object.value("from"))))
            continue;
        if (target->type == imageViewerType)
            legacyFileInputs.insert(to.node, imagePort);
        else if (target->type == textDisplayType)
            legacyFileInputs.insert(to.node, textInputPort);
        else if (moduleDefinition(target->type)->recordsWaveform)
            legacyFileInputs.insert(to.node, channelPortId(0));
    }
    QSet<QUuid> edgeIds;
    for (const QJsonValue &entry : edges) {
        const QJsonObject object = entry.toObject();
        const QUuid id(object.value("id").toString());
        if (id.isNull() || edgeIds.contains(id)) {
            error = "工程包含无效或重复的连线标识。";
            return false;
        }
        edgeIds.insert(id);
        const Endpoint from = readEndpoint(object.value("from"));
        Endpoint to = readEndpoint(object.value("to"));
        if ((legacyFiles.contains(from.node) && from.port == "out")
            || (legacyFiles.contains(to.node) && to.port == "in"))
            continue;
        if (const auto migrated = legacyFileInputs.constFind(to.node); migrated != legacyFileInputs.cend()) {
            if (to.port == "fileSource" && candidate.usesFileSource(from))
                to.port = migrated.value();
            else if (!candidate.usesFileSource(from)
                     && (to.port == migrated.value() || moduleDefinition(candidate.node(to.node)->type)->recordsWaveform))
                continue;
        }
        candidate.connections_.insert(id, Connection{id, from, to});
    }
    error = candidate.topologyError();
    if (!error.isEmpty())
        return false;
    for (auto preview = legacyCameraPreviews.cbegin(); preview != legacyCameraPreviews.cend(); ++preview) {
        const QSizeF size = preview.value().isValid() ? preview.value() : imageViewerDefaultSize;
        const QUuid viewer = candidate.addNode(imageViewerType, migratedViewerPosition(candidate, *candidate.node(preview.key()), size));
        if (preview.value().isValid())
            candidate.resizeNode(viewer, size);
        if (candidate.connect({preview.key(), imagePort}, {viewer, imagePort}, nullptr, error).isNull())
            return false;
    }
    graph = std::move(candidate);
    return true;
}

QByteArray Graph::selectionJson(const QList<QUuid> &ids) const
{
    return toJson(&ids);
}

bool Graph::paste(const QByteArray &data, QPointF topLeft, QList<QUuid> *added, QString &error)
{
    Graph parsed;
    if (!fromJson(data, parsed, error))
        return false;
    return insertGraph(parsed, topLeft, added, error);
}

bool Graph::insertGraph(const Graph &source, QPointF topLeft, QList<QUuid> *added, QString &error)
{
    if (source.nodes().isEmpty()) {
        error = "没有可加入的模块。";
        return false;
    }
    if (source.hasWebApi() && hasWebApi()) {
        error = "当前工程已有 Web API 模块。";
        return false;
    }
    if (!std::isfinite(topLeft.x()) || !std::isfinite(topLeft.y())) {
        error = "目标位置无效。";
        return false;
    }
    // Keep implicitly shared snapshots so inserting a graph into itself also terminates.
    const auto sourceNodes = source.nodes();
    const auto sourceEdges = source.connections();
    QPointF origin = sourceNodes.first().position;
    QPointF end = origin;
    for (const Node &node : sourceNodes) {
        origin.setX(std::min(origin.x(), node.position.x()));
        origin.setY(std::min(origin.y(), node.position.y()));
        end.setX(std::max(end.x(), node.position.x()));
        end.setY(std::max(end.y(), node.position.y()));
    }
    // Clamp the group as a whole to preserve spacing near the canvas boundary.
    constexpr double limit = Graph::nodePositionLimit;
    const QPointF offset(std::clamp(topLeft.x() - origin.x(), -limit - origin.x(), limit - end.x()),
                         std::clamp(topLeft.y() - origin.y(), -limit - origin.y(), limit - end.y()));

    QHash<QUuid, QUuid> remap;
    remap.reserve(sourceNodes.size());
    QList<QUuid> insertedNodes;
    insertedNodes.reserve(sourceNodes.size());
    for (const Node &node : sourceNodes) {
        const QUuid id = QUuid::createUuid();
        remap.insert(node.id, id);
        Node copy = node;
        copy.id = id;
        copy.position = {std::clamp(node.position.x() + offset.x(), -limit, limit),
                         std::clamp(node.position.y() + offset.y(), -limit, limit)};
        nodes_.insert(id, copy);
        insertedNodes.append(id);
    }
    // Source edges are already validated. Remapping every node creates a disjoint graph.
    for (const Connection &edge : sourceEdges) {
        const Endpoint from{remap.value(edge.from.node), edge.from.port};
        const Endpoint to{remap.value(edge.to.node), edge.to.port};
        const QUuid id = QUuid::createUuid();
        connections_.insert(id, Connection{id, from, to});
    }
    if (added)
        *added = insertedNodes;
    return true;
}
