#include "webapi.h"

#include "webapicodec.h"

#include <httplib.h>

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMutex>
#include <QObject>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>
#include <thread>

namespace {
constexpr int defaultPort = 8765;
constexpr int maxQueuedInputs = 8;
constexpr size_t maxRequestBytes = 8 * 1024 * 1024;
const QString listPath = QStringLiteral("/api/v1/list");
const QRegularExpression routeNamePattern(QStringLiteral("\\A[A-Za-z0-9_-]+(?:/[A-Za-z0-9_-]+)*\\z"));

using Request = httplib::Request;
using Response = httplib::Response;
using HandlerResponse = httplib::Server::HandlerResponse;

void respond(Response &response, const QByteArray &body, const char *contentType, int status = 200)
{
    response.status = status;
    response.set_content(body.constData(), size_t(body.size()), contentType);
}

void respondJson(Response &response, const QJsonObject &body, int status = 200)
{
    respond(response, QJsonDocument(body).toJson(QJsonDocument::Compact), "application/json", status);
}

void respondError(Response &response, int status, const QString &code, const QString &message)
{
    respondJson(response, {{"error", code}, {"message", message}}, status);
}

bool matchesToken(const std::string &provided, const std::string &expected)
{
    if (provided.size() != expected.size())
        return false;
    unsigned char difference = 0;
    for (size_t i = 0; i < expected.size(); ++i)
        difference |= static_cast<unsigned char>(provided[i] ^ expected[i]);
    return difference == 0;
}

QList<PortDefinition> apiPorts(const QJsonObject &parameters, WebApiDirection direction)
{
    QList<PortDefinition> ports;
    for (const auto &route : apiRoutes(parameters.value(webApiRoutes))) {
        if (route.direction == direction)
            ports.append({route.portId(), route.name, webApiFormat(route.format)->portType});
    }
    return ports;
}
}

QString WebApiRoute::path() const
{
    return (direction == WebApiDirection::Input ? "/api/v1/in/" : "/api/v1/out/") + name;
}

QString WebApiRoute::portId() const
{
    const DataType type = webApiFormat(format)->portType;
    const QString category = type == DataType::Bytes ? "bytes" : type == DataType::Image ? "image" : format;
    return id + '.' + category;
}

QJsonObject WebApiRoute::toJson() const
{
    return {{"id", id}, {"name", name}, {"description", description}, {"format", format},
            {"direction", direction == WebApiDirection::Input ? "input" : "output"}};
}

QList<WebApiRoute> apiRoutes(const QJsonValue &value)
{
    QList<WebApiRoute> routes;
    for (const auto &entry : value.toArray()) {
        const auto row = entry.toObject();
        routes.append({row.value("id").toString(), row.value("name").toString(),
                       row.value("description").toString(), row.value("format").toString(),
                       row.value("direction") == "input" ? WebApiDirection::Input : WebApiDirection::Output});
    }
    return routes;
}

QString validateWebApiRoutes(const QJsonValue &value)
{
    if (!value.isArray() || value.toArray().size() > maxWebApiRoutes)
        return QString("最多可配置 %1 个 API 接口。").arg(maxWebApiRoutes);
    QSet<QString> ids;
    QSet<QString> paths;
    for (const auto &entry : value.toArray()) {
        const auto row = entry.toObject();
        const QString id = row.value("id").toString();
        const QString direction = row.value("direction").toString();
        const QString name = row.value("name").toString();
        if (QUuid(id).isNull() || QUuid(id).toString(QUuid::WithoutBraces) != id || ids.contains(id))
            return "接口标识无效或重复。";
        if (direction != "input" && direction != "output")
            return "请选择接口方向。";
        if (name.size() > 64 || !routeNamePattern.match(name).hasMatch())
            return "路径可使用英文字母、数字、下划线和连字符，多个段用 / 分隔，最多 64 个字符。";
        if (!webApiFormat(row.value("format").toString()))
            return "请选择有效的数据格式。";
        if (!row.value("description").isString() || row.value("description").toString().size() > 512)
            return "接口说明最多可填写 512 个字符。";
        const QString pathKey = direction + '/' + name;
        if (paths.contains(pathKey))
            return QString("同一方向的接口路径重复：%1").arg(name);
        ids.insert(id);
        paths.insert(pathKey);
    }
    return {};
}

ModuleDefinition webApiDefinition()
{
    ModuleDefinition definition;
    definition.id = webApiType;
    definition.name = "Web API";
    definition.description = "在同一个模块中配置 HTTP 输入和输出。接口方向以 API 调用方为准。";
    definition.parameters = {
        {webApiRoutes, "接口", ParameterKind::WebApiRoutes, QJsonArray{}, 0, 0, 0, true, true},
        {webApiListenPort, "监听端口", ParameterKind::Number, defaultPort, 0, 65535},
    };
    definition.create = [](ModuleCallbacks callbacks) -> std::unique_ptr<Module> {
        return std::make_unique<WebApiModule>(std::move(callbacks));
    };
    definition.dynamicInputs = [](const QJsonObject &parameters) { return apiPorts(parameters, WebApiDirection::Output); };
    definition.dynamicOutputs = [](const QJsonObject &parameters) { return apiPorts(parameters, WebApiDirection::Input); };
    return definition;
}

struct WebApiModule::State {
    struct Snapshot {
        Packet packet;
        QString updatedAt;
    };

    // Requests copy descriptors and snapshots under the lock, then do encoding off the graph thread.
    QMutex mutex;
    QList<WebApiRoute> routes;
    QHash<QString, Snapshot> snapshots;
    int pendingInputs = 0;
    QObject deliveryContext;

    // Address, token and generation belong to the graph thread.
    QString address;
    QString accessToken;
    quint64 generation = 0;
    std::unique_ptr<httplib::Server> server;
    std::thread listener;

    std::optional<WebApiRoute> routeFor(const QString &path) const
    {
        for (const auto &route : routes) {
            if (route.path() == path)
                return route;
        }
        return std::nullopt;
    }

    QJsonObject catalog()
    {
        QMutexLocker lock(&mutex);
        QJsonArray inputs;
        QJsonArray outputs;
        for (const auto &route : std::as_const(routes)) {
            const auto &format = *webApiFormat(route.format);
            const bool input = route.direction == WebApiDirection::Input;
            QJsonObject entry{{"name", route.name}, {"path", route.path()}, {"description", route.description},
                              {"format", format.id}, {"mediaType", QString::fromLatin1(format.mediaType)},
                              {"method", input ? "POST" : "GET"}};
            const auto schema = webApiSchema(format);
            if (!schema.isEmpty())
                entry.insert("schema", schema);
            if (input) {
                inputs.append(entry);
            } else {
                const auto found = snapshots.constFind(route.portId());
                entry.insert("delivery", "latest");
                entry.insert("available", found != snapshots.cend());
                if (found != snapshots.cend())
                    entry.insert("updatedAt", found->updatedAt);
                if (format.portType == DataType::Waveform || format.portType == DataType::WaveformChannel)
                    entry.insert("maxPoints", QJsonObject{{"query", "max_points"}, {"default", 1024},
                                                         {"minimum", 1}, {"maximum", maxWebApiWaveformPoints}});
                outputs.append(entry);
            }
        }
        return {{"inputs", inputs}, {"outputs", outputs}};
    }

    void read(const Request &request, Response &response)
    {
        std::optional<WebApiRoute> route;
        std::optional<Snapshot> snapshot;
        {
            QMutexLocker lock(&mutex);
            route = routeFor(QString::fromStdString(request.path));
            if (route) {
                const auto found = snapshots.constFind(route->portId());
                if (found != snapshots.cend())
                    snapshot = *found;
            }
        }
        if (!route)
            return respondError(response, 404, "unknown_endpoint", "未配置此输出接口。");
        if (!snapshot)
            return respondError(response, 409, "no_data", "此接口尚未收到数据。");
        const auto &format = *webApiFormat(route->format);
        int maxPoints = 1024;
        if (request.has_param("max_points")
            && (format.portType == DataType::Waveform || format.portType == DataType::WaveformChannel)) {
            bool valid = false;
            maxPoints = QString::fromStdString(request.get_param_value("max_points")).toInt(&valid);
            if (!valid || request.get_param_value_count("max_points") != 1
                || maxPoints < 1 || maxPoints > maxWebApiWaveformPoints)
                return respondError(response, 400, "invalid_limit",
                                    QString("max_points 须为 1–%1 之间的整数。").arg(maxWebApiWaveformPoints));
        }
        const auto body = encodeWebApiPacket(format, snapshot->packet, maxPoints);
        if (!body)
            return respondError(response, 422, "invalid_snapshot", "当前数据与接口格式不符。");
        response.set_header("X-FantasyHost-Updated-At", snapshot->updatedAt.toStdString());
        respond(response, *body, format.kind == WebApiFormatKind::Text ? "text/plain; charset=utf-8" : format.mediaType);
    }

    void write(const Request &request, Response &response, WebApiModule &module, quint64 session)
    {
        const auto route = [&] {
            QMutexLocker lock(&mutex);
            return routeFor(QString::fromStdString(request.path));
        }();
        if (!route)
            return respondError(response, 404, "unknown_endpoint", "未配置此输入接口。");
        const auto &format = *webApiFormat(route->format);
        auto contentType = QByteArray::fromStdString(request.get_header_value("Content-Type"));
        const auto separator = contentType.indexOf(';');
        if (separator >= 0)
            contentType.truncate(separator);
        if (request.get_header_value_count("Content-Type") != 1
            || contentType.trimmed().toLower() != format.mediaType)
            return respondError(response, 415, "unsupported_media_type",
                                QString("请求的 Content-Type 须为 %1。").arg(QString::fromLatin1(format.mediaType)));
        QString error;
        const QByteArray body(request.body.data(), qsizetype(request.body.size()));
        auto packet = decodeWebApiPacket(format, body, error);
        if (!packet)
            return respondError(response, 400, "invalid_payload", error);
        {
            QMutexLocker lock(&mutex);
            if (pendingInputs >= maxQueuedInputs)
                return respondError(response, 429, "input_queue_full", "输入队列已满，请稍后重试。");
            ++pendingInputs;
        }
        // The handler never waits for the graph thread. Stopping can safely join the listener there.
        QMetaObject::invokeMethod(&deliveryContext, [this, &module, route = *route, packet = std::move(*packet), session] {
            {
                QMutexLocker lock(&mutex);
                --pendingInputs;
                const auto current = routeFor(route.path());
                if (generation != session || !current || current->id != route.id || current->format != route.format)
                    return;
            }
            module.io.publish(route.portId(), packet);
        }, Qt::QueuedConnection);
        respondJson(response, {{"accepted", true}}, 202);
    }
};

WebApiModule::WebApiModule(ModuleCallbacks callbacks)
    : Module(std::move(callbacks)), state(std::make_unique<State>())
{
}

WebApiModule::~WebApiModule()
{
    close();
}

bool WebApiModule::start(QString &error)
{
    if (state->server)
        return true;
    auto server = std::make_unique<httplib::Server>();
    server->new_task_queue = [] { return new httplib::ThreadPool(2, 4, 32); };
#ifdef Q_OS_WIN
    server->set_socket_options([](auto socket) { httplib::set_socket_opt(socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1); });
#endif
    server->set_payload_max_length(maxRequestBytes);
    server->set_read_timeout(2, 0);
    server->set_write_timeout(2, 0);
    server->set_keep_alive_max_count(1);
    server->set_default_headers({{"Cache-Control", "no-store"}, {"X-Content-Type-Options", "nosniff"}});

    const int requestedPort = parameters.value(webApiListenPort).toInt(defaultPort);
    const int port = requestedPort == 0 ? server->bind_to_any_port("127.0.0.1")
        : (server->bind_to_port("127.0.0.1", requestedPort) ? requestedPort : -1);
    if (port <= 0) {
        error = QString("无法监听本地端口 %1，请检查端口占用或改用自动分配。").arg(requestedPort);
        return false;
    }
    const QString token = QUuid::createUuid().toString(QUuid::Id128) + QUuid::createUuid().toString(QUuid::Id128);
    const std::string host = "127.0.0.1:" + std::to_string(port);
    const std::string address = "http://" + host;
    server->set_pre_request_handler([host, address, port, bearer = token.toStdString()](const Request &req, Response &res) {
        const auto requestHost = req.get_header_value("Host");
        const auto origin = req.get_header_value("Origin");
        const bool localHost = requestHost == host || (port == 80 && requestHost == "127.0.0.1");
        const bool localOrigin = origin == address || (port == 80 && origin == "http://127.0.0.1");
        if (req.get_header_value_count("Host") != 1 || !localHost
            || (req.has_header("Origin") && (req.get_header_value_count("Origin") != 1 || !localOrigin))) {
            respondError(res, 403, "invalid_origin", "请使用模块显示的本地服务地址。");
            return HandlerResponse::Handled;
        }
        if (req.get_header_value_count("Authorization") != 1
            || !matchesToken(httplib::get_bearer_token_auth(req), bearer)) {
            res.set_header("WWW-Authenticate", "Bearer");
            respondError(res, 401, "unauthorized", "请提供当前服务的 Bearer 令牌。");
            return HandlerResponse::Handled;
        }
        return HandlerResponse::Unhandled;
    });
    const quint64 session = ++state->generation;
    server->Get(listPath.toStdString(), [this](const Request &, Response &res) { respondJson(res, state->catalog()); });
    server->Get(R"(/api/v1/out/.+)", [this](const Request &req, Response &res) { state->read(req, res); });
    server->Post(R"(/api/v1/in/.+)", [this, session](const Request &req, Response &res) { state->write(req, res, *this, session); });
    server->set_error_handler([](const Request &, Response &res) {
        if (res.body.empty()) {
            const int status = res.status;
            respondError(res, status, "http_error", QString("HTTP %1").arg(status));
        }
    });
    state->server = std::move(server);
    try {
        state->listener = std::thread([server = state->server.get()] { server->listen_after_bind(); });
    } catch (const std::system_error &) {
        close();
        error = "无法启动 Web API 监听线程。";
        return false;
    }
    state->server->wait_until_ready();
    if (!state->server->is_running()) {
        close();
        error = "Web API 无法开始监听请求。";
        return false;
    }
    state->address = QString::fromStdString(address);
    state->accessToken = token;
    io.report("Web API 正在监听 " + state->address);
    return true;
}

void WebApiModule::close()
{
    if (!state->server)
        return;
    ++state->generation;
    state->server->stop();
    if (state->listener.joinable())
        state->listener.join();
    state->server.reset();
    state->address.clear();
    state->accessToken.clear();
    io.report("Web API 已停止");
}

QString WebApiModule::baseUrl() const { return state->address; }
QString WebApiModule::token() const { return state->accessToken; }

void WebApiModule::receive(const QString &port, const Packet &packet)
{
    const auto *waveform = std::get_if<WaveformPacket>(&packet);
    const auto *image = std::get_if<QImage>(&packet);
    if ((waveform && !*waveform) || (image && image->isNull()))
        return resetInput(port);
    QMutexLocker lock(&state->mutex);
    state->snapshots.insert(port, {packet, QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)});
}

void WebApiModule::resetInput(const QString &port)
{
    QMutexLocker lock(&state->mutex);
    state->snapshots.remove(port);
}

void WebApiModule::parametersChanged(const QJsonObject &previous)
{
    if (previous.isEmpty())
        io.report("Web API 已停止");
    const auto value = parameters.value(webApiRoutes);
    if (value == previous.value(webApiRoutes))
        return;
    const auto routes = apiRoutes(value);
    QSet<QString> outputs;
    for (const auto &route : routes) {
        if (route.direction == WebApiDirection::Output)
            outputs.insert(route.portId());
    }
    QMutexLocker lock(&state->mutex);
    state->routes = routes;
    state->snapshots.removeIf([&](QHash<QString, State::Snapshot>::iterator entry) {
        return !outputs.contains(entry.key());
    });
}
