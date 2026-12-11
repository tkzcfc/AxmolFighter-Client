#pragma once

#include "ui/party/PartyState.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace PB::Game
{
class PartyStatePush;
class PartyInfo;
class PartyCreateResp;
class PartyRespondResp;
class PartyInvitePush;
class PartyJoinRequestPush;
class PartySummary;
class PartyMemberInfo;
class PartyDungeonStartPush;
class PartyDungeonReturnPush;
class PartyActionResultPush;
}  // namespace PB::Game

namespace gameui
{

// 仅该保留码携带本地中文；服务端任意正负错误码均不可直接上屏。
inline constexpr std::int32_t kPartyLocalRejected = -2000000000;
struct PartyOpResult
{
    std::int32_t code = 0;
    std::string message;
    bool accepted() const noexcept { return code == 0; }
};
std::string partyUserText(const PartyOpResult& result, const std::string& fallback);

// —— 服务端组队消息 → 领域模型的纯解码层 ——
// 无引擎依赖：PartyClient 与无头测试共用同一份适配实现，测试即真实链路。

// 成员信息解码 + slot 升序排序；id 非法、slot 负值/重复时返回空。
std::optional<std::vector<PartyMemberState>> orderedMembers(std::vector<PartyMemberState> members);

// 1421 状态推送 → 快照；party_id/revision 缺失或成员非法返回空。
std::optional<PartyState> partyStateFromPush(const PB::Game::PartyStatePush& push);
// PartyInfo（inspect/transfer/approve 响应共用）→ 快照。
std::optional<PartyState> partyStateFromInfo(const PB::Game::PartyInfo& info);
// 1321 创建响应 → 快照。
std::optional<PartyState> partyStateFromCreate(const PB::Game::PartyCreateResp& resp);
// 1325 邀请回应响应 → 快照。
std::optional<PartyState> partyStateFromRespond(const PB::Game::PartyRespondResp& resp);
// 1420 邀请推送 → 邀请。
std::optional<PartyInvitation> invitationFromPush(const PB::Game::PartyInvitePush& push);
// 1422 入队申请推送 → 申请。
std::optional<PartyJoinRequest> joinRequestFromPush(const PB::Game::PartyJoinRequestPush& push);
// 1425：拒绝未知种类、缺少关联编号或无效操作者。
std::optional<PartyActionResult> actionResultFromPush(const PB::Game::PartyActionResultPush& push);
// 浏览摘要。
std::optional<PartySummary> summaryFromProto(const PB::Game::PartySummary& summary);
// 同城可邀请玩家（复用成员信息；slot 不参与）。
std::optional<PartyEligiblePlayer> eligibleFromMember(const PB::Game::PartyMemberInfo& info);

// 组队副本启动参数（1423）：roster 按_slot 升序，class_ids 与 roster 一一对应。
struct PartyDungeonLaunch
{
    std::uint32_t battleId = 0;
    std::int32_t roomId = 0;
    std::int32_t copyId = 0;
    std::uint64_t partyDungeonId = 0;
    // slot 升序的参战名单（含本机玩家）。
    std::vector<PartyMemberState> roster;
    // 与 roster 对齐的槽位职业表。
    std::vector<std::int32_t> classIds;
};

// 1423 启动推送 → 入战参数；标识缺失、名单/职业表缺失或长度不一致返回空。
std::optional<PartyDungeonLaunch> dungeonLaunchFromPush(const PB::Game::PartyDungeonStartPush& push);
// 入战名单必须包含本会话；有队伍快照时必须为同一份成员名单。
bool dungeonLaunchMatchesSession(const PartyDungeonLaunch& launch, PartyPlayerId localPlayer, const PartyState& state);
// 返城载荷先验：正副本、普通地图、入场编号、唯一且包含本机的城镇名单。
bool validDungeonReturn(const PB::Game::PartyDungeonReturnPush& push, PartyPlayerId localPlayer);
// 只投影当前地图仍存在的槽位；既不压缩槽位也不删除城镇离线占位。
std::vector<PartyBattleParticipant> projectPartyBattleRoster(const std::vector<PartyBattleParticipant>& roster,
                                                           const std::vector<std::uint32_t>& activeSlots);

}  // namespace gameui
