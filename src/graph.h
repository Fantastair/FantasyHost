#pragma once

#include "modules.h"

#include <QMap>
#include <QPointF>
#include <QSizeF>
#include <QUuid>

struct Node {
    QUuid id;
    QString type;
    QPointF position;
    QJsonObject parameters;
    QSizeF customSize;
    bool positionLocked = false;

    bool operator==(const Node &other) const
    {
        return id == other.id && type == other.type && position == other.position
            && customSize == other.customSize && positionLocked == other.positionLocked && parameters == other.parameters;
    }
};

struct Endpoint {
    QUuid node;
    QString port;
    bool operator==(const Endpoint &other) const { return node == other.node && port == other.port; }
};

struct Connection {
    QUuid id;
    Endpoint from;
    Endpoint to;

    bool operator==(const Connection &other) const { return id == other.id && from == other.from && to == other.to; }
};

class Graph {
public:
    static constexpr double canvasLimit = 10000000;
    static constexpr double nodePositionLimit = canvasLimit - 300;
    static constexpr double minScopeWidth = 268;
    static constexpr double minScopeHeight = 226;
    static constexpr double minTextPreviewHeight = 56;
    static constexpr double maxScopeSize = 4096;

    const QMap<QUuid, Node> &nodes() const { return nodes_; }
    const QMap<QUuid, Connection> &connections() const { return connections_; }
    bool operator==(const Graph &other) const { return nodes_ == other.nodes_ && connections_ == other.connections_; }
    const Node *node(const QUuid &id) const;
    bool hasWebApi() const;

    QUuid addNode(const QString &type, QPointF position);
    void moveNode(const QUuid &id, QPointF position);
    bool setPositionLocked(const QUuid &id, bool locked);
    bool resizeNode(const QUuid &id, QSizeF size);
    bool setParameter(const QUuid &id, const QString &name, const QJsonValue &value, QList<QUuid> *removed = nullptr);
    void removeNode(const QUuid &id);
    void removeConnection(const QUuid &id);

    QString connectionError(const Endpoint &from, const Endpoint &to, bool replaceInput) const;
    QUuid connect(const Endpoint &from, const Endpoint &to, QList<QUuid> *replaced, QString &error);
    bool usesFileSource(const Endpoint &output) const;

    bool save(const QString &path, QString &error) const;
    static bool load(const QString &path, Graph &graph, QString &error);
    static bool fromJson(const QByteArray &data, Graph &graph, QString &error);

    QByteArray selectionJson(const QList<QUuid> &ids) const;
    bool paste(const QByteArray &data, QPointF topLeft, QList<QUuid> *added, QString &error);
    bool insertGraph(const Graph &source, QPointF topLeft, QList<QUuid> *added, QString &error);

private:
    QByteArray toJson(const QList<QUuid> *selection) const;
    QString topologyError() const;
    bool conflictsWithInput(const Connection &existing, const Endpoint &from, const Endpoint &to) const;
    QMap<QUuid, Node> nodes_;
    QMap<QUuid, Connection> connections_;
};
