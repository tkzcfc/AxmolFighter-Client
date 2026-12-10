#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace gameui
{

inline constexpr std::size_t kPartyCapacity = 4;

struct PartyId
{
    std::uint64_t value = 0;
    auto operator<=>(const PartyId&) const = default;
};

struct PartyPlayerId
{
    std::int64_t value = 0;
    auto operator<=>(const PartyPlayerId&) const = default;
};

// 队伍成员快照：字段全部来自服务端确认；slot 是队伍内稳定顺序（服务端从 0 编号）。
struct PartyMemberState
{
    PartyPlayerId playerId;
    // 队伍内展示名；由服务端快照下发。
    std::string displayName;
    // 创角职业 id。
    std::int32_t classId = 0;
    std::int32_t level = 0;
    // 服务端给定的队伍内槽位。
    std::int32_t slot = 0;
    bool operator==(const PartyMemberState&) const = default;
};

// 队伍权威快照。members 为空且 party_id 非 0 是该队伍的墓碑：保留 party_id 与修订号，
// 用于拒收迟到的旧快照，但不再呈现任何成员关系。
struct PartyState
{
    PartyId partyId;
    PartyPlayerId leaderPlayerId;
    std::vector<PartyMemberState> members;
    // 服务端给定的队伍名；墓碑/空态可为空。
    std::string name;
    // 服务端变更序号；成员增减与队长更替都递增，按 party_id 单调。
    std::uint64_t revision = 0;
    // 队伍是否已在副本中；副本期间不再发起入口类操作。
    bool inDungeon = false;
    bool operator==(const PartyState&) const = default;
};

// 是否处于有效成员关系中：墓碑与空态都不算入队。
inline bool partyActive(const PartyState& state) noexcept
{
    return state.partyId.value != 0 && !state.members.empty();
}

// 会话身份：登录代内有效。换角色或断线重登后旧身份的全部回调与推送一律作废。
struct PartySessionIdentity
{
    // 进程内单调递增的代数；clear() 时推进。
    std::uint64_t generation = 0;
    PartyPlayerId playerId;
    std::int64_t characterId = 0;
    bool operator==(const PartySessionIdentity&) const = default;
};

// 收到的组队邀请（受邀方）；编号由服务端给定且只作去重键。
struct PartyInvitation
{
    std::uint64_t invitationId = 0;
    PartyId partyId;
    PartyPlayerId inviterPlayerId;
    std::string inviterName;
    std::int32_t inviterClassId = 0;
    bool operator==(const PartyInvitation&) const = default;
};

// 待队长审批的入队申请（队长侧队列）。
struct PartyJoinRequest
{
    std::uint64_t requestId = 0;
    PartyId partyId;
    PartyMemberState applicant;
    bool operator==(const PartyJoinRequest&) const = default;
};

// 浏览页一支队伍的只读摘要。
struct PartySummary
{
    PartyId partyId;
    std::string name;
    PartyPlayerId leaderPlayerId;
    std::string leaderName;
    std::int32_t memberCount = 0;
    std::uint64_t revision = 0;
    bool inDungeon = false;
    bool operator==(const PartySummary&) const = default;
};

// 同城可邀请玩家的只读摘要。
struct PartyEligiblePlayer
{
    PartyPlayerId playerId;
    std::string displayName;
    std::int32_t classId = 0;
    std::int32_t level = 0;
    bool operator==(const PartyEligiblePlayer&) const = default;
};

// 组队动作结果的种类：邀请方收到受邀结果；申请方收到队长审批结果。
enum class PartyActionKind : std::uint8_t
{
    Invitation,
    JoinRequest,
};

// 1425 结果推送的模型形状；action_id 按种类分别对应 invitation_id / request_id。
struct PartyActionResult
{
    PartyId partyId;
    std::uint64_t actionId = 0;
    PartyActionKind kind = PartyActionKind::Invitation;
    PartyPlayerId actorPlayerId;
    std::string actorName;
    bool accepted = false;
    bool operator==(const PartyActionResult&) const = default;
};

}  // namespace gameui
