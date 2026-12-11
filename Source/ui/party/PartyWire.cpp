#include "PartyWire.h"

#include <net/client_game.pb.h>

#include <algorithm>
#include <limits>
#include <set>
#include <utility>

namespace gameui
{

std::string partyUserText(const PartyOpResult& result, const std::string& fallback)
{
    if (result.code == kPartyLocalRejected)
        return result.message.empty() ? fallback : result.message;
    switch (result.code)
    {
    case 401: return "登录状态已失效，请重新进入游戏";
    case 405: return "正在战斗中，无法操作";
    case 409: return "状态切换中，请稍后再试";
    default: return fallback;
    }
}

namespace
{

// 单个成员信息的形状校验：id 与名字必须可用。
std::optional<PartyMemberState> memberFromInfo(const PB::Game::PartyMemberInfo& info)
{
    if (info.player_id() <= 0 || info.name().empty())
        return std::nullopt;
    PartyMemberState member;
    member.playerId = PartyPlayerId{info.player_id()};
    member.displayName = info.name();
    member.classId = info.class_id();
    member.level = info.level();
    member.slot = info.slot();
    member.professionId = info.profession_id();
    member.online = info.online();
    return member;
}

// 快照组装公共段：成员排序后直接交给 PartyStore::validate 的调用方（会话）裁可。
template <typename Fields>
std::optional<std::vector<PartyMemberState>> membersFromFields(const Fields& fields)
{
    std::vector<PartyMemberState> members;
    members.reserve(static_cast<std::size_t>(fields.size()));
    for (const auto& info : fields)
    {
        auto member = memberFromInfo(info);
        if (!member)
            return std::nullopt;
        members.push_back(std::move(*member));
    }
    return orderedMembers(std::move(members));
}

}  // namespace

std::optional<std::vector<PartyMemberState>> orderedMembers(std::vector<PartyMemberState> members)
{
    for (const auto& member : members)
        if (member.slot < 0)
            return std::nullopt;
    std::sort(members.begin(), members.end(),
              [](const PartyMemberState& a, const PartyMemberState& b) { return a.slot < b.slot; });
    for (std::size_t i = 1; i < members.size(); ++i)
        if (members[i - 1].slot == members[i].slot)
            return std::nullopt;
    return members;
}

std::optional<PartyState> partyStateFromPush(const PB::Game::PartyStatePush& push)
{
    if (push.party_id() == 0 || push.revision() == 0)
        return std::nullopt;
    auto members = membersFromFields(push.members());
    if (!members)
        return std::nullopt;
    PartyState state;
    state.partyId = PartyId{push.party_id()};
    state.leaderPlayerId = PartyPlayerId{push.leader_player_id()};
    state.name = push.name();
    state.revision = push.revision();
    state.inDungeon = push.in_dungeon();
    state.members = std::move(*members);
    return state;
}

std::optional<PartyState> partyStateFromInfo(const PB::Game::PartyInfo& info)
{
    if (info.party_id() == 0 || info.revision() == 0)
        return std::nullopt;
    auto members = membersFromFields(info.members());
    if (!members)
        return std::nullopt;
    PartyState state;
    state.partyId = PartyId{info.party_id()};
    state.leaderPlayerId = PartyPlayerId{info.leader_player_id()};
    state.name = info.name();
    state.revision = info.revision();
    state.inDungeon = info.in_dungeon();
    state.members = std::move(*members);
    return state;
}

std::optional<PartyState> partyStateFromCreate(const PB::Game::PartyCreateResp& resp)
{
    if (resp.party_id() == 0 || resp.revision() == 0)
        return std::nullopt;
    auto members = membersFromFields(resp.members());
    if (!members)
        return std::nullopt;
    PartyState state;
    state.partyId = PartyId{resp.party_id()};
    state.leaderPlayerId = PartyPlayerId{resp.leader_player_id()};
    state.name = resp.name();
    state.revision = resp.revision();
    state.inDungeon = resp.in_dungeon();
    state.members = std::move(*members);
    return state;
}

std::optional<PartyState> partyStateFromRespond(const PB::Game::PartyRespondResp& resp)
{
    if (resp.party_id() == 0 || resp.revision() == 0)
        return std::nullopt;
    auto members = membersFromFields(resp.members());
    if (!members)
        return std::nullopt;
    PartyState state;
    state.partyId = PartyId{resp.party_id()};
    state.leaderPlayerId = PartyPlayerId{resp.leader_player_id()};
    state.name = resp.name();
    state.revision = resp.revision();
    state.inDungeon = resp.in_dungeon();
    state.members = std::move(*members);
    return state;
}

std::optional<PartyInvitation> invitationFromPush(const PB::Game::PartyInvitePush& push)
{
    if (push.party_id() == 0 || push.invitation_id() == 0 || push.from_player_id() <= 0 || push.from_name().empty() ||
        push.remaining_ms() == 0)
        return std::nullopt;
    PartyInvitation invitation;
    invitation.invitationId = push.invitation_id();
    invitation.partyId = PartyId{push.party_id()};
    invitation.inviterPlayerId = PartyPlayerId{push.from_player_id()};
    invitation.inviterName = push.from_name();
    invitation.inviterClassId = push.from_class_id();
    invitation.remainingMs = push.remaining_ms();
    return invitation;
}

std::optional<PartyJoinRequest> joinRequestFromPush(const PB::Game::PartyJoinRequestPush& push)
{
    if (push.party_id() == 0 || push.request_id() == 0 || push.requester_player_id() <= 0 ||
        push.requester_name().empty() || push.remaining_ms() == 0)
        return std::nullopt;
    PartyJoinRequest request;
    request.requestId = push.request_id();
    request.partyId = PartyId{push.party_id()};
    request.applicant = PartyMemberState{PartyPlayerId{push.requester_player_id()}, push.requester_name(),
                                         push.requester_class_id(), push.requester_level(), 0};
    request.remainingMs = push.remaining_ms();
    return request;
}

std::optional<PartyActionResult> actionResultFromPush(const PB::Game::PartyActionResultPush& push)
{
    if (push.party_id() == 0 || push.action_id() == 0 || push.actor_player_id() <= 0 || push.actor_name().empty())
        return std::nullopt;
    PartyActionKind kind;
    switch (push.kind())
    {
    case PB::Game::PARTY_ACTION_INVITE: kind = PartyActionKind::Invitation; break;
    case PB::Game::PARTY_ACTION_JOIN_REQUEST: kind = PartyActionKind::JoinRequest; break;
    default: return std::nullopt;
    }
    return PartyActionResult{PartyId{push.party_id()}, push.action_id(), kind,
                             PartyPlayerId{push.actor_player_id()}, push.actor_name(), push.accepted()};
}

std::optional<PartySummary> summaryFromProto(const PB::Game::PartySummary& summary)
{
    if (summary.party_id() == 0 || summary.revision() == 0 || summary.name().empty() || summary.leader_name().empty())
        return std::nullopt;
    PartySummary result;
    result.partyId = PartyId{summary.party_id()};
    result.name = summary.name();
    result.leaderPlayerId = PartyPlayerId{summary.leader_player_id()};
    result.leaderName = summary.leader_name();
    result.memberCount = summary.member_count();
    result.revision = summary.revision();
    result.inDungeon = summary.in_dungeon();
    return result;
}

std::optional<PartyEligiblePlayer> eligibleFromMember(const PB::Game::PartyMemberInfo& info)
{
    if (info.player_id() <= 0 || info.name().empty() || !info.online())
        return std::nullopt;
    PartyEligiblePlayer player;
    player.playerId = PartyPlayerId{info.player_id()};
    player.displayName = info.name();
    player.classId = info.class_id();
    player.level = info.level();
    player.professionId = info.profession_id();
    return player;
}

std::optional<PartyDungeonLaunch> dungeonLaunchFromPush(const PB::Game::PartyDungeonStartPush& push)
{
    if (push.battle_id() == 0 || push.room_id() <= 0 || push.copy_id() <= 0 || push.party_dungeon_id() == 0)
        return std::nullopt;
    auto roster = membersFromFields(push.roster());
    if (!roster || roster->empty() || roster->size() > kPartyCapacity)
        return std::nullopt;
    // class_ids 与 roster 同序同长；数量不齐的启动推送整体拒绝。
    if (push.class_ids_size() != static_cast<int>(roster->size()))
        return std::nullopt;
    std::set<PartyPlayerId> players;
    for (std::size_t i = 0; i < roster->size(); ++i)
        // 入战消息已经按槽位排列，不能排序后掩盖 class_ids 与原名单的错位。
        if (push.roster(static_cast<int>(i)).slot() != static_cast<int>(i) ||
            (*roster)[i].slot != static_cast<int>(i) || !players.insert((*roster)[i].playerId).second ||
            !(*roster)[i].online || push.class_ids(static_cast<int>(i)) <= 0 ||
            push.class_ids(static_cast<int>(i)) != (*roster)[i].classId)
            return std::nullopt;
    PartyDungeonLaunch launch;
    launch.battleId = push.battle_id();
    launch.roomId = push.room_id();
    launch.copyId = push.copy_id();
    launch.partyDungeonId = push.party_dungeon_id();
    launch.roster = std::move(*roster);
    launch.classIds.assign(push.class_ids().begin(), push.class_ids().end());
    return launch;
}

bool dungeonLaunchMatchesSession(const PartyDungeonLaunch& launch, PartyPlayerId localPlayer, const PartyState& state)
{
    if (localPlayer.value <= 0 || std::count_if(launch.roster.begin(), launch.roster.end(), [&](const auto& member) {
            return member.playerId == localPlayer;
        }) != 1)
        return false;
    if (!partyActive(state))
        return state.partyId.value == 0 && launch.roster.size() == 1;
    if (partyOnlineCount(state) != state.members.size() || launch.roster.size() != state.members.size())
        return false;
    return std::all_of(launch.roster.begin(), launch.roster.end(), [&](const auto& member) {
        return std::any_of(state.members.begin(), state.members.end(), [&](const auto& current) {
            return current.online && current.playerId == member.playerId && current.classId == member.classId &&
                   current.professionId == member.professionId;
        });
    });
}

bool validDungeonReturn(const PB::Game::PartyDungeonReturnPush& push, PartyPlayerId localPlayer)
{
    if (localPlayer.value <= 0 || push.battle_id() == 0 || push.party_dungeon_id() == 0 || push.copy_id() <= 0 ||
        push.enter_id() == 0 || !push.has_scene() || push.scene().type() != PB::Types::Map ||
        push.scene().map_id() == 0 || push.scene().map_id() > static_cast<std::uint32_t>(std::numeric_limits<int32_t>::max()))
        return false;
    std::set<std::int64_t> players;
    for (const auto& player : push.players())
        if (player.player_id() <= 0 || !players.insert(player.player_id()).second)
            return false;
    return players.contains(localPlayer.value);
}

std::vector<PartyBattleParticipant> projectPartyBattleRoster(const std::vector<PartyBattleParticipant>& roster,
                                                           const std::vector<std::uint32_t>& activeSlots)
{
    std::vector<PartyBattleParticipant> active;
    for (const auto& player : roster)
        if (std::find(activeSlots.begin(), activeSlots.end(), player.slot) != activeSlots.end())
            active.push_back(player);
    return active;
}

}  // namespace gameui
