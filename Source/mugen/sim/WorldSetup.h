#pragma once
#include "mugen/conf/SkillLeafId.h"
#include "mugen/core/reflect/Reflect.h"
#include "mugen/core/math/Fixed.h"
#include "mugen/conf/tables/ProfessionTables.h"
#include "mugen/sim/input/ClickRunMode.h"
#include <string>
#include <vector>

namespace mugen::sim
{
// 世界运行模式，决定场景与角色流程。
enum class WorldMode : uint8_t
{
    // 战斗场景模式。
    Battle,
    // 城镇场景模式。
    Town
};
// 出生时选定的一个神器活动槽；armamentId 为 0 表示空槽（occupation/star 同为 0）。
struct ArtifactSlotSetup
{
    // 武装配置标识；0 表示空槽。
    int32_t armamentId = 0;
    // 职业槽位（1..4）；空槽为 0。
    int32_t occupation = 0;
    // 1-based 星级；空槽为 0。
    int32_t star = 0;
    MG_REFLECT(ArtifactSlotSetup, armamentId, occupation, star)
};
// 单个玩家槽位的出生配置。
struct PlayerSetup
{
    // 玩家槽位，须在世界内唯一。
    uint32_t slot = 0;
    // 玩家角色配置标识；职业一律由 roleId 推出。
    int32_t roleId = 0;
    // 玩家等级。
    int32_t level = 1;
    // 可选覆盖角色默认阵营；0 表示使用角色配置默认值。不得为中立阵营 1（特效无法命中）。
    int32_t camp = 0;
    // 玩家 AI 难度。
    int32_t aiDifficulty = 1;
    // 玩家是否由 AI 驱动。
    bool isAi = false;
    // 当前职业；其基础职业必须与 roleId 的创角职业一致，由 loadout::validate 校验。
    conf::ProfessionId professionId = conf::ProfessionId::None;
    // 装配栏条目（skill_leaf id），下标即 hotbar_slot 表顺序，0 表示空栏位。
    std::vector<conf::SkillLeafId> hotbarLeafIds;
    // 方向点按走跑选项；出生时原样拷贝到 PlayerControlComponent.clickMode。
    ClickRunMode clickRunMode = ClickRunMode::Run;
    // 神器活动槽位，下标 0/1 对应槽位 1/2；仅本地 PvE 战斗可用，空槽 armamentId 为 0。
    std::vector<ArtifactSlotSetup> artifactSlots;
    // 参与世界配置归档的字段。
    MG_REFLECT(PlayerSetup, slot, roleId, level, camp, aiDifficulty, isAi, professionId, hotbarLeafIds, clickRunMode,
               artifactSlots)
};
// 创建世界时写入回放和快照的固定参数。
struct WorldSetup
{
    // 唯一随机数发生器的初始种子。
    uint64_t seed = 1;
    // 本世界运行的模式。
    WorldMode mode = WorldMode::Battle;
    // 初始战斗房间或城镇标识。
    int32_t roomId = 0;
    // 驱动明确指定竞技战斗，避免根据房间标识猜测规则。
    bool pvp = false;
    // 场景驱动提供的战斗类型编号，供效果区域过滤使用，不从房间主键猜测。
    int32_t fightType = 0;
    // PVP 决斗限时（秒），超时按剩余生命比例判定胜负。
    Fixed pvpTimeLimit = Fixed::fromInt(100);
    // PVP 玩家出生生命倍率，作用于基础生命与生命上限。
    Fixed pvpHpScale = Fixed::fromInt(1);
    // 为假时角色更新跳过怪物 AI。写入回放与快照，保证重放一致。
    bool aiEnabled = true;
    // 参与本场战斗的玩家槽位，按出生顺序保存。
    std::vector<PlayerSetup> players;
    // 选中的 PvE 副本标识；0 表示直接进入房间。
    int32_t copyId = 0;
    // 为真时，调用方应使用 ScenarioHarness 的房间钩子驱动。
    bool useScenarioHooks = false;
    // 参与世界配置归档的字段。
    MG_REFLECT(WorldSetup,
               seed,
               mode,
               roomId,
               pvp,
               fightType,
               pvpTimeLimit,
               pvpHpScale,
               aiEnabled,
               players,
               copyId,
               useScenarioHooks)
};
// 校验初始房间/城镇与所选副本的正向引用；roomId=copyId=0 允许无地图的独立模拟。
bool validateWorldSetup(const WorldSetup& setup, std::string& error);
// 按槽位查询出生配置；无匹配条目时返回空。
const PlayerSetup* findPlayerSetup(const WorldSetup& setup, uint32_t slot);
// 固定逻辑帧的秒数。
inline constexpr Fixed kLogicDtSec = "0.03333332"_fx;
// 固定逻辑帧的毫秒数。
inline constexpr Fixed kLogicDtMs = "33.33332"_fx;
// 一场战斗允许的最大玩家槽位数（当前 1v1 决斗为 2，后续合作副本扩展至 4）。
inline constexpr int32_t kMaxBattlePlayers = 4;
}  // namespace mugen::sim
