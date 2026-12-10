#include "mugen/sim/view/HudView.h"

#include "mugen/sim/World.h"
#include "mugen/sim/artifact/ArtifactRules.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/conf/battle/AiDef.h"
#include "mugen/conf/tables/LoadoutTables.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/RoleDef.h"

#include <algorithm>

namespace mugen::sim::view
{
namespace
{
// 技能簿槽位首段技能的配置 id；槽位无技能返回 -1。
int32_t slotFirstSkill(const SkillBookComponent& book, int32_t slotIndex)
{
    for (const auto& skill : book.skills)
        if (skill.slot == slotIndex)
            return skill.configId;
    return -1;
}

// 技能簿槽位来源叶子 id；槽位无技能返回 None。
conf::SkillLeafId slotLeafId(const SkillBookComponent& book, int32_t slotIndex)
{
    for (const auto& skill : book.skills)
        if (skill.slot == slotIndex)
            return skill.leafId;
    return conf::SkillLeafId::None;
}

// 待回收或休眠的实体对 HUD 不可见。
bool hidden(const WorldECS& ecs, Entity entity)
{
    return ecs.has<DespawningComponent>(entity) || ecs.has<InactiveComponent>(entity);
}

// 房间是否还有可进入的下一间。
bool roomHasNextRoom(const conf::RoomConfig& room)
{
    const size_t count = room.portalIds.size();
    for (size_t i = 0; i < count; ++i)
    {
        if (room.portalIds[i] <= 0 || i >= room.portalDestRoomIds.size())
            continue;
        for (const int32_t dest : room.portalDestRoomIds[i])
            if (dest > 0)
                return true;
    }
    return false;
}

// 怪物血条倍率按源角色类型槽位读取，其他类型没有倍率槽位。
std::optional<size_t> roomHpBarSlot(EntityRoleType roleType)
{
    switch (roleType)
    {
    case EntityRoleType::kMonster:
        return 0;
    case EntityRoleType::kElite:
        return 1;
    case EntityRoleType::kBoss:
        return 2;
    case EntityRoleType::kNone:
    case EntityRoleType::kHero:
    case EntityRoleType::kSummon:
    case EntityRoleType::kMachine:
    case EntityRoleType::kCopperOre:
    case EntityRoleType::kSilverOre:
    case EntityRoleType::kGoldOre:
    case EntityRoleType::kAthena:
    case EntityRoleType::kMonsterMachine:
    case EntityRoleType::kCrystal:
    case EntityRoleType::kMax:
        return std::nullopt;
    }
    return std::nullopt;
}

// 分段仅用于显示；整段边界保留满顶层，避免把满血的定点余量显示成额外一层。
void projectTargetSegments(TargetBarView& view)
{
    if (view.hpBarCount <= 0 || view.hpBarMultiplier <= 0 || view.maxHp <= Fixed{})
        return;
    const int64_t segmentCount = int64_t{view.hpBarCount} * view.hpBarMultiplier;
    const Fixed unit = Fixed::fromRaw(view.maxHp.raw / segmentCount);
    if (unit <= Fixed{})
        return;
    view.currentSegmentMax = unit;
    const Fixed hp = std::clamp(view.hp, Fixed{}, view.maxHp);
    if (hp == Fixed{})
        return;
    if (hp == view.maxHp)
    {
        view.currentSegmentHp = unit;
        view.remainingLayers = segmentCount - 1;
        return;
    }
    const int64_t fullLayers = hp.raw / unit.raw;
    const Fixed remainder = Fixed::fromRaw(hp.raw % unit.raw);
    if (remainder > Fixed{})
    {
        view.currentSegmentHp = remainder;
        view.remainingLayers = fullLayers;
    }
    else
    {
        view.currentSegmentHp = unit;
        view.remainingLayers = std::max<int64_t>(0, fullLayers - 1);
    }
}

// 作者 skill_ai_auto 首个正数标识能在 SkillAiDef 表中找到才允许自动施法；
// 空字段或悬空引用都为假，组合、概率与次数门槛不属于视图职责。
bool skillAiAutoPermitted(const ArtifactSlotState& slot)
{
    if (slot.armamentId == 0)
        return false;
    const auto* row = artifact::rules::findStarRow(slot.armamentId, slot.occupation, slot.star);
    if (!row || row->skill.skillAiAuto.empty())
        return false;
    const int64_t id = row->skill.skillAiAuto.front();
    if (id <= 0 || id > INT32_MAX)
        return false;
    return conf::Config::instance().find<conf::battle::SkillAiDef>(static_cast<int32_t>(id)) != nullptr;
}
}  // namespace

// 按 hotbar_slot 表顺序读取装配栏各栏位绑定的技能簿槽位。
std::vector<HotbarRow> hotbarRows(const World& world, Entity entity)
{
    std::vector<HotbarRow> rows;
    const auto& ecs = world.ecs();
    if (!ecs.alive(entity) || hidden(ecs, entity))
        return rows;
    const auto* book = ecs.tryGet<SkillBookComponent>(entity);
    if (!book)
        return rows;
    const auto& slots = conf::Config::instance().table<conf::HotbarSlotConfig>();
    for (size_t i = 0; i < slots.size(); ++i)
    {
        HotbarRow row;
        row.slotId = slots[i].id;
        row.page   = slots[i].page;
        const int32_t slotIndex = book->hotbar[i];
        if (slotIndex != kNoSkill)
        {
            row.leafId  = slotLeafId(*book, slotIndex);
            row.entry   = book->entries[static_cast<size_t>(slotIndex)];
            row.skillId = slotFirstSkill(*book, slotIndex);
        }
        rows.push_back(std::move(row));
    }
    return rows;
}

// 按学习顺序读取固定按键动作条目及其技能簿槽位。
std::vector<BasicActionRow> basicActionRows(const World& world, Entity entity)
{
    std::vector<BasicActionRow> rows;
    const auto& ecs = world.ecs();
    if (!ecs.alive(entity) || hidden(ecs, entity))
        return rows;
    const auto* book = ecs.tryGet<SkillBookComponent>(entity);
    if (!book)
        return rows;
    for (size_t i = 0; i < book->entries.size(); ++i)
    {
        const auto& key = book->entries[i];
        if (key.kind != SkillEntryKind::BasicAction)
            continue;
        const auto slotIndex = static_cast<int32_t>(i);
        rows.push_back({static_cast<conf::EnumBasicAction>(key.value), slotLeafId(*book, slotIndex),
                        slotFirstSkill(*book, slotIndex), key});
    }
    return rows;
}

// 读取玩家生命、魔法和能量。
PlayerHudView readPlayerHud(const World& world, Entity player)
{
    PlayerHudView view;
    const auto& ecs = world.ecs();
    if (!ecs.alive(player) || hidden(ecs, player))
        return view;
    const auto* identity = ecs.tryGet<IdentityComponent>(player);
    const auto* health   = ecs.tryGet<HealthComponent>(player);
    if (!identity || !health)
        return view;
    view.valid  = true;
    view.roleId = identity->configId;
    view.level  = identity->level;
    view.hp     = health->hp;
    view.maxHp  = health->maxHp;
    view.mp     = health->mp;
    view.maxMp  = health->maxMp;
    view.ep     = health->ep;
    view.maxEp  = health->maxEp;
    return view;
}

// 读取技能池槽位的第一条技能冷却。
SkillCooldownView readSlotCooldown(const World& world, Entity player, SkillEntryKey entry)
{
    SkillCooldownView view;
    const auto& ecs = world.ecs();
    if (!ecs.alive(player) || hidden(ecs, player))
        return view;
    const auto* book = ecs.tryGet<SkillBookComponent>(player);
    if (!book)
        return view;
    int32_t slotIndex = -1;
    for (size_t i = 0; i < book->entries.size(); ++i)
    {
        if (book->entries[i] != entry)
            continue;
        slotIndex = static_cast<int32_t>(i);
        break;
    }
    if (slotIndex < 0)
        return view;
    for (const auto& skill : book->skills)
    {
        if (skill.slot != slotIndex)
            continue;
        view.cooling  = skill.timing;
        view.remainMs = skill.cd;
        view.maxMs    = skill.coldMaxTime;
        return view;
    }
    return view;
}

// 读取玩家两行神器槽事实；实体不可见或无组件时返回空，组件存在时恒为两行。
std::vector<ArtifactSlotView> artifactRows(const World& world, Entity player)
{
    std::vector<ArtifactSlotView> rows;
    const auto& ecs = world.ecs();
    if (!ecs.alive(player) || hidden(ecs, player))
        return rows;
    const auto* slots = ecs.tryGet<ArtifactSlotsComponent>(player);
    if (!slots)
        return rows;
    rows.reserve(kArtifactSlotCount);
    for (size_t i = 0; i < kArtifactSlotCount; ++i)
    {
        const auto& slot = slots->slots[i];
        ArtifactSlotView row;
        row.occupied           = slot.armamentId != 0;
        row.index              = static_cast<int32_t>(i + 1);
        row.armamentId         = slot.armamentId;
        row.occupation         = slot.occupation;
        row.star               = slot.star;
        row.skillId            = slot.skillId;
        row.cdLeft             = slot.cdLeft;
        row.delayLeft          = slot.delayLeft;
        row.disabled           = slot.disabled;
        row.castReady          = artifact::rules::canCast(world, player, slot);
        row.skillAiAutoPermitted = skillAiAutoPermitted(slot);
        row.displayRemain      = slot.delayLeft > Fixed{} ? slot.delayLeft : slot.cdLeft;
        row.displayActive      = row.displayRemain > Fixed{};
        rows.push_back(row);
    }
    return rows;
}

// 收集未移除的 Buff 实例。
void collectActiveBuffs(const World& world, Entity player, std::vector<ActiveBuffView>& out)
{
    out.clear();
    const auto& ecs = world.ecs();
    if (!ecs.alive(player) || hidden(ecs, player))
        return;
    const auto* list = ecs.tryGet<BuffListComponent>(player);
    if (!list)
        return;
    for (const auto& inst : list->instances)
    {
        if (inst.removing)
            continue;
        out.push_back({inst.id, inst.stacks});
    }
}

// 读取目标血条。
TargetBarView readTargetBar(const World& world, Entity target)
{
    TargetBarView view;
    const auto& ecs = world.ecs();
    if (!ecs.alive(target) || hidden(ecs, target))
        return view;
    const auto* identity = ecs.tryGet<IdentityComponent>(target);
    const auto* health   = ecs.tryGet<HealthComponent>(target);
    if (!identity || !health || health::rules::isDead(*health))
        return view;
    view.valid    = true;
    view.roleId   = identity->configId;
    view.roleType = identity->roleType;
    view.level    = identity->level;
    view.hp       = health->hp;
    view.maxHp    = health->maxHp;
    if (const auto* role = conf::Config::instance().find<conf::battle::RoleDef>(identity->configId))
    {
        view.nameId     = role->nameId;
        view.hpBarCount = role->hpBarCount;
    }
    if (const auto slot = roomHpBarSlot(identity->roleType))
    {
        const auto& hpBarMultipliers = ecs.singleton<RoomState>().config.monsterHpBar;
        if (*slot < hpBarMultipliers.size())
            view.hpBarMultiplier = hpBarMultipliers[*slot];
    }
    projectTargetSegments(view);
    return view;
}

// 读取房间流程与本地玩家连击评价。
BattleRoomView readBattleRoom(const World& world, Entity localPlayer)
{
    BattleRoomView view;
    const auto& room = world.ecs().singleton<RoomState>();
    const auto& run = world.ecs().singleton<CopyRunState>();
    const auto* stage = room::rules::selectedStage(world);
    view.enabled      = room.enabled;
    view.paused       = room.paused;
    view.copyId       = world.setup().copyId;
    view.roomId       = room.roomId;
    view.stageId      = stage ? stage->id : 0;
    view.gameSeconds  = room.pvp ? room.gameSeconds : run.elapsedSeconds;
    view.hasNextRoom  = roomHasNextRoom(room.config);
    view.returnToTown = room.returnToTown;
    view.state        = room.state;
    view.pendingEmpty = room.pending.empty();
    view.wave         = room.wave;
    view.totalWaves   = room.config.battleRuleType == static_cast<int32_t>(mugen::EnumBattleRule::Defense)
                            ? static_cast<int32_t>(room.config.battleRuleParam.size())
                            : (room.config.monsterIds.empty() ? 0 : 1);
    view.usedRevives  = run.usedRevives;
    view.maxRevives   = room::rules::maxRevives(world);
    view.reviving     = room.reviving;
    view.victory      = room.victory;
    view.failure      = room.failure;
    if (world.ecs().alive(localPlayer))
        if (const auto* combo = world.ecs().tryGet<ComboMeterComponent>(localPlayer))
        {
            view.comboCount      = combo->count;
            view.comboGrade      = combo->grade;
            view.comboExperience = combo->exp;
            view.maxCombo        = combo->maxCount;
            view.maxEvaluate     = combo->maxGrade;
        }
    return view;
}
}  // namespace mugen::sim::view
