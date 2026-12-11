#include "doctest.h"

#include "ui/party/PartyPermissions.h"
#include "ui/party/PartySession.h"
#include "ui/party/PartyStore.h"

namespace
{
using gameui::kPartyCapacity;
using gameui::PartyActionDisposition;
using gameui::PartyActionKind;
using gameui::PartyActionResult;
using gameui::PartyId;
using gameui::PartyInvitation;
using gameui::PartyJoinRequest;
using gameui::PartyMemberState;
using gameui::PartyPlayerId;
using gameui::PartySession;
using gameui::PartySessionIdentity;
using gameui::PartyState;
using gameui::PartyStateError;

PartyMemberState member(std::int64_t playerId, const char* name, std::int32_t slot)
{
    return PartyMemberState{PartyPlayerId{playerId}, name, 1, 60, slot};
}

PartyState makeParty(std::uint64_t revision = 7, std::uint64_t partyId = 42)
{
    return PartyState{PartyId{partyId}, PartyPlayerId{1001},
                      {member(1001, "队长", 0), member(1002, "队员", 1)},
                      "冒险小队", revision, false};
}

PartyInvitation makeInvitation(std::uint64_t id)
{
    return PartyInvitation{id, PartyId{42}, PartyPlayerId{1001}, "队长", 1, 30000};
}

PartyJoinRequest makeJoinRequest(std::uint64_t id)
{
    return PartyJoinRequest{id, PartyId{42}, member(2001, "申请者", 0), 30000};
}
}  // namespace

TEST_CASE("PartyStore accepts server snapshots and rejects malformed ones atomically")
{
    gameui::PartyStore store;
    PartyStateError error = PartyStateError::MissingRevision;

    CHECK(store.replace(makeParty(), error));
    CHECK(error == PartyStateError::None);
    CHECK(store.state().name == "冒险小队");
    CHECK(gameui::partyActive(store.state()));

    SUBCASE("missing revision")
    {
        auto state = makeParty(0);
        CHECK_FALSE(store.replace(std::move(state), error));
        CHECK(error == PartyStateError::MissingRevision);
    }
    SUBCASE("capacity above 4")
    {
        auto state = makeParty();
        for (std::int32_t slot = 2; slot < 5; ++slot)
            state.members.push_back(member(1000 + slot, "成员", slot));
        CHECK(state.members.size() == kPartyCapacity + 1);
        CHECK_FALSE(store.replace(std::move(state), error));
        CHECK(error == PartyStateError::CapacityExceeded);
    }
    SUBCASE("duplicate member")
    {
        auto state = makeParty();
        state.members[1].playerId = PartyPlayerId{1001};
        CHECK_FALSE(store.replace(std::move(state), error));
        CHECK(error == PartyStateError::DuplicatePlayer);
    }
    SUBCASE("missing leader")
    {
        auto state = makeParty();
        state.leaderPlayerId = PartyPlayerId{9999};
        CHECK_FALSE(store.replace(std::move(state), error));
        CHECK(error == PartyStateError::MissingLeader);
    }
    SUBCASE("empty name")
    {
        auto state = makeParty();
        state.name.clear();
        CHECK_FALSE(store.replace(std::move(state), error));
        CHECK(error == PartyStateError::InvalidName);
    }
    SUBCASE("negative or duplicate slots")
    {
        auto state = makeParty();
        state.members[1].slot = -1;
        CHECK_FALSE(store.replace(std::move(state), error));
        CHECK(error == PartyStateError::MemberSlotInvalid);

        auto dup = makeParty(8);
        dup.members[1].slot = 0;
        CHECK_FALSE(store.replace(std::move(dup), error));
        CHECK(error == PartyStateError::MemberSlotInvalid);
    }
    SUBCASE("stale revision")
    {
        auto state = makeParty(6);
        CHECK_FALSE(store.replace(std::move(state), error));
        CHECK(error == PartyStateError::StaleRevision);
    }
    SUBCASE("conflicting equal revision")
    {
        auto state = makeParty(7);
        state.members[1].displayName = "改名";
        CHECK_FALSE(store.replace(std::move(state), error));
        CHECK(error == PartyStateError::ConflictingRevision);
    }
    SUBCASE("identical equal revision replays as no-op")
    {
        auto state = makeParty(7);
        CHECK(store.replace(std::move(state), error));
        CHECK(error == PartyStateError::None);
    }
    SUBCASE("tombstone keeps party_id at higher revision and rejects older snapshots")
    {
        auto tombstone = makeParty(8);
        tombstone.members.clear();
        tombstone.leaderPlayerId = {};
        tombstone.name.clear();
        CHECK(store.replace(std::move(tombstone), error));
        CHECK(error == PartyStateError::None);
        // 墓碑保留 party_id 但不再呈现成员关系。
        CHECK_FALSE(gameui::partyActive(store.state()));
        CHECK(store.state().partyId == PartyId{42});

        CHECK(gameui::partyCanStartDungeon(store.state(), PartyPlayerId{1001}));
        CHECK_FALSE(gameui::partyCanStartDungeon(store.state(), PartyPlayerId{}));
        auto staleDungeonFlag = store.state();
        staleDungeonFlag.inDungeon = true;
        CHECK_FALSE(gameui::partyCanStartDungeon(staleDungeonFlag, PartyPlayerId{1001}));

        // 迟到的旧成员快照（同队更低修订）被水位拦截。
        auto stale = makeParty(7);
        CHECK_FALSE(store.replace(std::move(stale), error));
        CHECK(error == PartyStateError::StaleRevision);
    }
    SUBCASE("switching parties does not inherit the old watermark")
    {
        // 离开 42 号队后加入 43 号队：修订号按队伍独立，新队修订 1 应被接受。
        auto tombstone = makeParty(8);
        tombstone.members.clear();
        CHECK(store.replace(std::move(tombstone), error));
        auto next = makeParty(1, 43);
        CHECK(store.replace(std::move(next), error));
        CHECK(error == PartyStateError::None);
        CHECK(store.state().partyId == PartyId{43});
        // 旧队墓碑只能推进旧队水位，不能抹掉当前成员或开放单人入口。
        auto lateTombstone = makeParty(9, 42);
        lateTombstone.members.clear();
        CHECK(store.replace(std::move(lateTombstone), error));
        CHECK(store.state().partyId == PartyId{43});
        CHECK(gameui::partyActive(store.state()));
        CHECK_FALSE(gameui::partyCanStartDungeon(store.state(), PartyPlayerId{1002}));
    }

    // 失败的替换一律不改变当前快照；各子例的终态由分支自身断言。
}

TEST_CASE("PartySession invalidates stale pushes and maintains queues per identity")
{
    PartySession session;
    PartyStateError error = PartyStateError::None;

    SUBCASE("identity mismatch drops everything")
    {
        const PartySessionIdentity identity = session.begin(PartyPlayerId{5}, 9001);
        CHECK(session.matches(identity));
        CHECK_FALSE(session.receiveState({}, makeParty(), error));
        CHECK_FALSE(session.receiveInvitation({}, makeInvitation(1)));
        CHECK_FALSE(session.receiveJoinRequest({}, makeJoinRequest(1)));
        CHECK(session.state().partyId == PartyId{});
        CHECK_FALSE(session.invitation().has_value());
    }

    SUBCASE("relogin invalidates old identity but keeps a fresh one usable")
    {
        const PartySessionIdentity first = session.begin(PartyPlayerId{5}, 9001);
        CHECK(session.receiveState(first, makeParty(), error));
        CHECK(session.state().partyId == PartyId{42});

        session.clear();
        CHECK_FALSE(session.matches(first));
        CHECK(session.state().partyId == PartyId{});

        const PartySessionIdentity second = session.begin(PartyPlayerId{5}, 9002);
        CHECK(session.matches(second));
        CHECK(session.receiveState(second, makeParty(8), error));
        CHECK(session.state().revision == 8);
    }

    SUBCASE("invitation dedup and dismissal")
    {
        const PartySessionIdentity identity = session.begin(PartyPlayerId{5}, 9001);
        CHECK(session.receiveInvitation(identity, makeInvitation(11)));
        CHECK(session.invitation()->invitationId == 11);

        // 同一编号只弹一次；不同编号可再入并替换当前展示。
        CHECK_FALSE(session.receiveInvitation(identity, makeInvitation(11)));
        CHECK(session.receiveInvitation(identity, makeInvitation(12)));
        CHECK(session.invitation()->invitationId == 12);

        CHECK(session.dismissInvitation(identity, 12));
        CHECK_FALSE(session.invitation().has_value());
        CHECK_FALSE(session.dismissInvitation(identity, 12));

        // 已见过的旧编号即使再次下发也不再弹窗；全新编号可重新入会。
        CHECK_FALSE(session.receiveInvitation(identity, makeInvitation(11)));
        CHECK(session.receiveInvitation(identity, makeInvitation(10)));
    }

    SUBCASE("self and in-party invitations are rejected")
    {
        const PartySessionIdentity identity = session.begin(PartyPlayerId{5}, 9001);
        auto self = makeInvitation(30);
        self.inviterPlayerId = PartyPlayerId{5};
        CHECK_FALSE(session.receiveInvitation(identity, self));

        CHECK(session.receiveState(identity, makeParty(), error));
        CHECK_FALSE(session.receiveInvitation(identity, makeInvitation(31)));
    }

    SUBCASE("captain-only join request queue with dedup and resolution")
    {
        const PartySessionIdentity identity = session.begin(PartyPlayerId{1001}, 9001);
        CHECK(session.receiveState(identity, makeParty(), error));

        CHECK(session.receiveJoinRequest(identity, makeJoinRequest(50)));
        CHECK(session.receiveJoinRequest(identity, makeJoinRequest(51)));
        // 重复编号拒收。
        CHECK_FALSE(session.receiveJoinRequest(identity, makeJoinRequest(50)));
        CHECK(session.joinRequests().size() == 2);

        CHECK(session.resolveJoinRequest(identity, 50));
        CHECK(session.joinRequests().size() == 1);
        CHECK(session.joinRequests().front().requestId == 51);
    }

    SUBCASE("non-captain members never collect a queue")
    {
        const PartySessionIdentity identity = session.begin(PartyPlayerId{1002}, 9001);
        CHECK(session.receiveState(identity, makeParty(), error));
        CHECK_FALSE(session.receiveJoinRequest(identity, makeJoinRequest(60)));
        CHECK(session.joinRequests().empty());
    }

    SUBCASE("queue is reconciled away on captain change, dungeon entry and tombstone")
    {
        const PartySessionIdentity identity = session.begin(PartyPlayerId{1001}, 9001);
        CHECK(session.receiveState(identity, makeParty(), error));
        CHECK(session.receiveJoinRequest(identity, makeJoinRequest(70)));
        CHECK(session.receiveJoinRequest(identity, makeJoinRequest(71)));

        // 换队长：旧队列立即作废。
        auto transferred = makeParty(8);
        transferred.leaderPlayerId = PartyPlayerId{1002};
        CHECK(session.receiveState(identity, std::move(transferred), error));
        CHECK(session.joinRequests().empty());

        // 再次确认队长身份后才可重新收集。
        CHECK(session.receiveState(identity, makeParty(9), error));
        CHECK(session.receiveJoinRequest(identity, makeJoinRequest(72)));
        CHECK(session.joinRequests().size() == 1);

        // 进副本：审批暂停，队列作废。
        auto busy = makeParty(10);
        busy.inDungeon = true;
        CHECK(session.receiveState(identity, std::move(busy), error));
        CHECK(session.joinRequests().empty());
    }

    SUBCASE("joining a party clears the pending invitation")
    {
        const PartySessionIdentity identity = session.begin(PartyPlayerId{5}, 9001);
        CHECK(session.receiveInvitation(identity, makeInvitation(11)));
        CHECK(session.receiveState(identity, makeParty(), error));
        CHECK_FALSE(session.invitation().has_value());
    }

    SUBCASE("pending join tracks the requester's outstanding application")
    {
        const PartySessionIdentity identity = session.begin(PartyPlayerId{5}, 9001);
        session.rememberLeader(identity, PartyId{42}, PartyPlayerId{1001});
        auto token = session.beginJoin(identity, PartyId{42});
        REQUIRE(token != 0);
        CHECK_FALSE(session.acknowledgeAction(identity, token, 88, 30000));
        CHECK(session.pendingJoin()->requestId == 88);
        // 重复设置由服务端回执驱动；旧的未决被覆盖前先经结果消耗。
        session.rememberLeader(identity, PartyId{44}, PartyPlayerId{1002});
        token = session.beginJoin(identity, PartyId{44});
        REQUIRE(token != 0);
        CHECK_FALSE(session.acknowledgeAction(identity, token, 89, 30000));
        CHECK(session.pendingJoin()->requestId == 89);
    }

    SUBCASE("action results toast exactly once per outstanding action")
    {
        const PartySessionIdentity identity = session.begin(PartyPlayerId{1001}, 9001);
        REQUIRE(session.receiveState(identity, makeParty(), error));
        // 与本会话无关的结果一律忽略。
        PartyActionResult stranger;
        stranger.actionId = 99;
        stranger.kind = PartyActionKind::Invitation;
        CHECK(session.receiveActionResult(identity, stranger) == PartyActionDisposition::Ignored);

        // 邀请方：发出的邀请被拒 → 提示一次，重复推送忽略。
        const auto token = session.beginInvitation(identity, PartyPlayerId{2001});
        REQUIRE(token != 0);
        CHECK_FALSE(session.acknowledgeAction(identity, token, 11, 30000));
        PartyActionResult inviteRejected{PartyId{42}, 11, PartyActionKind::Invitation,
                                         PartyPlayerId{2001}, "受邀者", false};
        CHECK(session.receiveActionResult(identity, inviteRejected) == PartyActionDisposition::Rejected);
        CHECK(session.receiveActionResult(identity, inviteRejected) == PartyActionDisposition::Ignored);

        // 申请方：入队申请被拒 → 未决申请清空（详情页回可申请态）。
        const auto requester = session.begin(PartyPlayerId{5}, 9002);
        session.rememberLeader(requester, PartyId{42}, PartyPlayerId{1001});
        const auto join = session.beginJoin(requester, PartyId{42});
        REQUIRE(join != 0);
        CHECK_FALSE(session.acknowledgeAction(requester, join, 88, 30000));
        PartyActionResult joinRejected;
        joinRejected.actionId = 88;
        joinRejected.kind = PartyActionKind::JoinRequest;
        joinRejected.accepted = false;
        joinRejected.partyId = PartyId{42};
        joinRejected.actorPlayerId = PartyPlayerId{1001};
        joinRejected.actorName = "队长";
        CHECK(session.receiveActionResult(requester, joinRejected) == PartyActionDisposition::Rejected);
        CHECK_FALSE(session.pendingJoin().has_value());
        CHECK(session.receiveActionResult(requester, joinRejected) == PartyActionDisposition::Ignored);
    }

    SUBCASE("invalid snapshot leaves state and invitation untouched")
    {
        const PartySessionIdentity identity = session.begin(PartyPlayerId{5}, 9001);
        CHECK(session.receiveState(identity, makeParty(), error));
        auto stale = makeParty(6);
        CHECK_FALSE(session.receiveState(identity, std::move(stale), error));
        CHECK(error == PartyStateError::StaleRevision);
        CHECK(session.state().revision == 7);
    }
}

TEST_CASE("Party permissions are derived from the authoritative snapshot only")
{
    const auto state = makeParty();

    SUBCASE("captain")
    {
        const auto permissions = gameui::partyPermissions(state, PartyPlayerId{1001});
        CHECK(permissions.canInvite);
        CHECK(permissions.canLeave);
        CHECK(permissions.canTransferLeadership);
        CHECK(permissions.canApproveJoin);
        CHECK(permissions.canEnterDungeon);
        CHECK(gameui::canTransferPartyLeadership(state, PartyPlayerId{1001}, PartyPlayerId{1002}));
        CHECK_FALSE(gameui::canTransferPartyLeadership(state, PartyPlayerId{1001}, PartyPlayerId{1001}));
    }
    SUBCASE("member")
    {
        const auto permissions = gameui::partyPermissions(state, PartyPlayerId{1002});
        CHECK_FALSE(permissions.canInvite);
        CHECK(permissions.canLeave);
        CHECK_FALSE(permissions.canTransferLeadership);
        CHECK_FALSE(permissions.canApproveJoin);
        CHECK_FALSE(permissions.canEnterDungeon);
        CHECK_FALSE(gameui::canTransferPartyLeadership(state, PartyPlayerId{1002}, PartyPlayerId{1001}));
    }
    SUBCASE("single member party is legal and remains captain-only entry")
    {
        auto solo = makeParty();
        solo.members.pop_back();
        const auto permissions = gameui::partyPermissions(solo, PartyPlayerId{1001});
        CHECK(permissions.canLeave);
        CHECK(permissions.canEnterDungeon);
        CHECK_FALSE(permissions.canTransferLeadership);
        CHECK_FALSE(gameui::canTransferPartyLeadership(solo, PartyPlayerId{1001}, PartyPlayerId{1002}));
    }
    SUBCASE("outsider")
    {
        const auto permissions = gameui::partyPermissions(state, PartyPlayerId{9999});
        CHECK_FALSE(permissions.canLeave);
        // 非本队玩家不会经这份快照获得组队入口权限；个人入口读自己的空快照。
        CHECK_FALSE(permissions.canEnterDungeon);
    }
    SUBCASE("dungeon in progress freezes entry-side actions")
    {
        auto busy = makeParty();
        busy.inDungeon = true;
        const auto captain = gameui::partyPermissions(busy, PartyPlayerId{1001});
        CHECK_FALSE(captain.canInvite);
        CHECK_FALSE(captain.canEnterDungeon);
        CHECK_FALSE(gameui::canTransferPartyLeadership(busy, PartyPlayerId{1001}, PartyPlayerId{1002}));
    }
    SUBCASE("empty and tombstone snapshots allow solo entry when idle")
    {
        PartyState empty;
        empty.revision = 1;
        CHECK(gameui::partyPermissions(empty, PartyPlayerId{1001}).canEnterDungeon);
        CHECK(gameui::partyCanStartDungeon(empty, PartyPlayerId{1001}));

        auto tombstone = makeParty(8);
        tombstone.members.clear();
        tombstone.name.clear();
        tombstone.leaderPlayerId = {};
        CHECK_FALSE(gameui::partyActive(tombstone));
        CHECK(gameui::partyPermissions(tombstone, PartyPlayerId{1001}).canEnterDungeon);
        CHECK(gameui::partyCanStartDungeon(tombstone, PartyPlayerId{1001}));

        tombstone.inDungeon = true;
        CHECK_FALSE(gameui::partyPermissions(tombstone, PartyPlayerId{1001}).canEnterDungeon);
        CHECK_FALSE(gameui::partyCanStartDungeon(tombstone, PartyPlayerId{1001}));
    }
}

TEST_CASE("Party action results correlate original RPCs in either arrival order")
{
    for (const auto kind : {PartyActionKind::Invitation, PartyActionKind::JoinRequest})
    for (const bool early : {false, true})
    for (const bool accepted : {false, true})
    {
        PartySession session;
        PartyStateError error;
        const auto self = kind == PartyActionKind::Invitation ? PartyPlayerId{1001} : PartyPlayerId{2001};
        const auto actor = kind == PartyActionKind::Invitation ? PartyPlayerId{2001} : PartyPlayerId{1001};
        const auto identity = session.begin(self, 91);
        if (kind == PartyActionKind::Invitation)
            REQUIRE(session.receiveState(identity, makeParty(), error));
        session.rememberLeader(identity, PartyId{42}, PartyPlayerId{1001});
        const auto action = kind == PartyActionKind::Invitation ? session.beginInvitation(identity, actor) :
                                                                 session.beginJoin(identity, PartyId{42});
        REQUIRE(action != 0);
        const PartyActionResult result{PartyId{42}, 99, kind, actor, "操作者", accepted};
        if (early)
        {
            CHECK(session.receiveActionResult(identity, result) == PartyActionDisposition::Ignored);
            CHECK(session.receiveActionResult(identity, result) == PartyActionDisposition::Ignored);
        }
        const auto buffered = session.acknowledgeAction(identity, action, 99, 30000);
        CHECK(buffered.has_value() == early);
        const auto disposition = session.receiveActionResult(identity, buffered ? *buffered : result);
        CHECK(disposition == (accepted ? PartyActionDisposition::Accepted : PartyActionDisposition::Rejected));
        CHECK_FALSE(session.pendingJoin());
        CHECK(session.receiveActionResult(identity, result) == PartyActionDisposition::Ignored);
        CHECK_FALSE(session.acknowledgeAction(identity, action, 99, 30000));
    }
}

TEST_CASE("Party action results reject stale IDs actors parties and identities")
{
    PartySession session;
    const auto identity = session.begin(PartyPlayerId{2001}, 91);
    session.rememberLeader(identity, PartyId{42}, PartyPlayerId{1001});
    const auto action = session.beginJoin(identity, PartyId{42});
    REQUIRE(action != 0);
    PartyActionResult result{PartyId{42}, 99, PartyActionKind::JoinRequest, PartyPlayerId{1001}, "队长", false};
    auto wrong = result;
    wrong.partyId = PartyId{43};
    CHECK(session.receiveActionResult(identity, wrong) == PartyActionDisposition::Ignored);
    wrong = result;
    wrong.actorPlayerId = identity.playerId;
    CHECK(session.receiveActionResult(identity, wrong) == PartyActionDisposition::Ignored);
    wrong = result;
    wrong.actionId = 98;
    CHECK(session.receiveActionResult(identity, wrong) == PartyActionDisposition::Ignored);
    CHECK_FALSE(session.acknowledgeAction(identity, action, 99, 30000));
    REQUIRE(session.pendingJoin());
    CHECK(session.receiveActionResult(identity, wrong) == PartyActionDisposition::Ignored);
    CHECK(session.receiveActionResult(identity, result) == PartyActionDisposition::Rejected);
    const auto sequence = session.changeSequence();
    CHECK(session.receiveActionResult(identity, result) == PartyActionDisposition::Ignored);
    CHECK(session.changeSequence() == sequence);
    const auto next = session.begin(PartyPlayerId{2001}, 92);
    session.rememberLeader(next, PartyId{42}, PartyPlayerId{1001});
    const auto nextAction = session.beginJoin(next, PartyId{42});
    REQUIRE(nextAction != 0);
    CHECK(session.receiveActionResult(identity, result) == PartyActionDisposition::Ignored);
    CHECK_FALSE(session.acknowledgeAction(identity, nextAction, 99, 30000));
    // 旧推送即使用当前身份入站，也必须匹配当前 RPC 的新编号。
    CHECK(session.receiveActionResult(next, result) == PartyActionDisposition::Ignored);
    CHECK_FALSE(session.acknowledgeAction(next, nextAction, 100, 30000));
    REQUIRE(session.pendingJoin());
    CHECK(session.pendingJoin()->requestId == 100);
}

TEST_CASE("Party join snapshot before acknowledgment never resurrects pending UI")
{
    for (const bool resultFirst : {false, true})
    {
        PartySession session;
        const auto identity = session.begin(PartyPlayerId{1002}, 91);
        session.rememberLeader(identity, PartyId{42}, PartyPlayerId{1001});
        const auto action = session.beginJoin(identity, PartyId{42});
        REQUIRE(action != 0);
        const PartyActionResult result{PartyId{42}, 99, PartyActionKind::JoinRequest,
                                      PartyPlayerId{1001}, "队长", true};
        if (resultFirst)
            CHECK(session.receiveActionResult(identity, result) == PartyActionDisposition::Ignored);
        PartyStateError error;
        REQUIRE(session.receiveState(identity, makeParty(), error));
        const auto afterSnapshot = session.changeSequence();
        const auto buffered = session.acknowledgeAction(identity, action, 99, 30000);
        CHECK_FALSE(session.pendingJoin());
        CHECK(session.changeSequence() > afterSnapshot);
        CHECK(session.receiveActionResult(identity, buffered ? *buffered : result) == PartyActionDisposition::Accepted);
        CHECK_FALSE(session.pendingJoin());
        CHECK(gameui::partyActive(session.state()));
    }
}

TEST_CASE("Party rejected or superseded RPC cannot validate an early action result")
{
    PartySession session;
    const auto identity = session.begin(PartyPlayerId{2001}, 91);
    session.rememberLeader(identity, PartyId{42}, PartyPlayerId{1001});
    const PartyActionResult result{PartyId{42}, 99, PartyActionKind::JoinRequest,
                                  PartyPlayerId{1001}, "队长", false};
    const auto first = session.beginJoin(identity, PartyId{42});
    REQUIRE(first != 0);
    CHECK(session.receiveActionResult(identity, result) == PartyActionDisposition::Ignored);
    CHECK_FALSE(session.acknowledgeAction(identity, first, 0, 0));
    CHECK(session.receiveActionResult(identity, result) == PartyActionDisposition::Ignored);
    CHECK_FALSE(session.pendingJoin());
    const auto second = session.beginJoin(identity, PartyId{42});
    REQUIRE(second != 0);
    session.rememberLeader(identity, PartyId{43}, PartyPlayerId{1002});
    const auto third = session.beginJoin(identity, PartyId{43});
    REQUIRE(third != 0);
    const auto before = session.changeSequence();
    CHECK_FALSE(session.acknowledgeAction(identity, second, 100, 30000));
    CHECK(session.changeSequence() > before);
    CHECK_FALSE(session.pendingJoin());
    CHECK_FALSE(session.acknowledgeAction(identity, third, 101, 30000));
    REQUIRE(session.pendingJoin());
    CHECK(session.pendingJoin()->requestId == 101);
    CHECK(session.receiveActionResult(identity, result) == PartyActionDisposition::Ignored);
}

TEST_CASE("Party late cross-party tombstones cannot remove current membership")
{
    gameui::PartyStore store;
    PartyStateError error;
    REQUIRE(store.replace(makeParty(7, 42), error));
    auto left = makeParty(8, 42);
    left.members.clear();
    REQUIRE(store.replace(left, error));
    REQUIRE(store.replace(makeParty(1, 43), error));
    left.revision = 9;
    CHECK(store.replace(left, error));
    CHECK(store.state().partyId == PartyId{43});
    CHECK(gameui::partyActive(store.state()));
    CHECK_FALSE(store.replace(makeParty(8, 42), error));
    CHECK(store.state().partyId == PartyId{43});
    CHECK_FALSE(store.replace(makeParty(10, 42), error));
    CHECK(store.state().partyId == PartyId{43});
}

TEST_CASE("Party invitation status projects sending acknowledged pending and expiry without UI timers")
{
    using gameui::PartyInvitationStatus;
    PartySession session;
    const auto identity = session.begin(PartyPlayerId{1001}, 91);
    PartyStateError error;
    REQUIRE(session.receiveState(identity, makeParty(), error));
    const PartyPlayerId target{2001};
    const auto initialSequence = session.changeSequence();
    CHECK(session.invitationStatus(target) == PartyInvitationStatus::Available);
    const auto token = session.beginInvitation(identity, target);
    REQUIRE(token != 0);
    CHECK(session.changeSequence() > initialSequence);
    CHECK(session.invitationStatus(target) == PartyInvitationStatus::Sending);
    CHECK(session.beginInvitation(identity, target) == 0);
    const auto sendingSequence = session.changeSequence();
    CHECK(session.invitationStatus(target) == PartyInvitationStatus::Sending);
    CHECK(session.changeSequence() == sendingSequence);
    REQUIRE_FALSE(session.acknowledgeAction(identity, token, 88, 1234));
    CHECK(session.changeSequence() > sendingSequence);
    CHECK(session.invitationStatus(target) == PartyInvitationStatus::Pending);
    const auto pendingSequence = session.changeSequence();
    session.advanceTime(1233);
    CHECK(session.invitationStatus(target) == PartyInvitationStatus::Pending);
    CHECK(session.changeSequence() == pendingSequence);
    CHECK_FALSE(session.acknowledgeAction(identity, token, 88, 30000));
    const auto beforeExpiry = session.changeSequence();
    session.advanceTime(1);
    CHECK(session.invitationStatus(target) == PartyInvitationStatus::Available);
    CHECK(session.changeSequence() > beforeExpiry);
    const PartyActionResult late{PartyId{42}, 88, PartyActionKind::Invitation, target, "target", true};
    CHECK(session.receiveActionResult(identity, late) == PartyActionDisposition::Ignored);
    const auto retry = session.beginInvitation(identity, target);
    REQUIRE(retry != 0);
    CHECK(session.invitationStatus(target) == PartyInvitationStatus::Sending);
    CHECK_FALSE(session.acknowledgeAction(identity, token, 88, 30000));
    CHECK(session.invitationStatus(target) == PartyInvitationStatus::Sending);
    CHECK_FALSE(session.acknowledgeAction(identity, retry, 89, 2000));
    CHECK(session.invitationStatus(target) == PartyInvitationStatus::Pending);
    CHECK(session.receiveActionResult(identity, late) == PartyActionDisposition::Ignored);
    auto current = late;
    current.actionId = 89;
    CHECK(session.receiveActionResult(identity, current) == PartyActionDisposition::Accepted);
    CHECK(session.invitationStatus(target) == PartyInvitationStatus::Available);
}

TEST_CASE("Party sending timeout and failed transport cannot resurrect old invitation or join")
{
    for (const bool invitation : {false, true})
    {
        PartySession session;
        const auto identity = session.begin(PartyPlayerId{1001}, 91);
        PartyStateError error;
        if (invitation)
            REQUIRE(session.receiveState(identity, makeParty(), error));
        session.rememberLeader(identity, PartyId{43}, PartyPlayerId{2001});
        const auto start = [&] { return invitation ? session.beginInvitation(identity, PartyPlayerId{2001}) :
                                                   session.beginJoin(identity, PartyId{43}); };
        const auto token = start();
        REQUIRE(token != 0);
        const PartyActionResult early{PartyId{invitation ? 42u : 43u}, 88,
            invitation ? PartyActionKind::Invitation : PartyActionKind::JoinRequest, PartyPlayerId{2001}, "actor", false};
        CHECK(session.receiveActionResult(identity, early) == PartyActionDisposition::Ignored);
        const auto beforeExpiry = session.changeSequence();
        session.advanceTime(10000);
        CHECK(session.changeSequence() > beforeExpiry);
        CHECK_FALSE(session.pendingJoin());
        const auto retry = start();
        REQUIRE(retry != 0);
        CHECK_FALSE(session.acknowledgeAction(identity, token, 88, 30000));
        CHECK(session.receiveActionResult(identity, early) == PartyActionDisposition::Ignored);
        CHECK_FALSE(session.acknowledgeAction(identity, retry, 0, 0));
        CHECK_FALSE(session.pendingJoin());
        CHECK(session.invitationStatus(PartyPlayerId{2001}) == gameui::PartyInvitationStatus::Available);
        REQUIRE(start() != 0);
    }
}

TEST_CASE("Party pending join expires then retries same party and accepts the new captain outcome")
{
    for (const bool early : {false, true})
    for (const bool accepted : {false, true})
    {
        PartySession session;
        const auto identity = session.begin(PartyPlayerId{2001}, 91);
        session.rememberLeader(identity, PartyId{42}, PartyPlayerId{1001});
        const auto first = session.beginJoin(identity, PartyId{42});
        REQUIRE(first != 0);
        CHECK_FALSE(session.acknowledgeAction(identity, first, 88, 500));
        REQUIRE(session.pendingJoin());
        CHECK(session.beginJoin(identity, PartyId{42}) == 0);
        session.advanceTime(499);
        REQUIRE(session.pendingJoin());
        CHECK(session.pendingJoin()->remainingMs == 1);
        const auto beforeExpiry = session.changeSequence();
        session.advanceTime(1);
        CHECK_FALSE(session.pendingJoin());
        CHECK(session.changeSequence() > beforeExpiry);
        const auto retry = session.beginJoin(identity, PartyId{42});
        REQUIRE(retry != 0);
        const PartyActionResult stale{PartyId{42}, 88, PartyActionKind::JoinRequest, PartyPlayerId{1002}, "new captain", false};
        CHECK(session.receiveActionResult(identity, stale) == PartyActionDisposition::Ignored);
        auto result = stale;
        result.actionId = 89;
        result.accepted = accepted;
        if (early)
            CHECK(session.receiveActionResult(identity, result) == PartyActionDisposition::Ignored);
        const auto buffered = session.acknowledgeAction(identity, retry, 89, 2000);
        CHECK(buffered.has_value() == early);
        CHECK(session.receiveActionResult(identity, buffered ? *buffered : result) ==
              (accepted ? PartyActionDisposition::Accepted : PartyActionDisposition::Rejected));
        CHECK_FALSE(session.pendingJoin());
        CHECK(session.receiveActionResult(identity, result) == PartyActionDisposition::Ignored);
    }
}

TEST_CASE("Party new captain receives replayed pending request with server remaining lifetime")
{
    PartySession captain;
    const auto identity = captain.begin(PartyPlayerId{1002}, 91);
    PartyStateError error;
    REQUIRE(captain.receiveState(identity, makeParty(), error));
    auto request = makeJoinRequest(99);
    request.remainingMs = 321;
    CHECK_FALSE(captain.receiveJoinRequest(identity, request));
    auto transferred = makeParty(8);
    transferred.leaderPlayerId = PartyPlayerId{1002};
    REQUIRE(captain.receiveState(identity, transferred, error));
    const auto beforeReplay = captain.changeSequence();
    REQUIRE(captain.receiveJoinRequest(identity, request));
    CHECK(captain.changeSequence() > beforeReplay);
    REQUIRE(captain.joinRequests().size() == 1);
    CHECK(captain.joinRequests().front().remainingMs == 321);
    captain.advanceTime(320);
    CHECK_FALSE(captain.receiveJoinRequest(identity, request));
    CHECK(captain.joinRequests().front().remainingMs == 1);
    captain.advanceTime(1);
    CHECK(captain.joinRequests().empty());
    CHECK_FALSE(captain.receiveJoinRequest(identity, request));
}

TEST_CASE("Party resolved captain request stays tombstoned across handoff until identity reset")
{
    PartySession session;
    const auto identity = session.begin(PartyPlayerId{1001}, 91);
    PartyStateError error;
    REQUIRE(session.receiveState(identity, makeParty(), error));
    auto request = makeJoinRequest(99);
    request.remainingMs = 1000;
    REQUIRE(session.receiveJoinRequest(identity, request));
    REQUIRE(session.resolveJoinRequest(identity, request.requestId));
    CHECK_FALSE(session.receiveJoinRequest(identity, request));

    auto transferred = makeParty(8);
    transferred.leaderPlayerId = PartyPlayerId{1002};
    REQUIRE(session.receiveState(identity, transferred, error));
    session.advanceTime(100);
    REQUIRE(session.receiveState(identity, makeParty(9), error));
    CHECK_FALSE(session.receiveJoinRequest(identity, request));
    CHECK(session.joinRequests().empty());

    const auto next = session.begin(PartyPlayerId{1001}, 92);
    REQUIRE(session.receiveState(next, makeParty(), error));
    CHECK_FALSE(session.receiveJoinRequest(identity, request));
    REQUIRE(session.receiveJoinRequest(next, request));
    REQUIRE(session.joinRequests().size() == 1);
    CHECK(session.joinRequests().front().remainingMs == 1000);
    session.advanceTime(1000);
    CHECK(session.joinRequests().empty());
    CHECK_FALSE(session.receiveJoinRequest(next, request));
}

TEST_CASE("Party dungeon participation is identity and run scoped through individual leave and return")
{
    PartySession session;
    const auto identity = session.begin(PartyPlayerId{1001}, 91);
    REQUIRE(session.startDungeon(identity, 71, 9001, 101));
    REQUIRE(session.dungeonParticipation());
    CHECK(session.dungeonParticipation()->battleId == 71);
    CHECK(session.dungeonParticipation()->runId == 9001);
    CHECK(session.dungeonParticipation()->copyId == 101);
    CHECK_FALSE(session.startDungeon(identity, 72, 9002, 101));
    CHECK_FALSE(session.acceptDungeonReturn(identity, 71, 9002, 101));
    CHECK(session.acceptDungeonReturn(identity, 71, 9001, 101));
    CHECK_FALSE(session.dungeonParticipation());
    CHECK_FALSE(session.acceptDungeonReturn(identity, 71, 9001, 101));

    const auto nextIdentity = session.begin(PartyPlayerId{1001}, 92);
    REQUIRE(session.startDungeon(nextIdentity, 73, 9003, 102));
    CHECK_FALSE(session.acceptDungeonReturn(identity, 73, 9003, 102));
    CHECK(session.dungeonParticipation()->battleId == 73);
}

TEST_CASE("Party offline profile stays in stable slot and reconnect never locally reclaims captain")
{
    PartySession session;
    const auto identity = session.begin(PartyPlayerId{1001}, 91);
    PartyStateError error;
    auto original = makeParty();
    original.members[0].professionId = 13;
    original.members[1].professionId = 24;
    REQUIRE(session.receiveState(identity, original, error));
    REQUIRE(session.startDungeon(identity, 71, 9001, 101));
    auto offline = original;
    offline.revision = 8;
    offline.inDungeon = true;
    offline.members[0].online = false;
    offline.leaderPlayerId = PartyPlayerId{1002};
    REQUIRE(session.receiveState(identity, offline, error));
    REQUIRE(session.state().members.size() == 2);
    CHECK(session.state().members[0].slot == 0);
    CHECK(session.state().members[0].displayName == original.members[0].displayName);
    CHECK(session.state().members[0].classId == original.members[0].classId);
    CHECK(session.state().members[0].professionId == 13);
    CHECK(session.state().leaderPlayerId == PartyPlayerId{1002});
    CHECK_FALSE(gameui::partyCanStartDungeon(session.state(), PartyPlayerId{1002}));
    CHECK_FALSE(gameui::partyCanRecruit(session.state(), PartyPlayerId{1002}));
    CHECK(gameui::partyCanKickOffline(session.state(), PartyPlayerId{1002}, PartyPlayerId{1001}));
    CHECK_FALSE(gameui::partyCanKickOffline(session.state(), PartyPlayerId{1001}, PartyPlayerId{1002}));

    auto idleWithOffline = offline;
    idleWithOffline.inDungeon = false;
    idleWithOffline.revision = 9;
    REQUIRE(session.receiveState(identity, idleWithOffline, error));
    CHECK_FALSE(gameui::partyCanStartDungeon(session.state(), PartyPlayerId{1002}));
    auto returned = idleWithOffline;
    returned.revision = 10;
    returned.members[0].online = true;
    REQUIRE(session.receiveState(identity, returned, error));
    CHECK(session.state().leaderPlayerId == PartyPlayerId{1002});
    CHECK_FALSE(gameui::partyCanStartDungeon(session.state(), PartyPlayerId{1001}));
    CHECK(gameui::partyCanStartDungeon(session.state(), PartyPlayerId{1002}));
    CHECK_FALSE(session.startDungeon(identity, 72, 9002, 101));
    CHECK_FALSE(session.receiveState(identity, original, error));
    CHECK(session.state().leaderPlayerId == PartyPlayerId{1002});
    CHECK(session.acceptDungeonReturn(identity, 71, 9001, 101));
    CHECK_FALSE(session.dungeonParticipation());
}

TEST_CASE("Party individual leave error retries and personal return survives membership tombstone")
{
    PartySession leaving;
    PartySession remaining;
    const auto a = leaving.begin(PartyPlayerId{1001}, 91);
    const auto b = remaining.begin(PartyPlayerId{1002}, 92);
    PartyStateError error;
    REQUIRE(leaving.receiveState(a, makeParty(), error));
    REQUIRE(remaining.receiveState(b, makeParty(), error));
    REQUIRE(leaving.startDungeon(a, 71, 9001, 101));
    REQUIRE(remaining.startDungeon(b, 71, 9001, 101));
    const auto before = leaving.changeSequence();
    REQUIRE(leaving.requestDungeonLeave(a, 71));
    CHECK(leaving.changeSequence() > before);
    CHECK_FALSE(leaving.requestDungeonLeave(a, 71));
    REQUIRE(leaving.dungeonParticipation());
    CHECK(leaving.dungeonParticipation()->leavePending);
    leaving.cancelDungeonLeave(a, 70);
    CHECK(leaving.dungeonParticipation()->leavePending);
    leaving.cancelDungeonLeave(a, 71);
    CHECK_FALSE(leaving.dungeonParticipation()->leavePending);
    REQUIRE(leaving.requestDungeonLeave(a, 71));
    auto tombstone = makeParty(8);
    tombstone.members.clear();
    tombstone.leaderPlayerId = {};
    REQUIRE(leaving.receiveState(a, tombstone, error));
    CHECK_FALSE(gameui::partyActive(leaving.state()));
    REQUIRE(leaving.dungeonParticipation());
    CHECK_FALSE(leaving.acceptDungeonReturn(a, 71, 9002, 101));
    CHECK_FALSE(leaving.acceptDungeonReturn(a, 71, 9001, 102));
    CHECK_FALSE(leaving.acceptDungeonReturn({}, 71, 9001, 101));
    CHECK(leaving.acceptDungeonReturn(a, 71, 9001, 101));
    CHECK_FALSE(leaving.acceptDungeonReturn(a, 71, 9001, 101));
    leaving.cancelDungeonLeave(a, 71);
    CHECK_FALSE(leaving.dungeonParticipation());
    REQUIRE(remaining.dungeonParticipation());
    CHECK(remaining.dungeonParticipation()->battleId == 71);
    CHECK(remaining.acceptDungeonReturn(b, 71, 9001, 101));
}

TEST_CASE("Party all-offline authority tombstone cannot be resurrected by stale profile push")
{
    PartySession session;
    const auto identity = session.begin(PartyPlayerId{1002}, 91);
    PartyStateError error;
    auto current = makeParty();
    REQUIRE(session.receiveState(identity, current, error));
    auto invalid = current;
    invalid.revision = 8;
    invalid.members[0].online = false;
    invalid.members[1].online = false;
    CHECK_FALSE(session.receiveState(identity, invalid, error));
    auto dissolved = invalid;
    dissolved.members.clear();
    dissolved.leaderPlayerId = {};
    REQUIRE(session.receiveState(identity, dissolved, error));
    CHECK_FALSE(gameui::partyActive(session.state()));
    CHECK_FALSE(session.receiveState(identity, current, error));
    CHECK_FALSE(gameui::partyCanKickOffline(session.state(), PartyPlayerId{1002}, PartyPlayerId{1001}));
}

TEST_CASE("Party clear invalidates expiring actions and stale original acknowledgments")
{
    PartySession session;
    const auto oldIdentity = session.begin(PartyPlayerId{1001}, 91);
    PartyStateError error;
    REQUIRE(session.receiveState(oldIdentity, makeParty(), error));
    const auto oldToken = session.beginInvitation(oldIdentity, PartyPlayerId{2001});
    REQUIRE(oldToken != 0);
    REQUIRE_FALSE(session.acknowledgeAction(oldIdentity, oldToken, 88, 100));
    const auto newIdentity = session.begin(PartyPlayerId{1001}, 92);
    session.advanceTime(1000);
    CHECK(session.invitationStatus(PartyPlayerId{2001}) == gameui::PartyInvitationStatus::Available);
    REQUIRE(session.receiveState(newIdentity, makeParty(), error));
    const auto newToken = session.beginInvitation(newIdentity, PartyPlayerId{2001});
    REQUIRE(newToken != 0);
    CHECK_FALSE(session.acknowledgeAction(oldIdentity, oldToken, 88, 30000));
    CHECK_FALSE(session.acknowledgeAction(newIdentity, oldToken, 88, 30000));
    CHECK(session.invitationStatus(PartyPlayerId{2001}) == gameui::PartyInvitationStatus::Sending);
    CHECK_FALSE(session.acknowledgeAction(newIdentity, newToken, 89, 100));
    session.advanceTime(99);
    CHECK(session.invitationStatus(PartyPlayerId{2001}) == gameui::PartyInvitationStatus::Pending);
    session.advanceTime(1);
    CHECK(session.invitationStatus(PartyPlayerId{2001}) == gameui::PartyInvitationStatus::Available);
}

TEST_CASE("Party invitation and captain queue use authoritative remaining lifetime without replay extension")
{
    PartySession invited;
    const auto invitedIdentity = invited.begin(PartyPlayerId{2001}, 91);
    auto invitation = makeInvitation(88);
    invitation.remainingMs = 41;
    REQUIRE(invited.receiveInvitation(invitedIdentity, invitation));
    const auto sequence = invited.changeSequence();
    invited.advanceTime(40);
    REQUIRE(invited.invitation());
    CHECK(invited.invitation()->remainingMs == 1);
    CHECK_FALSE(invited.receiveInvitation(invitedIdentity, invitation));
    invited.advanceTime(1);
    CHECK_FALSE(invited.invitation());
    CHECK(invited.changeSequence() > sequence);
    CHECK_FALSE(invited.receiveInvitation(invitedIdentity, invitation));

    PartySession captain;
    const auto identity = captain.begin(PartyPlayerId{1001}, 91);
    PartyStateError error;
    REQUIRE(captain.receiveState(identity, makeParty(), error));
    auto request = makeJoinRequest(99);
    request.remainingMs = 1000;
    REQUIRE(captain.receiveJoinRequest(identity, request));
    captain.advanceTime(200);
    auto transferred = makeParty(8);
    transferred.leaderPlayerId = PartyPlayerId{1002};
    REQUIRE(captain.receiveState(identity, transferred, error));
    CHECK(captain.joinRequests().empty());
    CHECK_FALSE(captain.receiveJoinRequest(identity, request));
    captain.advanceTime(300);
    REQUIRE(captain.receiveState(identity, makeParty(9), error));
    REQUIRE(captain.receiveJoinRequest(identity, request));
    REQUIRE(captain.joinRequests().size() == 1);
    CHECK(captain.joinRequests().front().remainingMs == 500);
    const auto beforeExpiry = captain.changeSequence();
    captain.advanceTime(500);
    CHECK(captain.joinRequests().empty());
    CHECK(captain.changeSequence() > beforeExpiry);
    CHECK_FALSE(captain.receiveJoinRequest(identity, request));
    transferred.revision = 10;
    REQUIRE(captain.receiveState(identity, transferred, error));
    REQUIRE(captain.receiveState(identity, makeParty(11), error));
    CHECK_FALSE(captain.receiveJoinRequest(identity, request));
}
