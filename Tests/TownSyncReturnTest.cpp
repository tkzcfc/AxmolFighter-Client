#include "doctest/doctest.h"
#include "mugen/core/StdC.h"

#ifdef RUNTIME_IN_AXMOL
#    include "WidgetTestContext.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "ui/town/TownSync.h"

namespace
{
constexpr uint64_t kReturnEnterId = 700;

// Exercise the production protobuf dispatch without adding a product test hook.
class ReturnPushAgent final : public net::NetAgent
{
public:
    template<class Push>
    void receive(const Push& push)
    {
        std::string bytes;
        REQUIRE(push.SerializeToString(&bytes));
        dispatchPush(static_cast<uint16_t>(Push::Id), bytes);
    }
};

PB::Types::TownPlayerInfo returnPlayer(int64_t id, const char* name, int32_t x)
{
    PB::Types::TownPlayerInfo player;
    player.set_player_id(id);
    player.mutable_appearance()->set_class_id(1);
    player.mutable_appearance()->set_name(name);
    player.mutable_appearance()->set_level(60);
    player.mutable_movement()->mutable_pos()->set_x(x * 1000);
    player.mutable_movement()->set_facing(1);
    return player;
}

void enter(ReturnPushAgent& agent, uint64_t enterId, const PB::Types::TownPlayerInfo& player)
{
    PB::Town::ScenePlayerEnterPush push;
    push.set_enter_id(enterId);
    *push.mutable_player() = player;
    agent.receive(push);
}

void leave(ReturnPushAgent& agent, uint64_t enterId, int64_t playerId)
{
    PB::Town::ScenePlayerLeavePush push;
    push.set_enter_id(enterId);
    push.set_player_id(playerId);
    agent.receive(push);
}

void appearance(ReturnPushAgent& agent, uint64_t enterId, int64_t playerId, const char* name)
{
    PB::Town::ScenePlayerAppearancePush push;
    push.set_enter_id(enterId);
    push.set_player_id(playerId);
    *push.mutable_appearance() = returnPlayer(playerId, name, 0).appearance();
    agent.receive(push);
}

void state(ReturnPushAgent& agent, uint64_t enterId, int64_t playerId, int32_t x)
{
    PB::Town::ScenePlayerStatesPush push;
    push.set_enter_id(enterId);
    auto* entry = push.add_players();
    entry->set_player_id(playerId);
    entry->set_server_time_ms(10000);
    *entry->mutable_movement() = returnPlayer(playerId, "state", x).movement();
    agent.receive(push);
}

class ReturnSyncFixture final
{
public:
    ReturnSyncFixture()
    {
        auto* director = ax::Director::getInstance();
        if (!director->getRenderView())
        {
            auto* view = ax::RenderViewImpl::createWithRect("TownSyncReturn", ax::Rect(0, 0, 1280, 720));
            REQUIRE(view);
            director->setRenderView(view);
            view->setDesignResolutionSize(1280, 720, ResolutionPolicy::SHOW_ALL);
        }
        m_context.create();
        auto& config = mugen::conf::Config::instance();
        REQUIRE((config.loaded() || config.load("/mugen/config/config.bin")));
        mugen::sim::WorldSetup setup;
        setup.mode = mugen::sim::WorldMode::Town;
        setup.roomId = 41;
        REQUIRE(m_world.init(setup));
        m_agent = std::make_unique<ReturnPushAgent>();
        m_sync = std::make_unique<gameui::TownSync>(m_world, *m_agent);
        m_sync->setLocalPlayerId(1001);
        REQUIRE(m_sync->beginServerEnterAttempt(kReturnEnterId) == kReturnEnterId);
        m_sync->start();
    }

    ~ReturnSyncFixture()
    {
        m_agent->detach();
        m_sync->clear();
    }

    void bindPresenter()
    {
        m_presenter = std::make_unique<mugen::WorldPresenter>(m_root);
        m_sync->setPresenter(*m_presenter);
    }

    ReturnPushAgent& agent() { return *m_agent; }
    gameui::TownSync& sync() { return *m_sync; }

private:
    gameui::test::WidgetTestContext m_context;
    mugen::sim::World m_world;
    ax::Node m_root;
    std::unique_ptr<ReturnPushAgent> m_agent;
    std::unique_ptr<gameui::TownSync> m_sync;
    std::unique_ptr<mugen::WorldPresenter> m_presenter;
};
}

TEST_SUITE("TownSyncReturn")
{
    TEST_CASE("return loading replays enter leave appearance and state FIFO after the snapshot once")
    {
        ReturnSyncFixture fixture;
        auto& agent = fixture.agent();
        auto& sync = fixture.sync();
        const std::vector<PB::Types::TownPlayerInfo> snapshot{
            returnPlayer(1001, "local", 1), returnPlayer(1002, "snapshot", 10),
            returnPlayer(1003, "departing", 20)};

        // No presenter exists yet, just as while TownScreen resources are loading.
        leave(agent, kReturnEnterId, 1002);
        enter(agent, kReturnEnterId, returnPlayer(1002, "reentered", 30));
        appearance(agent, kReturnEnterId, 1002, "latest appearance");
        state(agent, kReturnEnterId, 1002, 333);
        enter(agent, kReturnEnterId, returnPlayer(1003, "transient", 40));
        leave(agent, kReturnEnterId, 1003);
        CHECK_FALSE(sync.isReady());
        CHECK(sync.remotePlayers().empty());
        CHECK(sync.takePuppetUpdates().empty());

        fixture.bindPresenter();
        CHECK_FALSE(sync.applyReturnPlayers(kReturnEnterId - 1, snapshot));
        REQUIRE(sync.applyReturnPlayers(kReturnEnterId, snapshot));
        CHECK(sync.isReady());
        const auto players = sync.remotePlayers();
        REQUIRE(players.size() == 1);
        CHECK(players.front().playerId == 1002);
        CHECK(players.front().name == "latest appearance");
        sync.tick(1.0f / 30.0f);
        const auto updates = sync.takePuppetUpdates();
        REQUIRE(updates.size() == 1);
        CHECK(updates.front().position.x == mugen::Fixed::fromInt(333));

        // A duplicate full snapshot cannot resurrect a departure or reset newer facts.
        CHECK_FALSE(sync.applyReturnPlayers(kReturnEnterId, snapshot));
        const auto afterDuplicate = sync.remotePlayers();
        REQUIRE(afterDuplicate.size() == 1);
        CHECK(afterDuplicate.front().name == "latest appearance");
        sync.tick(1.0f / 30.0f);
        const auto afterUpdates = sync.takePuppetUpdates();
        REQUIRE(afterUpdates.size() == 1);
        CHECK(afterUpdates.front().entity == updates.front().entity);
        CHECK(afterUpdates.front().position.x == mugen::Fixed::fromInt(333));
    }

    TEST_CASE("zero and previous enter pushes are ignored before and after the return snapshot")
    {
        ReturnSyncFixture fixture;
        auto& sync = fixture.sync();
        const auto sendStale = [&]() {
            for (const uint64_t id : {uint64_t{0}, kReturnEnterId - 1})
            {
                enter(fixture.agent(), id, returnPlayer(1004, "stale enter", 90));
                leave(fixture.agent(), id, 1002);
                appearance(fixture.agent(), id, 1002, "stale appearance");
                state(fixture.agent(), id, 1002, 999);
            }
        };
        sendStale();
        fixture.bindPresenter();
        CHECK_FALSE(sync.applyReturnPlayers(0, {}));
        REQUIRE(sync.applyReturnPlayers(kReturnEnterId, {returnPlayer(1002, "snapshot", 12)}));
        sendStale();
        const auto players = sync.remotePlayers();
        REQUIRE(players.size() == 1);
        CHECK(players.front().playerId == 1002);
        CHECK(players.front().name == "snapshot");
        sync.tick(1.0f / 30.0f);
        const auto updates = sync.takePuppetUpdates();
        REQUIRE(updates.size() == 1);
        CHECK(updates.front().position.x == mugen::Fixed::fromInt(12));
    }
}
#endif
