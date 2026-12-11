// 组队线缆层聚焦测试：真实 protobuf 序列化/解析 → PartyWire 解码 → PartySession 落库。
// 覆盖的是客户端实际使用的适配器链路，不是同层实现的自我重复。
#include "doctest.h"

#include "ui/party/PartyDungeonLedger.h"
#include "ui/party/PartySession.h"
#include "ui/party/PartyWire.h"

#include <net/client_game.pb.h>

#include <string>

namespace
{
using gameui::PartyId;
using gameui::PartyPlayerId;
using gameui::PartySession;
using gameui::PartySessionIdentity;
using gameui::PartyState;
using gameui::PartyStateError;

PB::Game::PartyMemberInfo* addMember(PB::Game::PartyStatePush& push, std::int64_t playerId, const char* name,
                                     std::int32_t slot)
{
    auto* member = push.add_members();
    member->set_player_id(playerId);
    member->set_name(name);
    member->set_class_id(1);
    member->set_online(true);
    member->set_level(60);
    member->set_slot(slot);
    return member;
}

// 真实链路：消息 → 字节 → 消息 → 模型 → 会话。
bool roundTrip(const PB::Game::PartyStatePush& push, PartySession& session, PartyStateError& error)
{
    std::string bytes;
    if (!push.SerializeToString(&bytes))
        return false;
    PB::Game::PartyStatePush decoded;
    if (!decoded.ParseFromString(bytes))
        return false;
    auto state = gameui::partyStateFromPush(decoded);
    if (!state)
        return false;
    return session.receiveState(session.identity(), std::move(*state), error);
}
}  // namespace

TEST_CASE("PartyStatePush round trip orders members by slot and lands in the session")
{
    PB::Game::PartyStatePush push;
    push.set_party_id(42);
    push.set_revision(7);
    push.set_leader_player_id(1001);
    push.set_name("冒险小队");
    // 故意乱序下发成员；解码层必须按 slot 排序。
    addMember(push, 1002, "队员", 1);
    addMember(push, 1001, "队长", 0);

    PartySession session;
    session.begin(PartyPlayerId{5}, 9001);
    PartyStateError error = PartyStateError::None;
    CHECK(roundTrip(push, session, error));
    CHECK(error == PartyStateError::None);
    CHECK(session.state().partyId == PartyId{42});
    REQUIRE(session.state().members.size() == 2);
    CHECK(session.state().members[0].slot == 0);
    CHECK(session.state().members[0].playerId == PartyPlayerId{1001});
    CHECK(session.state().members[1].slot == 1);
}

TEST_CASE("tombstone push round trip keeps the party watermark")
{
    PB::Game::PartyStatePush active;
    active.set_party_id(42);
    active.set_revision(7);
    active.set_leader_player_id(1001);
    active.set_name("冒险小队");
    addMember(active, 1001, "队长", 0);

    PartySession session;
    session.begin(PartyPlayerId{5}, 9001);
    PartyStateError error = PartyStateError::None;
    CHECK(roundTrip(active, session, error));

    // 墓碑：保留 party_id、清空成员，修订推进。
    PB::Game::PartyStatePush tombstone;
    tombstone.set_party_id(42);
    tombstone.set_revision(8);
    CHECK(roundTrip(tombstone, session, error));
    CHECK(session.state().partyId == PartyId{42});
    CHECK_FALSE(gameui::partyActive(session.state()));

    // 迟到的旧成员快照被水位拦截。
    CHECK_FALSE(roundTrip(active, session, error));
    CHECK(error == PartyStateError::StaleRevision);
}

TEST_CASE("PartyInvitePush round trip dedups by invitation id")
{
    PB::Game::PartyInvitePush push;
    push.set_party_id(42);
    push.set_from_player_id(1001);
    push.set_from_name("队长");
    push.set_from_class_id(1);
    push.set_invitation_id(11);
    push.set_remaining_ms(1234);

    std::string bytes;
    REQUIRE(push.SerializeToString(&bytes));
    PB::Game::PartyInvitePush decoded;
    REQUIRE(decoded.ParseFromString(bytes));
    auto invitation = gameui::invitationFromPush(decoded);
    REQUIRE(invitation);

    PartySession session;
    const auto identity = session.begin(PartyPlayerId{5}, 9001);
    CHECK(session.receiveInvitation(identity, *invitation));
    CHECK(session.invitation()->invitationId == 11);
    CHECK(session.invitation()->remainingMs == 1234);
    // 同一编号的重复推送拒收。
    CHECK_FALSE(session.receiveInvitation(identity, *invitation));
}

TEST_CASE("PartyJoinRequestPush round trip feeds the captain queue")
{
    PartySession session;
    const auto identity = session.begin(PartyPlayerId{1001}, 9001);

    // 先落库队长身份的队伍快照，再收申请。
    PB::Game::PartyStatePush state;
    state.set_party_id(42);
    state.set_revision(7);
    state.set_leader_player_id(1001);
    state.set_name("冒险小队");
    addMember(state, 1001, "队长", 0);
    PartyStateError error = PartyStateError::None;
    CHECK(roundTrip(state, session, error));

    PB::Game::PartyJoinRequestPush push;
    push.set_party_id(42);
    push.set_requester_player_id(2001);
    push.set_requester_name("申请者");
    push.set_requester_class_id(2);
    push.set_requester_level(55);
    push.set_request_id(50);
    push.set_remaining_ms(4321);

    std::string bytes;
    REQUIRE(push.SerializeToString(&bytes));
    PB::Game::PartyJoinRequestPush decoded;
    REQUIRE(decoded.ParseFromString(bytes));
    auto request = gameui::joinRequestFromPush(decoded);
    REQUIRE(request);

    CHECK(session.receiveJoinRequest(identity, *request));
    CHECK(session.joinRequests().size() == 1);
    CHECK(session.joinRequests().front().applicant.playerId == PartyPlayerId{2001});
    CHECK(session.joinRequests().front().remainingMs == 4321);
    // 重复编号拒收。
    CHECK_FALSE(session.receiveJoinRequest(identity, *request));
}

TEST_CASE("PartyDungeonStartPush wire validation")
{
    SUBCASE("valid launch keeps roster and class ids aligned")
    {
        PB::Game::PartyDungeonStartPush push;
        push.set_battle_id(9);
        push.set_room_id(77);
        push.set_copy_id(12);
        push.set_party_dungeon_id(3);
        auto* first = push.add_roster();
        first->set_player_id(1001);
        first->set_name("队长");
        first->set_slot(0);
        first->set_class_id(1);
        first->set_online(true);
        auto* second = push.add_roster();
        second->set_player_id(1002);
        second->set_name("队员");
        second->set_slot(1);
        second->set_class_id(2);
        second->set_online(true);
        push.add_class_ids(1);
        push.add_class_ids(2);

        std::string bytes;
        REQUIRE(push.SerializeToString(&bytes));
        PB::Game::PartyDungeonStartPush decoded;
        REQUIRE(decoded.ParseFromString(bytes));
        auto launch = gameui::dungeonLaunchFromPush(decoded);
        REQUIRE(launch);
        CHECK(launch->battleId == 9);
        CHECK(launch->roomId == 77);
        CHECK(launch->copyId == 12);
        CHECK(launch->partyDungeonId == 3);
        REQUIRE(launch->roster.size() == 2);
        CHECK(launch->roster[0].slot == 0);
        CHECK(launch->roster[1].slot == 1);
        REQUIRE(launch->classIds.size() == 2);
        CHECK(launch->classIds[0] == 1);
        CHECK(launch->classIds[1] == 2);
    }
    SUBCASE("class ids shorter than the roster are rejected")
    {
        PB::Game::PartyDungeonStartPush push;
        push.set_battle_id(9);
        push.set_room_id(77);
        push.set_copy_id(12);
        push.set_party_dungeon_id(3);
        push.add_roster()->set_player_id(1001);
        push.add_roster()->set_player_id(1002);
        push.add_class_ids(1);

        auto launch = gameui::dungeonLaunchFromPush(push);
        CHECK_FALSE(launch);
    }
    SUBCASE("missing run identity is rejected")
    {
        PB::Game::PartyDungeonStartPush push;
        push.set_battle_id(9);
        push.set_room_id(77);
        push.set_copy_id(12);
        push.add_roster()->set_player_id(1001);
        push.add_class_ids(1);

        CHECK_FALSE(gameui::dungeonLaunchFromPush(push));
    }
}

TEST_CASE("browse summary and nearby player decode")
{
    PB::Game::PartySummary summary;
    summary.set_party_id(42);
    summary.set_name("冒险小队");
    summary.set_leader_player_id(1001);
    summary.set_leader_name("队长");
    summary.set_member_count(2);
    summary.set_revision(7);
    auto decoded = gameui::summaryFromProto(summary);
    REQUIRE(decoded);
    CHECK(decoded->memberCount == 2);
    CHECK(decoded->leaderName == "队长");
    CHECK(decoded->inDungeon == false);

    PB::Game::PartyMemberInfo player;
    player.set_player_id(2001);
    player.set_name("同城玩家");
    player.set_class_id(2);
    player.set_online(true);
    player.set_level(55);
    auto eligible = gameui::eligibleFromMember(player);
    REQUIRE(eligible);
    CHECK(eligible->displayName == "同城玩家");
    CHECK(eligible->level == 55);

    PB::Game::PartyMemberInfo unnamed;
    unnamed.set_player_id(2002);
    CHECK_FALSE(gameui::eligibleFromMember(unnamed));
}

TEST_CASE("PartyDungeonLedger starts each battle once and returns each run once")
{
    gameui::PartyDungeonLedger ledger;
    CHECK(ledger.tryStart(9, 3, 12));
    CHECK_FALSE(ledger.tryStart(9, 4, 12));
    CHECK(ledger.started(9));
    CHECK_FALSE(ledger.started(10));

    // 错配的运行标识拒收；正确配对受理一次后关闭。
    CHECK_FALSE(ledger.acceptReturn(9, 4, 12));
    CHECK_FALSE(ledger.acceptReturn(9, 3, 13));
    CHECK(ledger.acceptReturn(9, 3, 12));
    CHECK_FALSE(ledger.acceptReturn(9, 3, 12));
    // 从未启动过的 battle 不受理返城。
    CHECK_FALSE(ledger.acceptReturn(10, 3, 12));
}

TEST_CASE("response-shaped PartyInfo decode rejects zero revision and orders members")
{
    PB::Game::PartyInfo info;
    info.set_party_id(43);
    info.set_name("新队伍");
    info.set_leader_player_id(3001);
    info.set_revision(2);
    auto* first = info.add_members();
    first->set_player_id(3001);
    first->set_name("队长");
    first->set_slot(1);
    auto* second = info.add_members();
    second->set_player_id(3002);
    second->set_name("队员");
    second->set_slot(0);

    auto state = gameui::partyStateFromInfo(info);
    REQUIRE(state);
    CHECK(state->members[0].slot == 0);
    CHECK(state->members[1].slot == 1);

    PB::Game::PartyInfo invalid;
    invalid.set_party_id(44);
    invalid.set_name("坏队伍");
    invalid.set_leader_player_id(3001);
    auto* member = invalid.add_members();
    member->set_player_id(3001);
    member->set_name("队长");
    CHECK_FALSE(gameui::partyStateFromInfo(invalid));
}
