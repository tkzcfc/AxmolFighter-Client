#pragma once

#include "mugen/core/ecs/Entity.h"
#include "mugen/core/math/Fixed.h"
#include "mugen/conf/GameDef.h"
#include "mugen/conf/tables/LoadoutTables.h"
#include "mugen/conf/tables/SkillTables.h"

#include "mugen/conf/SkillEntryKey.h"
#include <optional>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace mugen::sim
{
class World;

namespace view
{
// 装配栏一个栏位的只读摘要。
struct HotbarRow
{
    // 栏位 id。
    conf::HotbarSlotId slotId = conf::HotbarSlotId::None;
    // 栏位所在的界面页。
    int32_t page = 0;
    // 装配的条目（skill_leaf id）；None 表示空栏位。
    conf::SkillLeafId leafId = conf::SkillLeafId::None;
    // 栏位首段技能配置 id；空栏位为 -1。
    int32_t skillId = -1;
    // 绑定的技能簿条目键；空栏位无绑定。
    std::optional<SkillEntryKey> entry;
};

// 固定按键动作的只读摘要。
struct BasicActionRow
{
    // 固定按键动作。
    conf::EnumBasicAction action = conf::EnumBasicAction::None;
    // 来源条目（skill_leaf id）。
    conf::SkillLeafId leafId = conf::SkillLeafId::None;
    // 链首技能配置 id。
    int32_t skillId = -1;
    // 绑定的技能簿条目键。
    std::optional<SkillEntryKey> entry;
};

// 调试面板在没有技能簿（非职业角色或实体缺失）时显示的英文提示。
inline constexpr std::string_view kNoProfessionTree = "no profession loadout";

// 按 hotbar_slot 表顺序读取装配栏，保留空栏位。实体不可见或缺少技能簿时返回空列表。
std::vector<HotbarRow> hotbarRows(const World& world, Entity entity);
// 按技能簿顺序读取固定按键动作。
std::vector<BasicActionRow> basicActionRows(const World& world, Entity entity);

// 玩家 HUD 资源只读摘要。
struct PlayerHudView
{
    // 是否读到有效玩家。
    bool valid = false;
    // 角色配置标识。
    int32_t roleId = 0;
    // 角色等级。
    int32_t level = 1;
    // 当前生命。
    Fixed hp;
    // 生命上限。
    Fixed maxHp;
    // 当前魔法。
    Fixed mp;
    // 魔法上限。
    Fixed maxMp;
    // 当前能量。
    Fixed ep;
    // 能量上限。
    Fixed maxEp;
};

// 读取玩家生命、魔法和能量。
PlayerHudView readPlayerHud(const World& world, Entity player);

// 技能槽冷却只读摘要。
struct SkillCooldownView
{
    // 是否正在推进冷却。
    bool cooling = false;
    // 剩余冷却毫秒。
    Fixed remainMs;
    // 当前冷却周期最大毫秒。
    Fixed maxMs;
};

// 读取技能池槽位的第一条技能冷却。
SkillCooldownView readSlotCooldown(const World& world, Entity player, SkillEntryKey entry);

// 神器槽位的施法资格与显示计时。
struct ArtifactSlotView
{
    // 是否占用（armamentId != 0）。
    bool occupied = false;
    // 从 1 开始的槽号。
    int32_t index = 0;
    // 武装配置标识；空槽为 0。
    int32_t armamentId = 0;
    // 职业槽位。
    int32_t occupation = 0;
    // 从 1 开始的星级。
    int32_t star = 0;
    // item_artifact_skill 元数据标识；不是 SkillDef。
    int32_t skillId = 0;
    // 剩余冷却秒数，未配置 skill_cd 时为 0。
    Fixed cdLeft;
    // 施法前剩余延迟秒数。
    Fixed delayLeft;
    // 是否被禁用。
    bool disabled = false;
    // 神器规则给出的当前施放资格。
    bool castReady = false;
    // skill_ai_auto 首项是否为有效的 SkillAiDef 编号。
    bool skillAiAutoPermitted = false;
    // 显示剩余秒数，施法延迟优先于冷却。
    Fixed displayRemain;
    // 显示计时是否仍为正。
    bool displayActive = false;
};

// 实体不可见或缺少神器槽组件时返回空列表，否则保留两个槽位。
std::vector<ArtifactSlotView> artifactRows(const World& world, Entity player);

// 生效中的 Buff 图标。
struct ActiveBuffView
{
    // Buff 配置标识。
    int32_t buffId = 0;
    // 层数。
    int32_t stacks = 1;
};

// 收集未移除的 Buff 实例。
void collectActiveBuffs(const World& world, Entity player, std::vector<ActiveBuffView>& out);

// 目标血条只读摘要。
struct TargetBarView
{
    // 是否为可见存活目标。
    bool valid = false;
    // 角色配置标识。
    int32_t roleId = 0;
    // 角色名称文本配置标识。
    int32_t nameId = 0;
    // 角色配置的血条段数，保留原始值。
    int32_t hpBarCount = 0;
    // 房间血条倍率；无角色类型映射时为 1。
    int32_t hpBarMultiplier = 1;
    // 角色类型。
    EntityRoleType roleType = EntityRoleType::kNone;
    // 角色等级。
    int32_t level = 1;
    // 当前生命。
    Fixed hp;
    // 生命上限。
    Fixed maxHp;
    // 当前段生命，仅显示投影限制在 [0, maxHp]；未启用分段时为 0。
    Fixed currentSegmentHp;
    // 单段生命上限；段数、倍率或生命上限非正时为 0。
    Fixed currentSegmentMax;
    // 当前段下方的完整层数，恰好整段时最上方的一层算作当前段。
    int64_t remainingLayers = 0;
};

// 读取目标血条。
TargetBarView readTargetBar(const World& world, Entity target);

// 战斗房间与结算只读摘要。
struct BattleRoomView
{
    // 是否启用房间流程。
    bool enabled = false;
    // 是否暂停推进世界。
    bool paused = false;
    // 副本标识。
    int32_t copyId = 0;
    // 房间标识。
    int32_t roomId = 0;
    // 关卡标识。
    int32_t stageId = 0;
    // 战斗经过秒数。
    Fixed gameSeconds;
    // 是否还有下一间。
    bool hasNextRoom = false;
    // 本局最高连击。
    int32_t maxCombo = 0;
    // 本局最高评价。
    int32_t maxEvaluate = 0;
    // 当前连击数。
    int32_t comboCount = 0;
    // 当前评价等级；0 表示无评价。
    int32_t comboGrade = 0;
    // 当前评价经验。
    Fixed comboExperience;
    // 是否请求返回城镇。
    bool returnToTown = false;
    // 当前房间状态。
    mugen::RoomState state = mugen::RoomState::None;
    // 待切换队列是否为空。
    bool pendingEmpty = true;
    // 当前波次。
    int32_t wave = 0;
    // 总波次数。
    int32_t totalWaves = 0;
    // 已用复活次数。
    int32_t usedRevives = 0;
    // 复活上限。
    int32_t maxRevives = 0;
    // 是否等待复活。
    bool reviving = false;
    // 是否胜利。
    bool victory = false;
    // 是否失败。
    bool failure = false;
};

// 读取房间流程与本地玩家连击评价。
BattleRoomView readBattleRoom(const World& world, Entity localPlayer);
}  // namespace view
}  // namespace mugen::sim
