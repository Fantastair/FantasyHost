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
    if (!definition || (type == webApiType && hasWebApi()))
        return {};
    const QUuid id = QUuid::createUuid();
    nodes_.insert(id, Node{id, type, position, moduleDefaultParameters(*definition), {}});
    return id;
}

void Graph::moveNode(const QUuid &id, QPointF position)
{
    const auto found = nodes_.find(id);
    if (found != nodes_.end())
        found->position = position;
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
        QSet<QString> inputs;
        QSet<QString> outputs;
        for (const auto &port : modulePorts(definition, found->parameters, false))
            inputs.insert(port.id);
        for (const auto &port : modulePorts(definition, found->parameters, true))
            outputs.insert(port.id);
        for (auto edge = connections_.begin(); edge != connections_.end();) {
            const bool missingInput = edge->to.node == id && !inputs.contains(edge->to.port);
            const bool missingOutput = edge->from.node == id && !outputs.contains(edge->from.port);
            if (missingInput || missingOutput) {
                if (removed)
                    removed->append(edge.key());
                edge = connections_.erase(edge);
            } else {
                ++edge;
            }
        }
    }
    return true;
}

void Graph::removeNode(const QUuid &id)
{
    for (auto it = connections_.begin(); it != connections_.end();) {
        if (it->from.node == id || it->to.node == id)
            it = connections_.erase(it);
        else
            ++it;
    }
    nodes_.remove(id);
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

QString Graph::connectionError(const Endpoint &from, const Endpoint &to, bool replaceInput) const
{
    const Node *source = node(from.node);
    const Node *target = node(to.node);
    const auto output = source ? portDefinition(*moduleDefinition(source->type), source->parameters, true, from.port) : std::nullopt;
    const auto input = target ? portDefinition(*moduleDefinition(target->type), target->parameters, false, to.port) : std::nullopt;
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
    if (output->type == DataType::FileWrite && (target->type != fileModuleType || to.port != fileWritePort))
        return "请把写入模块连接到文件模块的「写入」端口。";

    QMultiHash<QUuid, QUuid> downstream;
    for (const Connection &connection : connections_) {
        if (conflictsWithInput(connection, from, to)) {
            if (connection.to == to && connection.from == from)
                return "这两个端口已经相连。";
            if (!replaceInput)
                return connection.to == to ? "每个输入端口只能连接一个输出。" : "波形记录器只能连接一种输入来源。";
            continue;
        }
        if (output->type == DataType::FileWrite && connection.from == from)
            return "每个文件写入输出只能绑定一个目标。";
        const QString &targetType = node(connection.to.node)->type;
        // A file target binding and an API snapshot both terminate downstream delivery.
        if (targetType == webApiType || (connection.to.port == fileWritePort && targetType == fileModuleType))
            continue;
        downstream.insert(connection.from.node, connection.to.node);
    }
    if (output->type == DataType::FileWrite || target->type == webApiType)
        return {};

    QList<QUuid> pending{to.node};
    QSet<QUuid> visited{to.node};
    while (!pending.isEmpty()) {
        const QUuid current = pending.takeLast();
        if (current == from.node)
            return "这条连接会形成反馈环路。";
        for (const QUuid &next : downstream.values(current)) {
            if (!visited.contains(next)) {
                visited.insert(next);
                pending.append(next);
            }
        }
    }
    return {};
}

QUuid Graph::connect(const Endpoint &from, const Endpoint &to, QList<QUuid> *replaced, QString &error)
{
    error = connectionError(from, to, replaced != nullptr);
    if (!error.isEmpty())
        return {};

    if (replaced) {
        replaced->clear();
        for (auto it = connections_.begin(); it != connections_.end();) {
            if (conflictsWithInput(it.value(), from, to)) {
                replaced->append(it.key());
                it = connections_.erase(it);
            } else {
                ++it;
            }
        }
    }
    const QUuid id = QUuid::createUuid();
    connections_.insert(id, Connection{id, from, to});
    return id;
}

bool Graph::save(const QString &path, QString &error) const
{
    QJsonArray nodes;
    for (const Node &node : nodes_) {
        QJsonObject entry{{"id", uuidText(node.id)}, {"type", node.type},
                          {"x", node.position.x()}, {"y", node.position.y()}, {"parameters", node.parameters}};
        if (node.customSize.isValid())
            entry.insert("size", QJsonObject{{"width", node.customSize.width()}, {"height", node.customSize.height()}});
        nodes.append(entry);
    }
    QJsonArray connections;
    for (const Connection &edge : connections_) {
        connections.append(QJsonObject{{"id", uuidText(edge.id)}, {"from", endpointJson(edge.from)},
                                       {"to", endpointJson(edge.to)}});
    }
    const QJsonDocument document(QJsonObject{{"format", "FantasyHost"}, {"version", 1},
                                             {"nodes", nodes}, {"connections", connections}});
    const QByteArray data = document.toJson();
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
            || std::abs(x.toDouble()) > nodePositionLimit || std::abs(y.toDouble()) > nodePositionLimit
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
        candidate.nodes_.insert(id, Node{id, type, {x.toDouble(), y.toDouble()}, parameters, camera ? QSizeF{} : size});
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
        error = candidate.connectionError(from, to, false);
        if (!error.isEmpty())
            return false;
        candidate.connections_.insert(id, Connection{id, from, to});
    }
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
    QList<QUuid> selected;
    QSet<QUuid> seen;
    for (const QUuid &id : ids) {
        if (nodes_.contains(id) && !seen.contains(id)) {
            seen.insert(id);
            selected.append(id);
        }
    }
    QJsonArray nodes;
    for (const QUuid &id : selected) {
        const Node &node = nodes_[id];
        QJsonObject entry{{"id", uuidText(node.id)}, {"type", node.type},
                          {"x", node.position.x()}, {"y", node.position.y()}, {"parameters", node.parameters}};
        if (node.customSize.isValid())
            entry.insert("size", QJsonObject{{"width", node.customSize.width()}, {"height", node.customSize.height()}});
        nodes.append(entry);
    }
    QJsonArray connections;
    for (const Connection &edge : connections_) {
        if (seen.contains(edge.from.node) && seen.contains(edge.to.node))
            connections.append(QJsonObject{{"id", uuidText(edge.id)}, {"from", endpointJson(edge.from)},
                                           {"to", endpointJson(edge.to)}});
    }
    const QJsonDocument document(QJsonObject{{"format", "FantasyHost"}, {"version", 1},
                                             {"nodes", nodes}, {"connections", connections}});
    return document.toJson();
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
    QPointF origin;
    bool first = true;
    for (const Node &node : source.nodes()) {
        if (first) {
            origin = node.position;
            first = false;
        } else {
            origin.setX(std::min(origin.x(), node.position.x()));
            origin.setY(std::min(origin.y(), node.position.y()));
        }
    }
    const QPointF offset = topLeft - origin;
    constexpr double limit = Graph::nodePositionLimit;

    QMap<QUuid, QUuid> remap;
    QList<QUuid> insertedNodes;
    QList<QUuid> insertedEdges;
    const auto rollback = [this, &insertedEdges, &insertedNodes] {
        for (const QUuid &id : insertedEdges)
            connections_.remove(id);
        for (const QUuid &id : insertedNodes)
            nodes_.remove(id);
    };
    for (const Node &node : source.nodes()) {
        const QUuid id = QUuid::createUuid();
        remap.insert(node.id, id);
        Node copy = node;
        copy.id = id;
        copy.position = {std::clamp(node.position.x() + offset.x(), -limit, limit),
                         std::clamp(node.position.y() + offset.y(), -limit, limit)};
        nodes_.insert(id, copy);
        insertedNodes.append(id);
    }
    for (const Connection &edge : source.connections()) {
        if (!remap.contains(edge.from.node) || !remap.contains(edge.to.node))
            continue;
        const Endpoint from{remap.value(edge.from.node), edge.from.port};
        const Endpoint to{remap.value(edge.to.node), edge.to.port};
        const QString problem = connectionError(from, to, false);
        if (!problem.isEmpty()) {
            error = problem;
            rollback();
            return false;
        }
        const QUuid id = QUuid::createUuid();
        connections_.insert(id, Connection{id, from, to});
        insertedEdges.append(id);
    }
    if (added)
        *added = insertedNodes;
    return true;
}
