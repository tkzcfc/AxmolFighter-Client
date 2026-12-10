#include "doctest.h"
#include "ui/party/PartyWire.h"
#include "ui/party/PartySession.h"
#include <net/client_game.pb.h>

namespace
{
using namespace gameui;
PB::Game::PartyDungeonStartPush launchPush()
{
    PB::Game::PartyDungeonStartPush push;
    push.set_battle_id(17);
    push.set_room_id(99);
    push.set_copy_id(101);
    push.set_party_dungeon_id(800);
    for (int slot = 0; slot < 2; ++slot)
    {
        auto* member = push.add_roster();
        member->set_player_id(1001 + slot);
        member->set_slot(slot);
        member->set_name("Member");
        member->set_class_id(slot + 1);
        push.add_class_ids(slot + 1);
    }
    return push;
}
PB::Game::PartyDungeonReturnPush returnPush()
{
    PB::Game::PartyDungeonReturnPush push;
    push.set_battle_id(17);
    push.set_copy_id(101);
    push.set_party_dungeon_id(800);
    push.set_enter_id(900);
    push.mutable_scene()->set_type(PB::Types::Map);
    push.mutable_scene()->set_map_id(41);
    push.add_players()->set_player_id(1001);
    push.add_players()->set_player_id(1002);
    return push;
}
}

TEST_CASE("Party wire 1425 rejects malformed kind ids and actor")
{
    PB::Game::PartyActionResultPush push;
    push.set_party_id(42);
    push.set_action_id(77);
    push.set_kind(PB::Game::PARTY_ACTION_INVITE);
    push.set_actor_player_id(1002);
    push.set_actor_name("Member");
    PB::Game::PartyActionResultPush decoded;
    REQUIRE(decoded.ParseFromString(push.SerializeAsString()));
    const auto result = actionResultFromPush(decoded);
    REQUIRE(result);
    CHECK(result->partyId == PartyId{42});
    CHECK(result->actorPlayerId == PartyPlayerId{1002});
    CHECK(result->kind == PartyActionKind::Invitation);
    SUBCASE("unknown enum") { push.set_kind(static_cast<PB::Game::PartyActionKind>(257)); }
    SUBCASE("missing party") { push.set_party_id(0); }
    SUBCASE("missing action") { push.set_action_id(0); }
    SUBCASE("invalid actor") { push.set_actor_player_id(-1); }
    SUBCASE("unnamed actor") { push.clear_actor_name(); }
    CHECK_FALSE(actionResultFromPush(push));
}

TEST_CASE("Party wire launch rejects malformed roster before consuming start opportunity")
{
    const auto valid = launchPush();
    auto invalid = valid;
    SUBCASE("duplicate player") { invalid.mutable_roster(1)->set_player_id(1001); }
    SUBCASE("gap") { invalid.mutable_roster(1)->set_slot(2); }
    SUBCASE("unordered") { invalid.mutable_roster()->SwapElements(0, 1); }
    SUBCASE("class mismatch") { invalid.set_class_ids(1, 4); }
    SUBCASE("missing local") { invalid.mutable_roster(0)->set_player_id(1003); }
    SUBCASE("zero copy") { invalid.set_copy_id(0); }
    SUBCASE("too many members") {
        for (int slot = 2; slot < 5; ++slot) {
            auto* row = invalid.add_roster();
            *row = invalid.roster(0);
            row->set_player_id(1001 + slot);
            row->set_slot(slot);
            invalid.add_class_ids(1);
        }
    }
    const auto accept = [](PartyDungeonLedger& ledger, const auto& push) {
        const auto launch = dungeonLaunchFromPush(push);
        PartyState state{PartyId{42}, PartyPlayerId{1001},
            {{PartyPlayerId{1001}, "First", 1, 60, 0}, {PartyPlayerId{1002}, "Second", 2, 60, 1}}, "Team", 1};
        return launch && dungeonLaunchMatchesSession(*launch, PartyPlayerId{1001}, state) &&
               ledger.tryStart(launch->battleId, launch->partyDungeonId, launch->copyId);
    };
    PartyDungeonLedger ledger;
    CHECK_FALSE(accept(ledger, invalid));
    CHECK_FALSE(ledger.started(17));
    CHECK(accept(ledger, valid));
    CHECK_FALSE(accept(ledger, valid));
}

TEST_CASE("Party wire return validation and copy run mismatches preserve valid retry")
{
    PartyDungeonLedger ledger;
    REQUIRE(ledger.tryStart(17, 800, 101));
    const auto valid = returnPush();
    auto invalid = valid;
    SUBCASE("copy mismatch") { invalid.set_copy_id(102); }
    SUBCASE("run mismatch") { invalid.set_party_dungeon_id(801); }
    SUBCASE("missing copy") { invalid.set_copy_id(0); }
    SUBCASE("missing entry") { invalid.set_enter_id(0); }
    SUBCASE("missing map") { invalid.mutable_scene()->set_map_id(0); }
    SUBCASE("invalid scene") { invalid.mutable_scene()->set_type(PB::Types::Home); }
    SUBCASE("missing self") { invalid.mutable_players(0)->set_player_id(1003); }
    SUBCASE("duplicate self") { invalid.mutable_players(1)->set_player_id(1001); }
    SUBCASE("negative player") { invalid.mutable_players(1)->set_player_id(-1); }
    const auto accept = [](PartyDungeonLedger& book, const auto& push) {
        return validDungeonReturn(push, PartyPlayerId{1001}) &&
               book.acceptReturn(push.battle_id(), push.party_dungeon_id(), push.copy_id());
    };
    CHECK_FALSE(accept(ledger, invalid));
    CHECK(accept(ledger, valid));
    CHECK_FALSE(accept(ledger, valid));
    CHECK_FALSE(ledger.tryStart(17, 800, 101));
    CHECK_FALSE(ledger.tryStart(18, 801, 0));
    CHECK(ledger.tryStart(18, 801, 102));
}

TEST_CASE("Party wire launch context requires local membership or a genuine solo session")
{
    auto push = launchPush();
    const auto launch = dungeonLaunchFromPush(push);
    REQUIRE(launch);
    CHECK_FALSE(dungeonLaunchMatchesSession(*launch, PartyPlayerId{0}, {}));
    CHECK_FALSE(dungeonLaunchMatchesSession(*launch, PartyPlayerId{1003}, {}));
    CHECK_FALSE(dungeonLaunchMatchesSession(*launch, PartyPlayerId{1001}, {}));
    PartyState state{PartyId{42}, PartyPlayerId{1001},
        {{PartyPlayerId{1001}, "First", 1, 60, 0}, {PartyPlayerId{1002}, "Second", 4, 60, 1}}, "Team", 1};
    CHECK_FALSE(dungeonLaunchMatchesSession(*launch, PartyPlayerId{1001}, state));
    state.members[1].classId = 2;
    CHECK(dungeonLaunchMatchesSession(*launch, PartyPlayerId{1001}, state));
    state.inDungeon = true;
    CHECK(dungeonLaunchMatchesSession(*launch, PartyPlayerId{1001}, state));
    push.mutable_roster()->RemoveLast();
    push.mutable_class_ids()->RemoveLast();
    const auto solo = dungeonLaunchFromPush(push);
    REQUIRE(solo);
    CHECK(dungeonLaunchMatchesSession(*solo, PartyPlayerId{1001}, {}));
    state.members.clear();
    CHECK_FALSE(dungeonLaunchMatchesSession(*solo, PartyPlayerId{1001}, state));
}

TEST_CASE("Party pre-start rollback closes its run without admitting a delayed launch")
{
    PartyDungeonLedger ledger;
    auto returned = returnPush();
    CHECK_FALSE(ledger.started(returned.battle_id()));
    // 非法快照不能先登记，完整有效快照仍有后续受理机会。
    returned.set_enter_id(0);
    CHECK_FALSE(validDungeonReturn(returned, PartyPlayerId{1001}));
    CHECK_FALSE(ledger.started(returned.battle_id()));
    returned.set_enter_id(901);
    PB::Game::PartyDungeonReturnPush decoded;
    REQUIRE(decoded.ParseFromString(returned.SerializeAsString()));
    REQUIRE(validDungeonReturn(decoded, PartyPlayerId{1001}));
    // PartyClient 另在活动 TownScreen 对严格更新的 enter_id 作最终判断；
    // 此处覆盖通过该判断后使用的真实簿记关闭路径。
    REQUIRE(ledger.tryStart(decoded.battle_id(), decoded.party_dungeon_id(), decoded.copy_id()));
    CHECK(ledger.acceptReturn(decoded.battle_id(), decoded.party_dungeon_id(), decoded.copy_id()));
    CHECK(ledger.started(decoded.battle_id()));
    CHECK_FALSE(ledger.acceptReturn(decoded.battle_id(), decoded.party_dungeon_id(), decoded.copy_id()));
    const auto launch = dungeonLaunchFromPush(launchPush());
    REQUIRE(launch);
    CHECK_FALSE(ledger.tryStart(launch->battleId, launch->partyDungeonId, launch->copyId));
}

TEST_CASE("Party server negative errors never surface English as local text")
{
    CHECK(partyUserText({-1, "internal error"}, "操作失败") == "操作失败");
    CHECK(partyUserText({-7, "party not found"}, "操作失败") == "操作失败");
    CHECK(partyUserText({kPartyLocalRejected, "网络异常，请稍后重试"}, "操作失败") == "网络异常，请稍后重试");
    CHECK(partyUserText({kPartyLocalRejected, "请先进入游戏"}, "操作失败") == "请先进入游戏");
    CHECK(partyUserText({401, "invalid session"}, "操作失败") == "登录状态已失效，请重新进入游戏");
}

TEST_CASE("Party wire typed rejection notifies only its originating inviter or requester once")
{
    for (const bool invite : {false, true})
    for (const bool early : {false, true})
    {
        PartySession session;
        const auto identity = session.begin(PartyPlayerId{invite ? 1001 : 2001}, 99);
        if (invite)
        {
            PartyStateError error;
            REQUIRE(session.receiveState(identity, PartyState{PartyId{42}, PartyPlayerId{1001},
                {{PartyPlayerId{1001}, "Leader", 1, 60, 0}}, "Team", 1}, error));
        }
        session.rememberLeader(identity, PartyId{42}, PartyPlayerId{1001});
        const auto token = invite ? session.beginInvitation(identity, PartyPlayerId{2001}) :
                                    session.beginJoin(identity, PartyId{42});
        REQUIRE(token != 0);
        PB::Game::PartyActionResultPush push;
        push.set_party_id(42);
        push.set_action_id(88);
        push.set_kind(invite ? PB::Game::PARTY_ACTION_INVITE : PB::Game::PARTY_ACTION_JOIN_REQUEST);
        push.set_actor_player_id(invite ? 2001 : 1001);
        push.set_actor_name("Actor");
        push.set_accepted(false);
        PB::Game::PartyActionResultPush decoded;
        REQUIRE(decoded.ParseFromString(push.SerializeAsString()));
        const auto result = actionResultFromPush(decoded);
        REQUIRE(result);
        int notices = 0;
        const auto deliver = [&](const PartyActionResult& value) {
            const auto disposition = session.receiveActionResult(identity, value);
            if (disposition == PartyActionDisposition::Rejected)
                ++notices;
        };
        if (early)
            deliver(*result);
        CHECK(notices == 0);
        const auto buffered = session.acknowledgeAction(identity, token, 88);
        deliver(buffered ? *buffered : *result);
        deliver(*result);
        CHECK(notices == 1);
        CHECK_FALSE(session.pendingJoin());
    }
}
