#include "mugen/sim/view/HudView.h"

#include "mugen/sim/World.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/tables/LoadoutTables.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/core/StdC.h"

#include <optional>

namespace mugen::sim::view
{
namespace
{
// 实体当前装配：与出生时构建技能簿使用同一来源。非职业角色没有装配。
std::optional<PlayerSetup> entityLoadout(const World& world, const IdentityComponent& identity)
{
    if (!character_class::fromRoleId(identity.configId))
        return std::nullopt;
    return loadout::classRoleLoadout(world.setup(), identity.configId, identity.playerSlot);
}

// 技能簿槽位首段技能的配置 id；槽位无技能返回 -1。
int32_t slotFirstSkill(const SkillBookComponent& book, int32_t slotIndex)
{
    for (const auto& skill : book.skills)
        if (skill.slot == slotIndex)
            return skill.configId;
    return -1;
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
}  // namespace

// 按 hotbar_slot 表顺序读取装配栏各栏位绑定的技能簿槽位。
std::vector<HotbarRow> hotbarRows(const World& world, Entity entity)
{
    std::vector<HotbarRow> rows;
    const auto& ecs = world.ecs();
    if (!ecs.alive(entity) || hidden(ecs, entity))
        return rows;
    const auto* identity = ecs.tryGet<IdentityComponent>(entity);
    const auto* book     = ecs.tryGet<SkillBookComponent>(entity);
    if (!identity || !book)
        return rows;
    const auto setup = entityLoadout(world, *identity);
    if (!setup)
        return rows;
    const auto& slots = conf::Config::instance().table<conf::HotbarSlotConfig>();
    for (size_t i = 0; i < slots.size(); ++i)
    {
        HotbarRow row;
        row.slotId = slots[i].id;
        row.page   = slots[i].page;
        row.leafId = setup->hotbarLeafIds[i];
        const int32_t slotIndex = book->hotbar[i];
        if (slotIndex != kNoSkill)
        {
            row.poolSlot = book->slots[static_cast<size_t>(slotIndex)];
            row.skillId  = slotFirstSkill(*book, slotIndex);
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
    const auto* identity = ecs.tryGet<IdentityComponent>(entity);
    if (!identity || !ecs.has<SkillBookComponent>(entity))
        return rows;
    const auto setup = entityLoadout(world, *identity);
    if (!setup)
        return rows;
    for (const auto& entry : skill::rules::loadoutEntries(*setup))
    {
        if (entry.basicAction == conf::EnumBasicAction::None)
            continue;
        rows.push_back({entry.basicAction, entry.leafId, entry.skillId, std::string(entry.slot)});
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
SkillCooldownView readSlotCooldown(const World& world, Entity player, std::string_view poolSlot)
{
    SkillCooldownView view;
    const auto& ecs = world.ecs();
    if (!ecs.alive(player) || hidden(ecs, player))
        return view;
    const auto* book = ecs.tryGet<SkillBookComponent>(player);
    if (!book)
        return view;
    int32_t slotIndex = -1;
    for (size_t i = 0; i < book->slots.size(); ++i)
    {
        if (book->slots[i] != poolSlot)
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
    if (!identity || !health || health->isDead())
        return view;
    view.valid    = true;
    view.roleId   = identity->configId;
    view.roleType = identity->roleType;
    view.level    = identity->level;
    view.hp       = health->hp;
    view.maxHp    = health->maxHp;
    return view;
}

// 读取房间流程与本地玩家连击评价。
BattleRoomView readBattleRoom(const World& world, Entity localPlayer)
{
    BattleRoomView view;
    const auto& room = world.ecs().singleton<RoomState>();
    view.enabled      = room.enabled;
    view.paused       = room.paused;
    view.copyId       = room.copyId;
    view.roomId       = room.roomId;
    view.stageId      = room.stageId;
    view.gameSeconds  = room.gameSeconds;
    view.hasNextRoom  = roomHasNextRoom(room.config);
    view.returnToTown = room.returnToTown;
    view.state        = room.state;
    view.pendingEmpty = room.pending.empty();
    view.wave         = room.wave;
    view.totalWaves   = room.config.battleRuleType == static_cast<int32_t>(mugen::EnumBattleRule::Defense)
                            ? static_cast<int32_t>(room.config.battleRuleParam.size())
                            : (room.config.monsterIds.empty() ? 0 : 1);
    view.usedRevives  = room.usedRevives;
    view.maxRevives   = room.maxRevives;
    view.reviving     = room.reviving;
    view.victory      = room.victory;
    view.failure      = room.failure;
    if (world.ecs().alive(localPlayer))
        if (const auto* combo = world.ecs().tryGet<ComboMeterComponent>(localPlayer))
        {
            view.maxCombo    = combo->maxCount;
            view.maxEvaluate = combo->maxGrade;
        }
    return view;
}
}  // namespace mugen::sim::view
