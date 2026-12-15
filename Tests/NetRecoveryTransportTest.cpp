#include "doctest/doctest.h"
#include "mugen/core/StdC.h"

#if defined(RUNTIME_IN_AXMOL) && _AX_TESTS
#    include "net/NetAgent.h"
#    include "NetRecoveryTransportTest.h"
#    include "net/client_game.pb.h"
#    include "net/gateway_client.pb.h"

namespace net
{
namespace
{
using Wire = NetRecoveryTransportTest;
using Event = YasioClient::Event;

TEST_SUITE("NetRecoveryTransport")
{
    TEST_CASE("engine connect fails synchronously without a real transport")
    {
        auto client = std::make_unique<NetClient>(1);
        client->connect([&](bool ok, std::string_view error) {
            CHECK_FALSE(ok);
            CHECK_FALSE(error.empty());
            client.reset();
        });
        CHECK(client == nullptr);
    }

    TEST_CASE("obsolete events cannot claim a new attempt or reuse its serial")
    {
        int connected = 0, replies = 0, received = 0;
        NetClient client(1);
        Wire::begin(client, 0, [&](bool, auto) { FAIL("cancelled attempt"); });
        client.disconnect();
        Wire::begin(client, 1, [&](bool ok, auto) {
            CHECK(ok);
            ++connected;
        });
        Wire::event(client, 0, Event::ConnectSuccess);
        Wire::event(client, 0, Event::ConnectFailed);
        Wire::event(client, 0, Event::Disconnect);
        Wire::event(client, 1, Event::RecvData, "bad");
        CHECK(connected == 0);
        Wire::event(client, 1, Event::ConnectSuccess);
        Wire::event(client, 1, Event::ConnectFailed);
        REQUIRE(connected == 1);
        CHECK(client.request(7, nullptr, 0, {}, nullptr) == 1);
        Wire::event(client, 1, Event::Disconnect);
        Wire::begin(client, 2);
        Wire::event(client, 2, Event::ConnectSuccess);
        client.listenRecv([&](auto, auto, auto, auto) { ++received; }, "observer");
        const auto id = client.request(7, nullptr, 0, [&](bool ok, uint16_t, std::string_view bytes) {
            CHECK(ok);
            CHECK(bytes == "current");
            CHECK(received == 0);
            ++replies;
        }, nullptr);
        REQUIRE(id == 1);
        Wire::sent(client, id);
        Wire::receive(client, 1, id, "obsolete");
        Wire::receive(client, 1, 0);
        Wire::event(client, 1, Event::Disconnect);
        Wire::receive(client, 2, id + 1);
        CHECK(client.isConnected());
        CHECK(client.isBusy());
        Wire::receive(client, 2, id, "current");
        Wire::receive(client, 2, id, "duplicate");
        CHECK(replies == 1);
        CHECK(received == 1);
    }

    TEST_CASE("disconnect invalidates before failures and reconnect stops old delivery")
    {
        int failures = 0, disconnected = 0, connected = 0;
        NetClient client(1);
        Wire::begin(client, 1);
        Wire::event(client, 1, Event::ConnectSuccess);
        const auto generation = client.sessionGeneration();
        client.setOnDisconnect([&] { ++disconnected; });
        auto failure = [&](bool ok, uint16_t, std::string_view error) {
            CHECK_FALSE(ok);
            CHECK(error == NET_ERR_CONNECTION_LOST);
            CHECK_FALSE(client.isConnected());
            CHECK_FALSE(client.isBusy());
            CHECK(client.sessionGeneration() != generation);
            ++failures;
            Wire::begin(client, 2, [&](bool ok, auto) {
                CHECK(ok);
                ++connected;
            });
        };
        client.request(1, nullptr, 0, failure, nullptr);
        client.request(2, nullptr, 0, failure, nullptr);
        Wire::event(client, 1, Event::Disconnect);
        CHECK(failures == 1);
        CHECK(disconnected == 0);
        Wire::event(client, 2, Event::ConnectSuccess);
        CHECK(connected == 1);
        Wire::event(client, 2, Event::Disconnect);
        CHECK(disconnected == 1);
    }

    TEST_CASE("write failure waits for tick and nested batches can cancel extracted siblings")
    {
        std::string order;
        NetClient client(1);
        int32_t first = 0, second = 0;
        auto fail = [&](bool ok, uint16_t, std::string_view error) {
            CHECK_FALSE(ok);
            CHECK(error == NET_ERR_TIMEOUT);
            CHECK_FALSE(client.isBusy());
            order += 'a';
            client.requestServerStatus([&](bool, uint16_t, std::string_view nested) {
                CHECK(nested == NET_ERR_TIMEOUT);
                order += 'b';
                client.cancel(first);
                client.cancel(second);
            }, nullptr, 0);
            Wire::tick(client);
            order += 'c';
        };
        first = client.request(1, nullptr, 0, fail, nullptr);
        second = client.requestServerStatus(fail, nullptr);
        CHECK(order.empty());
        CHECK(client.isBusy());
        Wire::tick(client);
        CHECK(order == "abc");
    }

    TEST_CASE("failure callbacks use sorted request ids when a sibling is cancelled")
    {
        NetClient client(1);
        std::vector<std::string> callbacks;
        int32_t first = 0;
        int32_t second = 0;
        first = client.request(1, nullptr, 0, [&](bool ok, uint16_t, std::string_view error) {
            CHECK_FALSE(ok);
            CHECK(error == NET_ERR_TIMEOUT);
            callbacks.push_back("first");
            client.cancel(second);
        }, nullptr);
        second = client.request(2, nullptr, 0, [&](bool, uint16_t, std::string_view) {
            callbacks.push_back("second");
        }, nullptr);
        REQUIRE(first < second);
        Wire::tick(client);
        CHECK(callbacks == std::vector<std::string>{"first"});
        CHECK_FALSE(client.isBusy());
    }

    TEST_CASE("disconnect during timeout dispatch exposes pending failures to agent detach")
    {
        std::string order;
        NetClient client(1);
        Wire::begin(client, 6);
        Wire::event(client, 6, Event::ConnectSuccess);

        auto agent = std::make_shared<NetAgent>(&client);
        std::weak_ptr<NetAgent> weakAgent = agent;
        const auto a = client.request(1, nullptr, 0, [&](bool ok, uint16_t, std::string_view error) {
            CHECK_FALSE(ok);
            CHECK(error == NET_ERR_TIMEOUT);
            CHECK(client.isBusy());
            CHECK_FALSE(weakAgent.expired());
            order += 'A';
            client.disconnect();
        }, nullptr, 0.0f);
        const auto b = client.request(2, nullptr, 0, [owner = agent, &order](bool, uint16_t, std::string_view) {
            CHECK(owner != nullptr);
            order += 'B';
        }, nullptr, 0.0f);
        const auto c = agent->request(3, nullptr, 0, [&](bool, uint16_t, std::string_view) { order += 'C'; });
        const auto d = client.request(4, nullptr, 0, [&](bool ok, uint16_t, std::string_view error) {
            CHECK_FALSE(ok);
            CHECK(error == NET_ERR_DISCONNECTED);
            CHECK(weakAgent.expired());
            order += 'D';
        }, nullptr);
        REQUIRE(a < b);
        Wire::sent(client, c, 30.0f);
        Wire::sent(client, d, 30.0f);
        agent.reset();
        REQUIRE_FALSE(weakAgent.expired());

        Wire::tick(client);

        CHECK(weakAgent.expired());
        CHECK(order == "AD");
        CHECK_FALSE(client.isBusy());
    }

    TEST_CASE("failed writes expire on the next check before a sent request reaches its deadline")
    {
        std::string order;
        NetClient client(1);
        Wire::begin(client, 3);
        Wire::event(client, 3, Event::ConnectSuccess);
        auto timed = client.request(7, nullptr, 0, [&](bool, auto, auto error) {
            CHECK(error == NET_ERR_TIMEOUT);
            order += 't';
        }, nullptr);
        Wire::sent(client, timed, 1);
        auto failed = client.request(8, nullptr, 0, [&](bool, auto, auto error) {
            CHECK(error == NET_ERR_TIMEOUT);
            order += 'w';
        }, nullptr);
        Wire::receive(client, 3, failed);
        CHECK(order.empty());
        Wire::tick(client, 0.5f);
        CHECK(order == "w");
        Wire::tick(client, 0.5f);
        Wire::receive(client, 3, timed);
        CHECK(order == "wt");
    }

    TEST_CASE("save failures distinguish failed writes from sent requests in the same session")
    {
        NetClient client(1);
        Wire::begin(client, 11);
        Wire::event(client, 11, Event::ConnectSuccess);
        NetAgent agent(&client);
        using Response = PB::Game::ArtifactSlotSyncResp;
        const PB::Game::ArtifactSlotSyncReq req;
        int failedCalls = 0, sentCalls = 0;
        std::string sentError;
        const auto failed = agent.callForSave(req, [&](const Response* view, std::string_view error) {
            CHECK(view == nullptr);
            CHECK(error == NET_ERR_NOT_SENT);
            ++failedCalls;
        });
        const auto sent = agent.callForSave(req, [&](const Response* view, std::string_view error) {
            CHECK(view == nullptr);
            sentError = error;
            ++sentCalls;
        });
        REQUIRE(failed != sent);
        REQUIRE(Wire::pending(client, failed));
        REQUIRE(Wire::pending(client, sent));
        Wire::sent(client, sent, 1.0f);
        CHECK(failedCalls == 0);
        CHECK(sentCalls == 0);

        SUBCASE("tick reports the failed write before the sent request times out")
        {
            Wire::tick(client);
            CHECK(failedCalls == 1);
            CHECK(sentCalls == 0);
            Wire::tick(client, 1.0f);
            CHECK(sentError == NET_ERR_TIMEOUT);
        }
        SUBCASE("connection loss before the first tick")
        {
            Wire::event(client, 11, Event::Disconnect);
            CHECK(sentError == NET_ERR_CONNECTION_LOST);
        }
        SUBCASE("explicit disconnect before the first tick")
        {
            client.disconnect();
            CHECK(sentError == NET_ERR_DISCONNECTED);
        }
        SUBCASE("detach cancels both pending saves")
        {
            agent.detach();
            CHECK_FALSE(client.isBusy());
            Wire::tick(client, 1.0f);
            Wire::event(client, 11, Event::Disconnect);
            CHECK(failedCalls == 0);
            CHECK(sentCalls == 0);
            return;
        }

        CHECK(failedCalls == 1);
        CHECK(sentCalls == 1);
        CHECK_FALSE(client.isBusy());
        Wire::tick(client, 10.0f);
        client.disconnect();
        CHECK(failedCalls == 1);
        CHECK(sentCalls == 1);
    }

    TEST_CASE("typed response remains readable during detach and nested dispatch")
    {
        NetClient client(1);
        Wire::begin(client, 5);
        Wire::event(client, 5, Event::ConnectSuccess);
        NetAgent agent(&client);
        using Response = PB::GatewayClient::ServerStatusPush;
        Response response;
        response.add_services()->set_service_id(42);
        std::string payload;
        REQUIRE(response.SerializeToString(&payload));
        int calls = 0;
        const auto id = agent.call(PB::GatewayClient::ServerStatusReq{}, [&](const Response* view, std::string_view error) {
            REQUIRE(view != nullptr);
            CHECK(error.empty());
            agent.detach();
            Wire::receive(client, 5, 0);
            REQUIRE(view->services_size() == 1);
            CHECK(view->services(0).service_id() == 42);
            ++calls;
        });
        Wire::sent(client, id);
        Wire::receive(client, 5, id, payload, CMD_BUSINESS, static_cast<uint16_t>(Response::Id));
        CHECK(calls == 1);
    }

    TEST_CASE("session invalidation retires callback maps before destroying an owned agent")
    {
        NetClient client(1);
        auto agent = std::make_shared<NetAgent>(&client);
        std::weak_ptr<NetAgent> weakAgent = agent;
        int calls = 0;
        agent->request(1, nullptr, 0,
                       [ownedAgent = agent, &calls](bool, uint16_t, std::string_view) {
                           CHECK(ownedAgent != nullptr);
                           ++calls;
                       });
        agent.reset();
        REQUIRE_FALSE(weakAgent.expired());
        client.invalidateSession();
        CHECK(weakAgent.expired());
        CHECK(calls == 0);
        CHECK_FALSE(client.isBusy());
    }

    TEST_CASE("detach cancels the remainder of extracted timeout and disconnect batches")
    {
        NetClient client(1);
        NetAgent agent(&client);
        int calls = 0;
        auto callback = [&](bool ok, uint16_t, std::string_view) {
            CHECK_FALSE(ok);
            ++calls;
            agent.detach();
        };
        agent.request(1, nullptr, 0, callback);
        agent.request(2, nullptr, 0, callback);
        SUBCASE("timeout") { Wire::tick(client); }
        SUBCASE("disconnect") { client.disconnect(); }
        CHECK(calls == 1);
    }

    TEST_CASE("same connection session change drops stale status snapshots and preserves serial progression")
    {
        int changes = 0;
        NetClient client(1);
        Wire::begin(client, 9);
        Wire::event(client, 9, Event::ConnectSuccess);
        client.setOnServiceStatusChange([&] { ++changes; });
        constexpr auto msg = static_cast<uint16_t>(PB::GatewayClient::ServerStatusPush::Id);
        PB::GatewayClient::ServerStatusPush push;
        std::string payload;
        REQUIRE(push.SerializeToString(&payload));
        const auto old = client.requestServerStatus({}, nullptr);
        Wire::sent(client, old);
        client.invalidateSession();
        const auto id = client.requestServerStatus([&](bool ok, auto, auto) {
            CHECK(ok);
            CHECK(changes == 0);
        }, nullptr);
        CHECK(id > old);
        Wire::sent(client, id);
        Wire::receive(client, 9, old, {}, CMD_GATEWAY_MESSAGE, msg);
        Wire::receive(client, 9, id);
        CHECK(client.isBusy());
        Wire::receive(client, 9, id, payload, CMD_GATEWAY_MESSAGE, msg);
        CHECK_FALSE(client.isBusy());
        Wire::receive(client, 9, id, {}, CMD_GATEWAY_MESSAGE, msg);
        CHECK(changes == 1);
        CHECK_FALSE(client.isBusy());
    }

    TEST_CASE("negative status serial cannot mutate the current snapshot")
    {
        NetClient client(1);
        Wire::begin(client, 10);
        Wire::event(client, 10, Event::ConnectSuccess);
        int changes = 0;
        client.setOnServiceStatusChange([&] { ++changes; });
        constexpr auto msg = static_cast<uint16_t>(PB::GatewayClient::ServerStatusPush::Id);

        PB::GatewayClient::ServerStatusPush initial;
        auto* initialService = initial.add_services();
        initialService->set_service_id(7);
        initialService->set_instance_id(3);
        initialService->set_online(true);
        std::string initialPayload;
        REQUIRE(initial.SerializeToString(&initialPayload));
        Wire::receive(client, 10, 0, initialPayload, CMD_GATEWAY_MESSAGE, msg);
        REQUIRE(client.serviceStatuses().size() == 1);
        REQUIRE(changes == 1);

        const auto before = client.serviceStatuses();
        PB::GatewayClient::ServerStatusPush negative;
        auto* negativeService = negative.add_services();
        negativeService->set_service_id(99);
        negativeService->set_instance_id(4);
        negativeService->set_online(false);
        std::string negativePayload;
        REQUIRE(negative.SerializeToString(&negativePayload));
        Wire::receive(client, 10, -1, negativePayload, CMD_GATEWAY_MESSAGE, msg);

        REQUIRE(client.serviceStatuses().size() == before.size());
        CHECK(client.serviceStatuses()[0].serviceId == before[0].serviceId);
        CHECK(client.serviceStatuses()[0].instanceId == before[0].instanceId);
        CHECK(client.serviceStatuses()[0].online == before[0].online);
        CHECK(changes == 1);
    }

    TEST_CASE("receive listener replacement and nested delivery respect registration lifetime")
    {
        std::string order;
        NetClient client(1);
        Wire::begin(client, 4);
        Wire::event(client, 4, Event::ConnectSuccess);
        client.listenRecv([&](auto, auto, auto, auto) {
            order += 'a';
            client.unlistenRecv("first");
            client.listenRecv([&](auto, auto, auto, auto) { order += 'b'; }, "second");
            Wire::receive(client, 4, 0);
        }, "first");
        client.listenRecv([&](auto, auto, auto, auto) { order += 'x'; }, "second");
        Wire::receive(client, 4, 0);
        CHECK(order == "ab");
    }
}
} // namespace
} // namespace net
#endif
