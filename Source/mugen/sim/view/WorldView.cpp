#include "mugen/sim/view/WorldView.h"

#include "mugen/sim/World.h"
#include "mugen/sim/buff/BuffComponents.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/life/LifeComponents.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/conf/ProfessionRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/GameDef.h"
#include "mugen/conf/battle/AbilityDef.h"
#include "mugen/conf/battle/AiDef.h"
#include "mugen/conf/battle/BuffDef.h"
#include "mugen/conf/battle/ClipDef.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/conf/battle/SkillDef.h"

#include <algorithm>
#include <array>
#include <set>

namespace mugen::sim
{
namespace
{
// 待回收或休眠的实体对表现层不可见。
bool hidden(const WorldECS& ecs, Entity entity)
{
    return ecs.has<DespawningComponent>(entity) || ecs.has<InactiveComponent>(entity);
}

// 身份种类映射到可视种类；召唤物与角色共用 Role。
VisualEntityKind visualKind(SpawnKind kind)
{
    switch (kind)
    {
    case SpawnKind::Effect:
        return VisualEntityKind::Effect;
    case SpawnKind::Obstacle:
        return VisualEntityKind::Obstacle;
    case SpawnKind::Goods:
        return VisualEntityKind::Goods;
    case SpawnKind::Portal:
        return VisualEntityKind::Portal;
    case SpawnKind::Role:
        return VisualEntityKind::Role;
    }
    return VisualEntityKind::Role;
}

// 残影由当前片段绑定决定，零值 cue 仍表示存在；不依赖时间轴推进游标。
bool clipGhostActive(const WorldECS& ecs, Entity entity, SpawnKind kind)
{
    const auto* timeline = ecs.tryGet<ActionTimelineComponent>(entity);
    if (!timeline || timeline->clipId <= 0)
        return false;

    const auto& config = conf::Config::instance();
    const std::vector<conf::battle::ClipCue>* cues = nullptr;
    switch (kind)
    {
    case SpawnKind::Role:
        if (const auto* clip = config.find<conf::battle::ClipDef>(timeline->clipId))
            cues = &clip->cues;
        break;
    case SpawnKind::Effect:
        if (const auto* clip = config.find<conf::battle::EffectClipDef>(timeline->clipId))
            cues = &clip->cues;
        break;
    case SpawnKind::Obstacle:
    case SpawnKind::Goods:
    case SpawnKind::Portal:
        break;
    }
    return cues && std::any_of(cues->begin(), cues->end(), [](const conf::battle::ClipCue& cue) {
        return cue.kind == conf::battle::ClipCueKind::Ghost;
    });
}

// 爆气残影只认已生效且未移除的 Buff，施法标记本身不能开启残影。
bool acquiredCrazyGhostActive(const WorldECS& ecs, Entity entity)
{
    const auto* list = ecs.tryGet<BuffListComponent>(entity);
    if (!list)
        return false;
    for (const auto& instance : list->instances)
    {
        if (instance.removing || !instance.latched)
            continue;
        const auto* def = conf::Config::instance().find<conf::battle::BuffDef>(instance.id);
        if (!def || def->status != conf::battle::LowerStatus::Lowered)
            continue;
        if (std::any_of(def->onEnter.begin(), def->onEnter.end(), [](const conf::battle::BuffOp& op) {
                return op.effect == conf::battle::OpEffect::Active && op.kind == conf::battle::BuffOpKind::EnterCrazy;
            }))
            return true;
    }
    return false;
}

}  // namespace

namespace view
{
// 战斗取当前房间，城镇取初始房间。同图重入靠地图进入帧区分。
MapPresentationView readMapPresentation(const World& world)
{
    const auto& region = world.ecs().singleton<MapRegion>();
    const int32_t roomId = world.setup().mode == WorldMode::Battle
                               ? world.ecs().singleton<RoomState>().roomId
                               : world.setup().roomId;
    return {region.mapKey, roomId, region.enteredFrame};
}

// 按当前帧计算警告进度，阻塞到期后继续计时，供表现尾段使用。
BossWarningView readBossWarning(const World& world)
{
    const auto& room = world.ecs().singleton<RoomState>();
    const auto& warning = room.warning;
    BossWarningView result;
    result.present = warning.durationFrames > 0;
    result.blocking = room::rules::bossWarningBlocking(world);
    result.roomId = room.roomId;
    result.startFrame = warning.startFrame;
    result.durationFrames = warning.durationFrames;
    result.elapsedFrames = result.present && world.frame() > warning.startFrame ? world.frame() - warning.startFrame : 0;
    result.resourceId = warning.resourceId;
    result.animation = warning.animation;
    result.bossSpineId = warning.bossSpineId;
    return result;
}

uint64_t worldFrame(const World& world)
{
    return world.frame();
}

Fixed worldDtMs(const World& world)
{
    return world.ecs().singleton<WorldClock>().dtMs;
}

Fixed logicDtMs()
{
    return kLogicDtMs;
}

// 借用世界当前事件队列，跨帧交付需由调用方保存副本。
const std::vector<PresentationEvent>& worldEvents(const World& world)
{
    return world.ecs().singleton<PresentationEvents>().events;
}

// 观察者决定敌对隐身过滤。实体死亡后只要仍在场，就能继续显示死亡动作。
void collectVisualEntities(const World& world, std::vector<VisualEntityView>& out, ViewerContext viewer)
{
    size_t count = 0;
    const auto& ecs = world.ecs();
    const IdentityComponent* viewerIdentity = nullptr;
    if (viewer.has_value())
    {
        const bool validViewer = ecs.alive(*viewer) && ecs.has<IdentityComponent>(*viewer);
        if (!validViewer)
        {
            MG_LOG_E("Visual entity viewer {} must be alive and have IdentityComponent", viewer->value);
            MG_ASSERT(validViewer && "Visual entity viewer must be alive and have IdentityComponent");
            return;
        }
        viewerIdentity = &ecs.get<IdentityComponent>(*viewer);
    }
    ecs.each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (hidden(ecs, entity))
            return;
        const auto* flags = ecs.tryGet<StatusFlagsComponent>(entity);
        const bool stealthActive = flags && flags->active(ExtraState::Stealth);
        std::optional<bool> hostileToViewer;
        if (viewerIdentity)
            hostileToViewer = hasAny(viewerIdentity->hostileMask, identity.camp);
        if (stealthActive && hostileToViewer && *hostileToViewer)
            return;
        // 复用调用方快照槽位和字符串容量；动作未变化时不重写字符串。
        if (count == out.size())
            out.emplace_back();
        auto& view = out[count++];
        view.entity   = entity;
        view.kind     = visualKind(identity.kind);
        view.configId = identity.configId;
        view.position = {};
        view.towardX = 1;
        view.vectorZ = Fixed::fromInt(1);
        view.loop = true;
        view.timeMs = {};
        view.actionScale = Fixed::fromInt(1);
        view.roleActivity = VisualRoleActivity::Other;
        view.stealthActive = stealthActive;
        view.hostileToViewer = hostileToViewer;
        view.vertexPos = {};
        view.hpRatio = {};
        view.showOverheadHp = false;
        view.transformOriginal = {};
        view.returnedToOriginalForm = false;
        if (view.kind == VisualEntityKind::Role)
        {
            if (const auto* link = ecs.tryGet<TransformLinkComponent>(entity);
                link && !link->members.empty() && link->members.front() != entity)
            {
                view.transformOriginal = link->members.front();
                const auto* original = ecs.tryGet<IdentityComponent>(view.transformOriginal);
                view.returnedToOriginalForm = original && original->kind == SpawnKind::Role &&
                                              original->configId == identity.configId;
            }
            view.vertexPos = conf::Config::instance().get<conf::battle::RoleDef>(identity.configId).vertexPos;
            if (const auto* state = ecs.tryGet<RoleStateComponent>(entity))
            {
                if (state->state == RoleStateId::Idle)
                    view.roleActivity = VisualRoleActivity::Idle;
                else if (state->state == RoleStateId::Walk || state->state == RoleStateId::Run)
                    view.roleActivity = VisualRoleActivity::Moving;
            }
        }
        if (const auto* health = ecs.tryGet<HealthComponent>(entity))
        {
            if (health->maxHp > Fixed{})
            {
                // 先限制分子，与比例截断等价，并避免越界生命值导致定点除法溢出。
                view.hpRatio = std::clamp(health->hp, Fixed{}, health->maxHp) / health->maxHp;
            }
            view.showOverheadHp = view.kind == VisualEntityKind::Role &&
                                  (identity.roleType == EntityRoleType::kMonster ||
                                   identity.roleType == EntityRoleType::kMonsterMachine) &&
                                  !health::rules::isDead(*health);
        }
        if (const auto* transform = ecs.tryGet<TransformComponent>(entity))
        {
            view.position = transform->position;
            view.towardX  = transform->towardX;
            view.vectorZ  = transform->vectorZ;
        }
        if (const auto* motion = ecs.tryGet<MotionStateComponent>(entity))
        {
            if (view.motionFile != motion->motionFile)
                view.motionFile = motion->motionFile;
            if (view.motionName != motion->motionName)
                view.motionName = motion->motionName;
            if (view.entryId != motion->entryId)
                view.entryId = motion->entryId;
            view.loop       = motion->loop;
            view.timeMs     = motion->timeMs;
            view.actionScale = motion->rate;
            if (ecs.has<StatsComponent>(entity))
                view.actionScale *= ecs.get<StatsComponent>(entity).finalStat(conf::battle::BuffStat::ActionScale);
        }
        else
        {
            view.motionFile.clear();
            view.motionName.clear();
            view.entryId.clear();
        }
        view.ghostActive = clipGhostActive(ecs, entity, identity.kind) || acquiredCrazyGhostActive(ecs, entity);
        view.ghostSamplingPaused = false;
        if (const auto* pause = ecs.tryGet<PauseComponent>(entity))
        {
            view.ghostSamplingPaused = pause->paused;
            if (pause->paused)
                view.actionScale = {};
        }
    });
    out.resize(count);
}

// 收集实体的 Buff Spine 所需只读事实，包括等待移除的实例。
void collectBuffPresentation(const World& world, Entity entity, std::vector<BuffPresentationView>& out)
{
    out.clear();
    const auto& ecs = world.ecs();
    if (!ecs.alive(entity) || hidden(ecs, entity))
        return;
    const auto* list = ecs.tryGet<BuffListComponent>(entity);
    if (!list)
        return;
    out.reserve(list->instances.size());
    for (const auto& instance : list->instances)
        out.push_back({instance.serial, instance.id, instance.removing});
}

// 按实例顺序收集全部生效来源，首个来源决定样式和开场缩放。
ProtectionOutlineView readProtectionOutline(const World& world, Entity entity)
{
    ProtectionOutlineView result;
    const auto& ecs = world.ecs();
    if (!ecs.alive(entity) || hidden(ecs, entity))
        return result;
    const auto* identity = ecs.tryGet<IdentityComponent>(entity);
    const auto* list = ecs.tryGet<BuffListComponent>(entity);
    if (!identity || identity->kind != SpawnKind::Role || !list)
        return result;
    for (const auto& instance : list->instances)
    {
        if (instance.removing || !instance.latched)
            continue;
        const auto* def = conf::Config::instance().find<conf::battle::BuffDef>(instance.id);
        if (!def || def->status != conf::battle::LowerStatus::Lowered)
            continue;
        for (const auto& op : def->persistent)
        {
            if (op.effect != conf::battle::OpEffect::Active || op.kind != conf::battle::BuffOpKind::Visual)
                continue;
            ProtectionOutlineKind kind = ProtectionOutlineKind::None;
            if (op.visual == conf::battle::VisualKind::SuperArmorOutline)
                kind = ProtectionOutlineKind::SuperArmor;
            else if (op.visual == conf::battle::VisualKind::WhiteFrame)
                kind = ProtectionOutlineKind::WhiteFrame;
            if (kind == ProtectionOutlineKind::None)
                continue;
            result.sourceSerials.push_back(instance.serial);
            if (result.kind == ProtectionOutlineKind::None)
            {
                result.kind = kind;
                result.serial = instance.serial;
                result.buffId = instance.id;
                result.openingZoom = kind == ProtectionOutlineKind::SuperArmor &&
                                     def->presentation.spineStep.size() >= 4 &&
                                     def->presentation.spineStep[3] == 1;
            }
            break;
        }
    }
    return result;
}

// 槽位未绑定或句柄已失效时返回空实体。
Entity playerEntity(const World& world, uint32_t slot)
{
    const auto& slots = world.ecs().singleton<PlayerSlots>().entities;
    const auto it     = slots.find(slot);
    if (it == slots.end())
        return {};
    return world.ecs().alive(it->second) ? it->second : Entity{};
}

// 收集当前可见角色与召唤物的世界坐标，供回滚纠偏采样。
void collectRolePositions(const World& world, std::vector<std::pair<Entity, FixedVec3>>& out)
{
    out.clear();
    const auto& ecs = world.ecs();
    ecs.each<IdentityComponent, TransformComponent>([&](Entity entity, const IdentityComponent& identity,
                                                        const TransformComponent& transform) {
        if (hidden(ecs, entity))
            return;
        const bool summon = ecs.has<SummonComponent>(entity) || identity.roleType == EntityRoleType::kSummon;
        if (identity.kind != SpawnKind::Role && !summon)
            return;
        out.push_back({entity, transform.position});
    });
}

// 读取实体世界坐标；不可见或缺失变换时返回假。
bool readEntityPosition(const World& world, Entity entity, FixedVec3& outPos)
{
    const auto& ecs = world.ecs();
    if (!ecs.alive(entity) || hidden(ecs, entity))
        return false;
    const auto* transform = ecs.tryGet<TransformComponent>(entity);
    if (!transform)
        return false;
    outPos = transform->position;
    return true;
}

// 召唤物也可提供角色身份。
EntityRoleInfoView readEntityRoleInfo(const World& world, Entity entity)
{
    EntityRoleInfoView view;
    const auto& ecs = world.ecs();
    if (!ecs.alive(entity) || hidden(ecs, entity))
        return view;
    const auto* identity = ecs.tryGet<IdentityComponent>(entity);
    if (!identity)
        return view;
    const bool summon = ecs.has<SummonComponent>(entity) || identity->roleType == EntityRoleType::kSummon;
    if (identity->kind != SpawnKind::Role && !summon)
        return view;
    view.valid    = true;
    view.roleId   = identity->configId;
    view.roleType = identity->roleType;
    view.camp     = identity->camp;
    return view;
}

// 仅活动角色或含活动形态的变身组能承载外观意图；组首身份稳定代表原形。
std::optional<AppearanceOwnerView> readAppearanceOwner(const World& world, Entity entity)
{
    const auto& ecs = world.ecs();
    const auto* identity = ecs.tryGet<IdentityComponent>(entity);
    if (!identity || identity->kind != SpawnKind::Role || ecs.has<DespawningComponent>(entity))
        return std::nullopt;

    const auto* link = ecs.tryGet<TransformLinkComponent>(entity);
    if (!link)
    {
        if (ecs.has<InactiveComponent>(entity))
            return std::nullopt;
        return AppearanceOwnerView{entity, identity->configId};
    }
    // 每次变身都休眠旧形态并追加新形态，只有末尾成员可能仍在场。
    if (link->members.empty())
        return std::nullopt;
    const Entity active = link->members.back();
    if (!ecs.alive(active) || hidden(ecs, active))
        return std::nullopt;

    const Entity original = link->members.front();
    const auto* originalIdentity = ecs.tryGet<IdentityComponent>(original);
    if (!originalIdentity || originalIdentity->kind != SpawnKind::Role ||
        ecs.has<DespawningComponent>(original))
        return std::nullopt;
    return AppearanceOwnerView{original, originalIdentity->configId};
}

// 走跑状态取自状态机，位移速度单独提供。
TownMovementView readTownMovement(const World& world, Entity entity)
{
    TownMovementView view;
    const auto& ecs = world.ecs();
    if (!ecs.alive(entity) || hidden(ecs, entity))
        return view;
    const auto* transform = ecs.tryGet<TransformComponent>(entity);
    if (!transform)
        return view;
    view.valid    = true;
    view.position = transform->position;
    view.towardX  = transform->towardX;
    if (const auto* displacement = ecs.tryGet<DisplacementComponent>(entity))
        view.velocity = displacement->velocity;
    if (const auto* motion = ecs.tryGet<MotionStateComponent>(entity))
        view.motionName = motion->motionName;
    if (const auto* state = ecs.tryGet<RoleStateComponent>(entity))
        view.moving = state->state == RoleStateId::Walk || state->state == RoleStateId::Run;
    return view;
}

}  // namespace view
}  // namespace mugen::sim
