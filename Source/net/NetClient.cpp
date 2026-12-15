#include "NetClient.h"
#include "NetErr.h"
#include "NetLog.h"
#include "gateway_client.pb.h"
#if _AX_TESTS
#    include "client_game.pb.h"
#endif
#include <chrono>
#include <algorithm>
#include <cstring>
#include <utility>
#include "yasio/ibstream.hpp"

namespace net
{

/// 客户端发了网关不接受的 cmd，比如直接发内部控制命令。
const int32_t GATEWAY_ERR_INVALID_CMD = 1;
/// msg_id 能找到目标服务类型，但当前没有可用的服务实例。
const int32_t GATEWAY_ERR_SERVICE_UNAVAILABLE = 2;
/// 这个消息需要先绑定服务实例，但当前 session 还没绑定。
const int32_t GATEWAY_ERR_SERVICE_NOT_BOUND = 3;
/// msg_id 没命中 gateway.toml 里的任何路由范围。
const int32_t GATEWAY_ERR_UNKNOWN_ROUTE = 4;
/// 客户端还没完成网关认证。
const int32_t GATEWAY_ERR_UNAUTHENTICATED = 5;

namespace
{
// 默认请求回调
void defaultCallback(bool, uint16_t, const std::string_view&) {}

#ifdef AX_PLATFORM_PC
uint64_t now()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
static uint64_t lastTime = now();
#endif
}  // namespace

NetClient::NetClient(int maxChannelCount)
    : m_port(0)
    , m_connectionId(-1)
    , m_state(ConnState::Disconnected)
    , m_destroying(false)
    , m_nextSerial(0)
    , m_connectCallback(nullptr)
    , m_disconnectCallback(nullptr)
    , m_statusChangeCallback(nullptr)
{
    m_transport = std::make_unique<YasioClient>(maxChannelCount);
    m_transport->setOnEvent(
        [this](int eventType, int id, const std::string_view& data) { this->handleEvent(eventType, id, data); });

    // 超时检测定时器（每 0.5 秒）
    ax::Director::getInstance()->getScheduler()->schedule([this](float dt) { this->checkTimeouts(dt); }, this, 0.5f,
                                                          false, "NetClient_timeout");
}

NetClient::~NetClient()
{
    m_destroying = true;
    ax::Director::getInstance()->getScheduler()->unschedule("NetClient_timeout", this);
    disconnect();
    m_transport = nullptr;
}

void NetClient::setHost(const std::string& host, int port)
{
    m_host = host;
    m_port = port;
}

void NetClient::connect(const ConnectCallback& callback)
{
#if _AX_TESTS
    NET_LOGE("NetClient: transport connections are disabled in engine tests");
    // 回调可能销毁客户端；独立副本保证调用期间的生命周期，返回前不再访问成员。
    const auto failureCallback = callback;
    if (failureCallback)
        failureCallback(false, "transport connections are disabled in engine tests"sv);
    return;
#endif

    if (m_state != ConnState::Disconnected)
    {
        NET_LOGI("already connected or connecting, ignoring connect() call");

        if (callback)
        {
            callback(false, "already connected or connecting"sv);
        }
        return;
    }

    NET_LOGI("connecting to {}:{}...", m_host, m_port);
    beginAttempt(m_transport->connect(m_host, m_port, yasio::YCK_TCP_CLIENT), callback);
}

void NetClient::beginAttempt(int id, const ConnectCallback& callback)
{
    invalidateSession();
    m_connectionId    = id;
    m_connectCallback = callback;
    m_state           = ConnState::Connecting;
    m_nextSerial      = 0;
}

void NetClient::invalidateSession()
{
    advanceSession();
    // 释放回调可能析构最后一个代理并重入 cancelByTarget，先让两张表都脱离客户端。
    [[maybe_unused]] auto retiredPending = std::exchange(m_pendingRequests, {});
    [[maybe_unused]] auto retiredFailures = std::exchange(m_readyFailures, {});
}

void NetClient::advanceSession()
{
    m_session = std::make_shared<const uint64_t>(sessionGeneration() + 1);
}

void NetClient::disconnect()
{
    NET_LOGI("disconnecting...");
    endConnection(false);
}

void NetClient::endConnection(bool lost)
{
    const int id = std::exchange(m_connectionId, -1);
    m_state = ConnState::Disconnected;
    m_connectCallback = nullptr;
    m_serviceStatuses.clear();
    advanceSession();
    const std::weak_ptr session = m_session;
    // 释放旧超时回调可能触发代理解绑，断线批次必须已可按目标取消。
    auto retiredFailures = std::exchange(m_readyFailures, std::exchange(m_pendingRequests, {}));

    std::vector<int32_t> ids;
    ids.reserve(m_readyFailures.size());
    for (const auto& entry : m_readyFailures)
        ids.push_back(entry.first);
    std::sort(ids.begin(), ids.end());
    if (!lost && id != -1)
        m_transport->disconnect(id);

    retiredFailures.clear();
    if (session.expired() || m_state != ConnState::Disconnected)
        return;
    dispatchFailures(ids, lost ? NET_ERR_CONNECTION_LOST : NET_ERR_DISCONNECTED);
    if (lost && !session.expired() && m_state == ConnState::Disconnected && !m_destroying && m_disconnectCallback)
    {
        auto callback = m_disconnectCallback;
        callback();
    }
}

void NetClient::dispatchFailures(const std::vector<int32_t>& ids, const std::string_view& error)
{
    // 批次顺序属于本次调用；尚未执行的项仍允许 cancel、detach 或换代撤销。
    const std::weak_ptr session = m_session;
    for (int32_t id : ids)
    {
        if (session.expired())
            return;
        auto request = m_readyFailures.extract(id);
        if (request)
        {
            auto& pending = request.mapped();
            pending.callback(false, 0, pending.reportNotSent && !pending.sent ? NET_ERR_NOT_SENT : error);
        }
    }
}

int32_t NetClient::request(uint16_t msgId,
                           const char* data,
                           size_t length,
                           const RequestCallback& callback,
                           void* target,
                           float timeout)
{
    return requestImpl(msgId, data, length, callback, target, timeout, false);
}

int32_t NetClient::requestImpl(uint16_t msgId,
                               const char* data,
                               size_t length,
                               const RequestCallback& callback,
                               void* target,
                               float timeout,
                               bool reportNotSent)
{
    --m_nextSerial;
    int32_t serial    = m_nextSerial;
    int32_t requestId = -serial;  // 正值，作为请求 ID

    PendingRequest req;
    req.callback = callback ? callback : defaultCallback;
    req.timeout  = timeout;
    req.target   = target;
    req.cmd      = CMD_BUSINESS;
    req.sent     = true;
    req.reportNotSent = reportNotSent;
    m_pendingRequests.emplace(requestId, std::move(req));

    if (writeFrame(CMD_BUSINESS, msgId, serial, data, length) < 0)
    {
        NET_LOGE("failed to send request, msgId: {}, serial: {}", msgId, serial);
        // 发送失败，将超时设为0，下个检测周期触发失败回调
        m_pendingRequests[requestId].timeout = 0;
        m_pendingRequests[requestId].sent = false;
    }

    return requestId;
}

int32_t NetClient::requestServerStatus(const RequestCallback& callback, void* target, float timeout)
{
    PB::GatewayClient::ServerStatusReq req;
    std::string data;
    req.SerializeToString(&data);

    --m_nextSerial;
    int32_t serial    = m_nextSerial;
    int32_t requestId = -serial;

    PendingRequest pending;
    pending.callback = callback ? callback : defaultCallback;
    pending.timeout  = timeout;
    pending.target   = target;
    pending.cmd      = CMD_GATEWAY_MESSAGE;
    pending.sent     = true;
    m_pendingRequests.emplace(requestId, std::move(pending));

    if (writeFrame(CMD_GATEWAY_MESSAGE, static_cast<uint16_t>(PB::GatewayClient::ServerStatusReq::Id), serial,
                   data.data(), data.size()) < 0)
    {
        NET_LOGE("failed to send server status request, serial: {}", serial);
        m_pendingRequests[requestId].timeout = 0;
        m_pendingRequests[requestId].sent = false;
    }

    return requestId;
}

void NetClient::cancel(int32_t requestId)
{
    m_pendingRequests.erase(requestId);
    m_readyFailures.erase(requestId);
}

void NetClient::cancelByTarget(void* target)
{
    const auto matches = [target](const auto& entry) { return entry.second.target == target; };
    std::erase_if(m_pendingRequests, matches);
    std::erase_if(m_readyFailures, matches);
}

void NetClient::push(uint16_t msgId, const char* data, size_t length)
{
    writeFrame(CMD_BUSINESS, msgId, 0, data, length);
}

void NetClient::respond(uint16_t msgId, int32_t serial, const char* data, size_t length)
{
    writeFrame(CMD_BUSINESS, msgId, serial, data, length);
}

bool NetClient::isConnected() const
{
    return m_state == ConnState::Connected;
}

bool NetClient::isBusy() const
{
    return !m_pendingRequests.empty();
}

bool NetClient::hasOnlineService(uint32_t serviceId) const
{
    return std::any_of(m_serviceStatuses.begin(), m_serviceStatuses.end(), [serviceId](const ServiceStatus& status) {
        return status.serviceId == serviceId && status.online;
    });
}

bool NetClient::isInstanceOnline(uint32_t serviceId, uint32_t instanceId) const
{
    return std::any_of(m_serviceStatuses.begin(), m_serviceStatuses.end(),
                       [serviceId, instanceId](const ServiceStatus& status) {
        return status.serviceId == serviceId && status.instanceId == instanceId && status.online;
    });
}

void NetClient::listenRecv(const RecvCallback& callback, const std::string& key)
{
    for (auto& entry : m_recvListeners)
    {
        if (entry->key == key)
        {
            entry->removed = true;
            entry = std::make_shared<RecvListener>(RecvListener{callback, key, false});
            return;
        }
    }
    m_recvListeners.push_back(std::make_shared<RecvListener>(RecvListener{callback, key, false}));
}

void NetClient::unlistenRecv(const std::string& key)
{
    std::erase_if(m_recvListeners, [&](const auto& entry) {
        if (entry->key != key)
            return false;
        entry->removed = true;
        return true;
    });
}

// yasio 事件回调
void NetClient::handleEvent(int eventType, int id, const std::string_view& data)
{
    if (id < 0 || id != m_connectionId)
        return;
    switch (static_cast<YasioClient::Event>(eventType))
    {
    case YasioClient::Event::ConnectSuccess:
    case YasioClient::Event::ConnectFailed:
    {
        if (m_state != ConnState::Connecting)
            return;
        const bool success = static_cast<YasioClient::Event>(eventType) == YasioClient::Event::ConnectSuccess;
        auto callback = std::exchange(m_connectCallback, nullptr);
        if (success)
        {
            NET_LOGI("connected to {}:{}, connection id: {}", m_host, m_port, id);
            m_state = ConnState::Connected;
        }
        else
        {
            NET_LOGI("failed to connect to {}:{}, error: {}", m_host, m_port, data);
            m_connectionId = -1;
            m_state = ConnState::Disconnected;
            invalidateSession();
        }
        if (callback)
            callback(success, success ? ""sv : data);
        break;
    }
    case YasioClient::Event::Disconnect:
        if (isConnected())
            endConnection(true);
        break;

    case YasioClient::Event::RecvData:
        if (isConnected())
            handleFrame(data);
        break;
    }
}

void NetClient::handleFrame(const std::string_view& data)
{
    if (data.size() < NET_FRAME_BODY_HEADER_SIZE)
    {
        NET_LOGE("invalid frame size: {}, disconnecting", data.size());
        disconnect();
        return;
    }

    // yasio::ibstream_view 默认大端序读取
    yasio::ibstream_view ibs(data.data(), static_cast<int>(data.size()));
    uint8_t cmd         = ibs.read<uint8_t>();
    uint16_t msgId      = ibs.read<uint16_t>();
    int32_t serial      = ibs.read<int32_t>();
    const char* payload = data.data() + NET_FRAME_BODY_HEADER_SIZE;
    size_t payloadLen   = data.size() - NET_FRAME_BODY_HEADER_SIZE;

    const std::weak_ptr session = m_session;
    if (serial > 0)
    {
        const auto it = m_pendingRequests.find(serial);
        if (it == m_pendingRequests.end() || !it->second.sent)
            return;
        const bool gatewayError = cmd == CMD_GATEWAY_MESSAGE &&
                                  msgId == static_cast<uint16_t>(PB::GatewayClient::GatewayErrorResp::Id);
        if (!gatewayError && cmd != it->second.cmd)
            return;
    }
    const auto listeners = m_recvListeners;

    if (cmd == CMD_BUSINESS)
    {
        // 收到业务逻辑消息请求的回复了
        if (serial > 0)
        {
            auto it = m_pendingRequests.find(serial);
            if (it != m_pendingRequests.end())
            {
                auto cb = std::move(it->second.callback);
                m_pendingRequests.erase(it);
                cb(true, msgId, std::string_view(payload, payloadLen));
            }
        }
    }
    else if (cmd == CMD_GATEWAY_MESSAGE)
    {
        if (msgId == static_cast<uint16_t>(PB::GatewayClient::ServerStatusPush::Id))
        {
            if (serial < 0)
                return;
            handleServerStatus(serial, payload, payloadLen);
        }
        else if (msgId == static_cast<uint16_t>(PB::GatewayClient::GatewayErrorResp::Id))
        {
            handleGatewayError(serial, payload, payloadLen);
        }
    }
    else
    {
        // 错误的 cmd，理论上不应该收到，忽略并记录日志
        NET_LOGE("received frame with invalid cmd: {}", cmd);
        return;
    }

    for (const auto& entry : listeners)
    {
        if (session.expired())
            return;
        if (!entry->removed)
            entry->callback(cmd, msgId, serial, std::string_view(payload, payloadLen));
    }
}

// 处理网关下发的服务器状态信息
void NetClient::handleServerStatus(int32_t serial, const char* payload, size_t length)
{
    const std::weak_ptr session = m_session;
    PB::GatewayClient::ServerStatusPush push;
    if (!push.ParseFromArray(payload, static_cast<int>(length)))
    {
        NET_LOGE("failed to parse ServerStatusPush");
        if (serial > 0)
        {
            auto it = m_pendingRequests.find(serial);
            if (it != m_pendingRequests.end())
            {
                auto cb = std::move(it->second.callback);
                m_pendingRequests.erase(it);
                cb(false, 0, NET_GATEWAY_ERR_DECODE_FAILED);
            }
        }
        return;
    }

    // serial > 0:回应 ServerStatusReq 的全量快照,清空重建;
    // serial == 0:网关主动推送的单服务增量(绑定/解绑/上下线),按 (service_id, instance_id) 合并,
    // 否则会误清其他服务的在线状态(如绑定 town 后清掉 game 导致误报"服务器维护中")。
    const bool fullSnapshot = serial > 0;
    if (fullSnapshot)
    {
        m_serviceStatuses.clear();
        m_serviceStatuses.reserve(push.services_size());
    }

    NET_LOGI("--------------------------------------------------");
    NET_LOGI("received server status push, {} services, {}.", push.services_size(),
             fullSnapshot ? "full snapshot" : "incremental");
    for (const auto& service : push.services())
    {
        NET_LOGI("service_id: {}, instance_id: {}, online: {}", service.service_id(), service.instance_id(),
                 service.online());

        auto it =
            std::find_if(m_serviceStatuses.begin(), m_serviceStatuses.end(), [&service](const ServiceStatus& status) {
            return status.serviceId == service.service_id() && status.instanceId == service.instance_id();
        });
        if (it != m_serviceStatuses.end())
        {
            it->online = service.online();
        }
        else
        {
            m_serviceStatuses.push_back(ServiceStatus{
                service.service_id(),
                service.instance_id(),
                service.online(),
            });
        }
    }
    NET_LOGI("--------------------------------------------------");

    if (serial > 0)
    {
        auto it = m_pendingRequests.find(serial);
        if (it != m_pendingRequests.end())
        {
            auto cb = std::move(it->second.callback);
            m_pendingRequests.erase(it);
            cb(true, static_cast<uint16_t>(PB::GatewayClient::ServerStatusPush::Id), std::string_view(payload, length));
        }
    }

    if (!session.expired() && m_statusChangeCallback)
    {
        auto callback = m_statusChangeCallback;
        callback();
    }
}

// 处理网关错误
void NetClient::handleGatewayError(int32_t serial, const char* payload, size_t length)
{
    std::string_view error;
    PB::GatewayClient::GatewayErrorResp resp;
    if (resp.ParseFromArray(payload, static_cast<int>(length)))
    {
        // 根据网关返回的错误码转换成对应的错误信息
        switch (resp.code())
        {
        case GATEWAY_ERR_INVALID_CMD:
            error = NET_GATEWAY_ERR_INVALID_CMD;
            break;
        case GATEWAY_ERR_SERVICE_UNAVAILABLE:
            error = NET_GATEWAY_ERR_SERVICE_UNAVAILABLE;
            break;
        case GATEWAY_ERR_SERVICE_NOT_BOUND:
            error = NET_GATEWAY_ERR_SERVICE_NOT_BOUND;
            break;
        case GATEWAY_ERR_UNKNOWN_ROUTE:
            error = NET_GATEWAY_ERR_UNKNOWN_ROUTE;
            break;
        case GATEWAY_ERR_UNAUTHENTICATED:
            error = NET_GATEWAY_ERR_UNAUTHENTICATED;
            break;
        default:
            error = NET_GATEWAY_ERR_OTHER;
            break;
        };
        NET_LOGE("Gateway error: {}, code: {}, msg: {}", error, resp.code(), resp.message());
    }
    else
    {
        error = NET_GATEWAY_ERR_DECODE_FAILED;
        NET_LOGE("failed to parse GatewayErrorResp");
    }

    if (serial > 0)
    {
        auto it = m_pendingRequests.find(serial);
        if (it != m_pendingRequests.end())
        {
            NET_LOGD("request serial: {}, error: {}", serial, error);
            auto cb = std::move(it->second.callback);
            m_pendingRequests.erase(it);
            cb(false, 0, error);
        }
    }
}

int NetClient::writeFrame(uint8_t cmd, uint16_t msgId, int32_t serial, const char* data, size_t length)
{
    if (!isConnected())
        return -1;

    uint32_t frameLen = static_cast<uint32_t>(NET_FRAME_HEADER_SIZE + length);

    yasio::obstream obs;
    obs.write<uint32_t>(frameLen);
    obs.write<uint8_t>(cmd);
    obs.write<uint16_t>(msgId);
    obs.write<int32_t>(serial);
    if (length > 0)
        obs.write_bytes(data, static_cast<int>(length));

#if _AX_TESTS
    if (m_captureSeeds && cmd == CMD_BUSINESS && serial < 0)
    {
        if (msgId == static_cast<uint16_t>(PB::Game::ArmamentSyncReq::Id))
            m_armamentSeeds.emplace_back(data, length);
        else if (msgId == static_cast<uint16_t>(PB::Game::PetSyncReq::Id))
            m_petSeeds.emplace_back(data, length);
    }
    if (m_captureProfessions && cmd == CMD_BUSINESS && serial < 0 &&
        msgId == static_cast<uint16_t>(PB::Game::ProfessionChangeReq::Id))
        m_professionRequests.emplace_back(data, length);
#endif
    return m_transport->send(m_connectionId, obs);
}

void NetClient::checkTimeouts(float dt)
{
#ifdef AX_PLATFORM_PC
    auto n   = now();
    dt       = (n - lastTime) / 1000.0f;
    lastTime = n;
#endif

    advanceTimeouts(dt);
}

void NetClient::advanceTimeouts(float dt)
{
    std::vector<int32_t> ids;
    for (auto it = m_pendingRequests.begin(); it != m_pendingRequests.end();)
    {
        it->second.timeout -= dt;
        if (it->second.timeout <= 0)
        {
            // 超时了
            NET_LOGD("request serial: {} timed out", it->first);
            ids.push_back(it->first);
            m_readyFailures.insert(m_pendingRequests.extract(it++));
        }
        else
        {
            ++it;
        }
    }

    std::sort(ids.begin(), ids.end());
    dispatchFailures(ids, NET_ERR_TIMEOUT);
}

}  // namespace net
