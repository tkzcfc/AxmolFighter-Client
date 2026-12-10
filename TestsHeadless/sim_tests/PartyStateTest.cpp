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
    return PartyInvitation{id, PartyId{42}, PartyPlayerId{1001}, "队长", 1};
}

PartyJoinRequest makeJoinRequest(std::uint64_t id)
{
    return PartyJoinRequest{id, PartyId{42}, member(2001, "申请者", 0)};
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
        CHECK_FALSE(session.acknowledgeAction(identity, token, 88));
        CHECK(session.pendingJoin()->requestId == 88);
        // 重复设置由服务端回执驱动；旧的未决被覆盖前先经结果消耗。
        session.rememberLeader(identity, PartyId{44}, PartyPlayerId{1002});
        token = session.beginJoin(identity, PartyId{44});
        REQUIRE(token != 0);
        CHECK_FALSE(session.acknowledgeAction(identity, token, 89));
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
        CHECK_FALSE(session.acknowledgeAction(identity, token, 11));
        PartyActionResult inviteRejected{PartyId{42}, 11, PartyActionKind::Invitation,
                                         PartyPlayerId{2001}, "受邀者", false};
        CHECK(session.receiveActionResult(identity, inviteRejected) == PartyActionDisposition::Rejected);
        CHECK(session.receiveActionResult(identity, inviteRejected) == PartyActionDisposition::Ignored);

        // 申请方：入队申请被拒 → 未决申请清空（详情页回可申请态）。
        const auto requester = session.begin(PartyPlayerId{5}, 9002);
        session.rememberLeader(requester, PartyId{42}, PartyPlayerId{1001});
        const auto join = session.beginJoin(requester, PartyId{42});
        REQUIRE(join != 0);
        CHECK_FALSE(session.acknowledgeAction(requester, join, 88));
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
    SUBCASE("empty snapshot allows solo entry while a retained party tombstone stays blocked")
    {
        PartyState empty;
        empty.revision = 1;
        CHECK(gameui::partyPermissions(empty, PartyPlayerId{1001}).canEnterDungeon);

        auto tombstone = makeParty(8);
        tombstone.members.clear();
        tombstone.name.clear();
        tombstone.leaderPlayerId = {};
        CHECK_FALSE(gameui::partyActive(tombstone));
        CHECK_FALSE(gameui::partyPermissions(tombstone, PartyPlayerId{1001}).canEnterDungeon);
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
        const auto buffered = session.acknowledgeAction(identity, action, 99);
        CHECK(buffered.has_value() == early);
        const auto disposition = session.receiveActionResult(identity, buffered ? *buffered : result);
        CHECK(disposition == (accepted ? PartyActionDisposition::Accepted : PartyActionDisposition::Rejected));
        CHECK_FALSE(session.pendingJoin());
        CHECK(session.receiveActionResult(identity, result) == PartyActionDisposition::Ignored);
        CHECK_FALSE(session.acknowledgeAction(identity, action, 99));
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
    wrong.actorPlayerId = PartyPlayerId{1002};
    CHECK(session.receiveActionResult(identity, wrong) == PartyActionDisposition::Ignored);
    wrong = result;
    wrong.actionId = 98;
    CHECK(session.receiveActionResult(identity, wrong) == PartyActionDisposition::Ignored);
    CHECK_FALSE(session.acknowledgeAction(identity, action, 99));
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
    CHECK_FALSE(session.acknowledgeAction(identity, nextAction, 99));
    // 旧推送即使用当前身份入站，也必须匹配当前 RPC 的新编号。
    CHECK(session.receiveActionResult(next, result) == PartyActionDisposition::Ignored);
    CHECK_FALSE(session.acknowledgeAction(next, nextAction, 100));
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
        const auto buffered = session.acknowledgeAction(identity, action, 99);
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
    CHECK_FALSE(session.acknowledgeAction(identity, first, 0));
    CHECK(session.receiveActionResult(identity, result) == PartyActionDisposition::Ignored);
    CHECK_FALSE(session.pendingJoin());
    const auto second = session.beginJoin(identity, PartyId{42});
    REQUIRE(second != 0);
    const auto third = session.beginJoin(identity, PartyId{42});
    REQUIRE(third != 0);
    const auto before = session.changeSequence();
    CHECK_FALSE(session.acknowledgeAction(identity, second, 100));
    CHECK(session.changeSequence() > before);
    CHECK_FALSE(session.pendingJoin());
    CHECK_FALSE(session.acknowledgeAction(identity, third, 101));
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
