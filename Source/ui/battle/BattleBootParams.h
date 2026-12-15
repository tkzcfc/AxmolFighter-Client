#pragma once

#include "mugen/core/math/Fixed.h"
#include "mugen/sim/WorldSetup.h"
#include "ui/party/PartyState.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace gameui
{

enum class OfflineOpponentPolicy : std::uint8_t
{
    ChaseAndTap = 1
};

// 客户端专属返城来源：开战时捕获的城镇与站位快照，只随本地战斗参数在界面/启动上下文携带，
// 绝不进入模拟快照或协议。战后用它回填既有 TownBootParams 整型字段；缺省才表示真正无来源。
struct TownReturnSource
{
    // 返城 X 世界坐标；保留定点精度，回填整型字段时才取整。
    mugen::Fixed x;
    // 返城 Z 世界坐标。
    mugen::Fixed z;
    // 水平朝向，仅 -1 或 1。
    std::int32_t facing = 1;
    // 来源城镇 id。
    std::int32_t townId = 0;
};

// 本地副本启动参数。
struct LocalBattleParams
{
    std::int32_t roomId         = 0;
    std::int32_t copyId         = 0;
    std::int32_t roleId         = 0;
    std::int32_t petId          = 0;
    std::int32_t autotestFrames = 0;
    // 开发用离线 1v1 练习；普通本地副本保持单玩家路径。
    bool offlinePractice = false;
    // 显式角色与等级输入；level 为 0 时沿用会话装配等级。
    std::int32_t level = 0;
    std::int32_t opponentRoleId = 0;
    std::int32_t opponentLevel = 1;
    OfflineOpponentPolicy opponentPolicy = OfflineOpponentPolicy::ChaseAndTap;
    // 副本入口捕获的返城来源；缺省表示无来源（调试路径保持默认返城）。
    std::optional<TownReturnSource> returnSource;
    // 城镇也能开启离线练习，只有启动入口没有城镇会话。
    bool offlineLaunch = false;
};

// 本地副本结算快照。只记录战斗里已经算好的结果，不包含奖励。
struct DungeonBattleResult
{
    bool win                 = false;
    std::int32_t copyId      = 0;
    std::int32_t roomId      = 0;
    std::int32_t timeSec     = 0;
    std::int32_t maxCombo    = 0;
    std::int32_t maxEvaluate = 0;
};

// 联网战斗种类：决斗与组队副本走同一条 NetBattleMode 通路，仅入口与表现不同。
enum class NetBattleKind : std::uint8_t
{
    Duel,
    PartyDungeon,
};

// 联网 1v1 决斗 / 组队副本启动参数（来自 game 服 DuelStartPush / 组队副本开始推送）。
struct NetBattleParams
{
    NetBattleKind kind = NetBattleKind::Duel;
    std::uint32_t battleId        = 0;
    std::int32_t roomId           = 0;
    std::int64_t opponentPlayerId = 0;
    std::string opponentName;
    // 全部参战者的装配（按槽位），用于预加载技能特效。
    std::vector<mugen::sim::PlayerSetup> players;
    // 组队副本运行标识与选中副本；决斗保持 0。
    std::uint64_t partyDungeonId = 0;
    std::int32_t copyId = 0;
    // 队长玩家 id；战斗内队友 HUD 的队长标记用，决斗保持 0。
    std::int64_t captainPlayerId = 0;
    // 仅选角确认的决斗重入携带，防止同角色再次登录后沿用旧场次。
    std::optional<PartySessionIdentity> rejoinIdentity;
};

}  // namespace gameui
