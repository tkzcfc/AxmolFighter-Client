#pragma once

#include "net/NetClient.h"

#if _AX_TESTS
namespace net
{
class NetRecoveryTransportTest
{
public:
    static void begin(NetClient& client, int id, const ConnectCallback& callback = {})
    {
        client.beginAttempt(id, callback);
    }

    static void event(NetClient& client, int id, YasioClient::Event type, std::string_view data = {})
    {
        client.handleEvent(static_cast<int>(type), id, data);
    }

    static void tick(NetClient& client, float dt = 0) { client.advanceTimeouts(dt); }

    static void captureSeeds(NetClient& client) { client.m_captureSeeds = true; }
    static const auto& armamentSeeds(const NetClient& client) { return client.m_armamentSeeds; }
    static const auto& petSeeds(const NetClient& client) { return client.m_petSeeds; }

    static void captureProfessions(NetClient& client) { client.m_captureProfessions = true; }
    static const auto& professionRequests(const NetClient& client) { return client.m_professionRequests; }

    static int32_t lastSerial(const NetClient& client) { return -client.m_nextSerial; }
    static bool pending(const NetClient& client, int32_t serial) { return client.m_pendingRequests.count(serial) != 0; }
    static RequestCallback snapshot(const NetClient& client, int32_t serial)
    {
        return client.m_pendingRequests.at(serial).callback;
    }

    // Fake only the write result. No Yasio channel is opened for a synthetic id.
    static void sent(NetClient& client, int32_t id, float timeout = 10)
    {
        auto& request = client.m_pendingRequests.at(id);
        request.sent = true;
        request.timeout = timeout;
    }

    static void receive(NetClient& client, int id, int32_t serial, std::string_view data = {},
                        uint8_t cmd = CMD_BUSINESS, uint16_t msgId = 42)
    {
        std::string frame;
        frame.push_back(static_cast<char>(cmd));
        frame.push_back(static_cast<char>(msgId >> 8));
        frame.push_back(static_cast<char>(msgId));
        frame.push_back(static_cast<char>(serial >> 24));
        frame.push_back(static_cast<char>(serial >> 16));
        frame.push_back(static_cast<char>(serial >> 8));
        frame.push_back(static_cast<char>(serial));
        frame.append(data);
        event(client, id, YasioClient::Event::RecvData, frame);
    }
};
}  // namespace net
#endif
