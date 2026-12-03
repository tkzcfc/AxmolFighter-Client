#pragma once

#include "mugen/sim/WorldSetup.h"

#include <cstdint>
#include <string>
#include <vector>

namespace gameui
{

// 本地副本启动参数。
struct LocalBattleParams
{
    std::int32_t roomId         = 0;
    std::int32_t copyId         = 0;
    std::int32_t roleId         = 0;
    std::int32_t petId          = 0;
    std::int32_t autotestFrames = 0;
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

// 联网 1v1 决斗启动参数（来自 game 服 DuelStartPush）。
struct NetBattleParams
{
    std::uint32_t battleId        = 0;
    std::int32_t roomId           = 0;
    std::int64_t opponentPlayerId = 0;
    std::string opponentName;
    // 全部参战者的装配（按槽位），用于预加载技能特效。
    std::vector<mugen::sim::PlayerSetup> players;
};

}  // namespace gameui
