#pragma once

#include "modules.h"

inline const QString webApiType = QStringLiteral("webapi");
inline const QString webApiRoutes = QStringLiteral("routes");
inline const QString webApiListenPort = QStringLiteral("listenPort");
inline constexpr int maxWebApiRoutes = 32;

enum class WebApiDirection { Input, Output };

struct WebApiRoute {
    QString id;
    QString name;
    QString description;
    QString format;
    WebApiDirection direction;

    QString path() const;
    QString portId() const;
    QJsonObject toJson() const;
};

QList<WebApiRoute> apiRoutes(const QJsonValue &value);
QString validateWebApiRoutes(const QJsonValue &value);
ModuleDefinition webApiDefinition();

class WebApiModule final : public Module {
public:
    explicit WebApiModule(ModuleCallbacks callbacks);
    ~WebApiModule() override;

    bool start(QString &error);
    void close() override;
    QString baseUrl() const;
    QString token() const;
    void receive(const QString &port, const Packet &packet) override;
    void resetInput(const QString &port) override;

private:
    void parametersChanged(const QJsonObject &previous) override;

    struct State;
    std::unique_ptr<State> state;
};
