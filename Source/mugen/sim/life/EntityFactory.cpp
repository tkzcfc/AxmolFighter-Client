#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/World.h"
#include "mugen/sim/artifact/ArtifactRules.h"
#include "mugen/sim/buff/BuffInternal.h"
#include "mugen/sim/role/RoleSpawn.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/skill/TimelineRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ProfessionRules.h"
#include "mugen/conf/GameDef.h"
#include "mugen/avatar/AvatarPaths.h"
#include <algorithm>
#include <optional>

namespace mugen::sim
{
namespace life::rules
{
void inheritBuffs(World& world, Entity from, Entity to, int32_t flag);
}
namespace
{
// 由 resSpineId 解析动作文件。
std::string motionFile(int32_t resSpineId)
{
    const auto* spine = conf::Config::instance().find<conf::ResSpineConfig>(resSpineId);
    return spine ? AvatarPaths::motionFileFromSpine(spine->fileName) : std::string{};
}
// 骨骼缩放。碰撞框按 TransformComponent.scale 换到世界坐标。
Fixed spineScale(int32_t resSpineId)
{
    const auto* spine = conf::Config::instance().find<conf::ResSpineConfig>(resSpineId);
    return spine ? spine->scale : Fixed::fromInt(1);
}
// 召唤根：主人若也是召唤则取其根，否则主人自己。
Entity summonRoot(World& world, Entity owner)
{
    if (owner.value == 0 || !world.ecs().alive(owner))
        return owner;
    if (const auto* summon = world.ecs().tryGet<SummonComponent>(owner))
        return summon->root.value != 0 ? summon->root : owner;
    if (const auto* identity = world.ecs().tryGet<IdentityComponent>(owner))
        if (identity->rootOwner.value != 0)
            return identity->rootOwner;
    return owner;
}

// 由 SpawnRequest 装配一个角色实体（原型装配，移植旧实现 RoleSpawner::spawnRole）。
Entity materializeRole(World& world, const SpawnRequest& request, SpawnStage stage)
{
    const auto* row = conf::Config::instance().find<conf::battle::RoleDef>(request.configId);
    if (!row)
    {
        MG_LOG_E("SpawnFlushSystem: missing role config {}", request.configId);
        MG_ASSERT(row != nullptr && "SpawnFlushSystem: missing role config");
        return {};
    }
    const PlayerSetup* playerSetup = nullptr;
    if (request.hasPlayerSlot)
    {
        playerSetup = findPlayerSetup(world.setup(), request.playerSlot);
        if (!playerSetup)
        {
            MG_LOG_E("Controlled spawn slot {} has no PlayerSetup", request.playerSlot);
            MG_ASSERT(playerSetup != nullptr && "Controlled spawn slot has no PlayerSetup");
            return {};
        }
    }
    auto& ecs = world.ecs();
    const Entity entity = ecs.create();

    IdentityComponent identity;
    identity.kind        = SpawnKind::Role;
    identity.configId    = request.configId;
    identity.camp        = static_cast<EntityCamp>(request.camp != 0 ? request.camp : row->monsterCamps);
    identity.hostileMask = role::rules::hostileMask(identity.camp);
    identity.roleType    = static_cast<EntityRoleType>(row->roleType);
    identity.roleTags    = row->roleTags;
    identity.level       = request.level;
    identity.aiDifficulty = request.aiDifficulty;
    if (request.hasPlayerSlot)
        identity.playerSlot = request.playerSlot;
    identity.owner     = request.owner;
    identity.rootOwner = summonRoot(world, request.owner);
    identity.born      = {world.frame(), stage};
    identity.ordinal   = ecs.singleton<SpawnRegistry>().next(request.configId);
    ecs.add(entity, identity);

    TransformComponent transform;
    transform.position = request.position;
    transform.towardX  = request.towardX == -1 ? -1 : 1;
    transform.vectorX  = request.vectorX != Fixed{} ? request.vectorX : Fixed::fromInt(transform.towardX);
    transform.vectorZ  = request.vectorZ;
    transform.scale    = spineScale(row->resSpineId);
    ecs.add(entity, transform);

    MotionStateComponent motion;
    motion.motionFile = motionFile(row->resSpineId);
    motion.motionName = "stand";
    motion.timeMs     = {};
    motion.loop       = true;
    motion.playing    = true;
    motion.rate       = Fixed::fromInt(1);
    ecs.add(entity, motion);

    StatsComponent stats;
    stats.base = role::rules::loadAttributes(*row, request.level);
    if (identity.roleType == EntityRoleType::kSummon && request.owner.value != 0 &&
        ecs.has<StatsComponent>(request.owner))
    {
        const auto& ownerStats = ecs.get<StatsComponent>(request.owner);
        for (size_t i = 0; i < stats.base.size(); ++i)
            stats.base[i] = ownerStats.value(static_cast<StatId>(i)) *
                              (i < row->attributeRate.size() ? row->attributeRate[i] : Fixed::fromInt(1));
    }
    ecs.add(entity, stats);

    HealthComponent health;
    health.maxHp  = stats.maxHp();
    health.hp     = health.maxHp;
    health.prevHp = health.hp;
    health.prevEp = health.ep;
    if (identity.roleType == EntityRoleType::kMachine)
        health.machineHitsRemaining = row->hitCount;
    ecs.add(entity, health);

    ecs.add(entity, StatusFlagsComponent{});
    ecs.add(entity, PauseComponent{});
    ecs.add(entity, IntentComponent{});
    ecs.add(entity, BuffListComponent{});
    ecs.add(entity, AbilityListComponent{});
    ecs.add(entity, TauntTableComponent{});
    ecs.add(entity, ComboMeterComponent{});
    ecs.add(entity, AngerComponent{});

    RoleStateComponent roleState;
    roleState.state = RoleStateId::Idle;
    roleState.prev  = RoleStateId::Idle;
    ecs.add(entity, roleState);

    HitStateComponent hitState;
    hitState.rigidity  = Fixed::fromInt(row->rigidity);
    hitState.weight    = row->weight;
    hitState.fatigue   = Fixed::fromInt(row->fatigue);
    hitState.hitCounts = 1;
    hitState.stiffTime = Fixed::fromInt(row->hitStiffTime);
    ecs.add(entity, hitState);

    ecs.add(entity, DisplacementComponent{});

    HitboxesComponent hitboxes;
    hitboxes.radius = Fixed::fromInt(row->radius);
    hitboxes.depth  = Fixed::fromInt(row->depth);
    ecs.add(entity, hitboxes);

    if (playerSetup)
    {
        PlayerControlComponent control;
        control.slot = playerSetup->slot;
        control.clickMode = playerSetup->clickRunMode;
        ecs.add(entity, control);
        ecs.add(entity, PlayerInputStateComponent{});
        // 神器活动槽固定两槽装配；空槽 identity 为 0，请求排空逻辑仍统一生效。
        ecs.add(entity, artifact::rules::buildSlots(*playerSetup));
        ecs.singleton<PlayerSlots>().entities[playerSetup->slot] = entity;
    }
    // 职业角色按装配构建技能簿；怪物无技能簿，仅挂施法状态。
    std::optional<PlayerSetup> loadout;
    if (character_class::fromRoleId(request.configId))
    {
        loadout = loadout::classRoleLoadout(world.setup(), request.configId, identity.playerSlot);
        skill::rules::buildSkillBook(world, entity, *loadout);
    }
    else
    {
        ecs.add(entity, SkillCastComponent{});
        ecs.add(entity, ActionTimelineComponent{});
    }

    BuffContext spawnBuff;
    spawnBuff.applicator = entity;
    spawnBuff.target     = entity;
    for (const int32_t buffId : row->buffIds)
        if (buffId > 0)
            buff::rules::admit(world, entity, buffId, spawnBuff);
    // 职业链已学会的被动条目在出生时接入其 buff，顺序为学习顺序。
    if (loadout)
    {
        for (const int32_t buffId : profession::learnedPassiveBuffIds(loadout->professionId))
            buff::rules::admit(world, entity, buffId, spawnBuff);
    }
    // 神器星级技能的作者 buff 在出生时准入玩法链；specialAbilityIds 不准入。
    if (playerSetup)
        artifact::rules::admitSpawnBuffs(world, entity, *playerSetup);

    if (row->timeRage.size() > 2 && !row->timeRage[1].empty() && row->timeRage[1][0] > 0)
    {
        TimeRageComponent rage;
        rage.remainingSec = Fixed::fromInt(row->timeRage[1][0]);
        for (const int32_t buffId : row->timeRage[2])
            if (buffId > 0)
                rage.buffIds.push_back(buffId);
        if (!rage.buffIds.empty())
            ecs.add(entity, std::move(rage));
    }
    if (request.lifetimeMs > 0 && request.owner.value != 0)
    {
        SummonComponent summon;
        summon.owner        = request.owner;
        summon.root         = identity.rootOwner.value != 0 ? identity.rootOwner : request.owner;
        summon.remainingMs  = Fixed::fromInt(request.lifetimeMs);
        ecs.add(entity, summon);
        life::rules::inheritBuffs(world, request.owner, entity, 1);
    }
    return entity;
}

// 停止会保留根历史，因此出生能否继续还必须检查真实根的回收标签。
bool continueEffectBirth(World& world, Entity entity, AbilityRef creator)
{
    if (!world.ecs().alive(entity) || world.ecs().has<DespawningComponent>(entity))
        return false;
    if (creator.holder.value == 0 && creator.serial == 0)
        return true;
    if (world.ecs().has<DespawningComponent>(creator.holder))
        return false;
    const auto* ability = buff::detail::findAbility(world, creator.holder, creator.serial);
    return ability && std::find(ability->rootEffects.begin(), ability->rootEffects.end(), entity) != ability->rootEffects.end();
}

// 根在首个可重入片段之前登记；配置和请求负载不跨回调借用。
Entity materializeEffect(World& world, const SpawnRequest& request, SpawnStage stage)
{
    const auto* row = conf::Config::instance().find<conf::battle::EffectDef>(request.configId);
    if (!row)
    {
        MG_LOG_E("SpawnFlushSystem: missing effect config {}", request.configId);
        MG_ASSERT(row != nullptr && "SpawnFlushSystem: missing effect config");
        return {};
    }
    const auto def = *row;
    const AbilityRef creator = request.abilityRootCreator;
    const bool abilityRoot = creator.holder.value != 0 || creator.serial != 0;
    if (abilityRoot && (creator.serial == 0 || !buff::detail::findAbility(world, creator.holder, creator.serial) ||
                        world.ecs().has<DespawningComponent>(creator.holder)))
        return {};
    auto& ecs = world.ecs();
    const Entity entity = ecs.create();

    IdentityComponent identity;
    identity.kind        = SpawnKind::Effect;
    identity.configId    = request.configId;
    // 特效自身身份固定为中立阵营（camp=1、hostileMask=30），敌对过滤在碰撞阶段解析至最终主人。
    identity.camp        = EntityCamp::Neutral;
    identity.hostileMask = kHostileToNeutral;
    identity.roleType    = EntityRoleType::kNone;
    identity.owner       = request.owner;
    identity.born        = {world.frame(), stage};
    identity.ordinal     = ecs.singleton<SpawnRegistry>().next(request.configId);
    ecs.add(entity, identity);

    TransformComponent transform;
    transform.position = request.position;
    transform.towardX  = request.towardX == -1 ? -1 : 1;
    transform.vectorX  = request.vectorX;
    transform.vectorZ  = request.vectorZ;
    transform.scale    = spineScale(def.resSpineId);
    ecs.add(entity, transform);

    MotionStateComponent motion;
    motion.motionFile = motionFile(def.resSpineId);
    ecs.add(entity, motion);

    EffectInfoComponent info;
    info.configId    = request.configId;
    info.owner       = request.owner;
    info.skillId     = request.source.skillId;
    info.baseSkillId = request.source.baseSkillId;
    info.slot            = request.source.slot;
    info.attributeSource = request.owner;
    info.creatorKind     = request.source.creatorKind;
    // 没有后继的受击特效记住目标，后续命中复用同一实例。
    if (def.nextEffectId == -1)
        info.hitEntity = request.hitEntity;
    ecs.add(entity, info);
    ecs.add(entity, PauseComponent{});

    HitboxesComponent hitboxes;
    hitboxes.radius = Fixed::fromInt(def.radius);
    hitboxes.depth  = Fixed::fromInt(def.depth);
    ecs.add(entity, hitboxes);

    ecs.add(entity, DisplacementComponent{});
    ecs.add(entity, HitTrackerComponent{});

    LifetimeComponent lifetime;
    lifetime.autoRelease = def.autoRelease;
    ecs.add(entity, lifetime);

    if (def.follow != 0)
    {
        FollowComponent follow;
        follow.target = request.owner;
        follow.mode   = def.follow;
        ecs.add(entity, follow);
    }

    ActionTimelineComponent timeline;
    timeline.clips    = def.clips;
    timeline.index    = 0;
    timeline.finished = def.clips.empty();
    const int32_t firstClip = timeline.finished ? 0 : timeline.clips.front();
    ecs.add(entity, std::move(timeline));
    ecs.add(entity, ContactMemoryComponent{});
    // 此前均为无回调装配，已验证的创建者仍是原序号；非活动本身不取消交付。
    if (abilityRoot)
        buff::detail::findAbility(world, creator.holder, creator.serial)->rootEffects.push_back(entity);
    // 角色时间轴出生后本帧立刻跑特效遍，与旧实现 create 后同帧 update 一致，不 defer。
    // 后继/受击/生命周期在特效遍之后才实体化，第一次推进自然落在下一帧。
    if (firstClip != 0)
    {
        const bool entered = timeline::rules::enterClip(world, entity, firstClip, true, false);
        if (!continueEffectBirth(world, entity, creator))
            return entity;
        if (!entered)
            ecs.get<ActionTimelineComponent>(entity).finished = true;
    }

    BuffContext effectBuff;
    effectBuff.applicator = request.owner;
    effectBuff.target     = request.owner;
    effectBuff.frontSkillId = request.source.baseSkillId > 0 ? request.source.baseSkillId : 0;
    effectBuff.effectId  = request.configId;
    for (const int32_t buffId : def.buffId)
        if (buffId > 0)
        {
            buff::rules::admit(world, request.owner, buffId, effectBuff);
            if (!continueEffectBirth(world, entity, creator))
                return entity;
        }
    if (def.specialabilityId > 0)
    {
        buff::rules::admitAbility(world, request.owner, def.specialabilityId, request.owner);
        if (!continueEffectBirth(world, entity, creator))
            return entity;
    }

    return entity;
}

// 把请求携带的掉落率与放置身份接到已装配实体上；缺省字段不加新组件。
void attachRoomSpawnMetadata(World& world, Entity entity, const SpawnRequest& request)
{
    if (entity.value == 0)
        return;
    auto& ecs = world.ecs();
    if (request.dropRates)
    {
        // 构造阶段若已写入 DropTable（当前只有障碍 spawnObstacle 会加空表），只覆盖掉率并保留已有 goods。
        if (auto* existingTable = ecs.tryGet<DropTableComponent>(entity))
        {
            existingTable->hpRate = request.dropRates->hpRate;
            existingTable->epRate = request.dropRates->epRate;
        }
        else
        {
            DropTableComponent table;
            table.hpRate = request.dropRates->hpRate;
            table.epRate = request.dropRates->epRate;
            ecs.add(entity, table);
        }
    }
    if (request.placement)
    {
        RoomPlacementComponent component;
        component.placement = *request.placement;
        ecs.add(entity, component);
    }
}
}  // namespace

namespace life::rules
{
// 准入 inherit 列表是否含指定标记（1 召唤 / 2 变身）。
bool inheritHas(const conf::battle::BuffDef& def, int32_t flag)
{
    return std::find(def.admission.inherit.begin(), def.admission.inherit.end(), flag) !=
           def.admission.inherit.end();
}

// 把来源身上 inherit 含 flag 的 Buff 同步准入到目标。
void inheritBuffs(World& world, Entity from, Entity to, int32_t flag)
{
    if (!world.ecs().has<BuffListComponent>(from) || !world.ecs().has<BuffListComponent>(to))
        return;
    std::vector<int32_t> ids;
    for (const auto& inst : world.ecs().get<BuffListComponent>(from).instances)
    {
        if (inst.removing)
            continue;
        const auto* def = conf::Config::instance().find<conf::battle::BuffDef>(inst.id);
        if (def && inheritHas(*def, flag))
            ids.push_back(inst.id);
    }
    BuffContext ctx;
    ctx.applicator = from;
    ctx.target     = to;
    for (const int32_t id : ids)
        buff::rules::admit(world, to, id, ctx);
}

// 按请求装配一个实体，再挂上请求携带的掉落率与放置身份。
Entity materialize(World& world, const SpawnRequest& incoming, SpawnStage stage)
{
    const SpawnRequest request = incoming;
    Entity entity;
    if (request.kind == SpawnKind::Role)
        entity = materializeRole(world, request, stage);
    else if (request.kind == SpawnKind::Effect)
        entity = materializeEffect(world, request, stage);
    else if (request.kind == SpawnKind::Obstacle || request.kind == SpawnKind::Goods ||
             request.kind == SpawnKind::Portal)
        entity = room::rules::materialize(world, request, stage);
    else
        return {};
    if (!world.ecs().alive(entity))
        return {};
    attachRoomSpawnMetadata(world, entity, request);
    return entity;
}

// 排空 SpawnRequest 队列并按出生阶段实体化。
void spawnFlush(World& world, SpawnStage stage)
{
    while (!world.ecs().singleton<EventQueue<SpawnRequest>>().empty())
    {
        SpawnRequest request;
        {
            auto& items = world.ecs().singleton<EventQueue<SpawnRequest>>().items;
            request = std::move(items.front());
            items.erase(items.begin());
        }
        // 只移出当前一项，余项始终可被出生回调取消，新请求也按队尾继续交付。
        const Entity entity = materialize(world, request, stage);
        if (entity.value != 0)
        {
            SpawnEvent event;
            event.entity   = entity;
            event.kind     = request.kind;
            event.configId = request.configId;
            event.owner    = request.owner;
            event.ordinal  = world.ecs().get<IdentityComponent>(entity).ordinal;
            world.ecs().singleton<EventQueue<SpawnEvent>>().push(event);
        }
    }
}

// 打上回收标签并入队。已标记的实体不重复。
void despawn(World& world, Entity entity, DespawnReason reason)
{
    if (!world.ecs().alive(entity) || world.ecs().has<DespawningComponent>(entity))
        return;
    world.ecs().add(entity, DespawningComponent{});
    world.ecs().singleton<EventQueue<DespawnRequest>>().push({entity, reason});
}
}  // namespace life::rules
}  // namespace mugen::sim
