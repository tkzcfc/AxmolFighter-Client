#include "mugen/sim/life/EffectAssembly.h"
#include "mugen/sim/Events.h"
#include "mugen/sim/World.h"
#include "mugen/sim/buff/AbilityRules.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/sim/skill/TimelineRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/GameDef.h"
#include "mugen/avatar/data/SpineAssetQuery.h"
#include <string>
#include <utility>

namespace mugen::sim::life::rules
{
namespace
{
// 骨骼缩放。碰撞框按 TransformComponent.scale 换到世界坐标。
Fixed spineScale(int32_t resSpineId)
{
    const auto* spine = conf::Config::instance().find<conf::ResSpineConfig>(resSpineId);
    return spine ? spine->scale : Fixed::fromInt(1);
}
}  // namespace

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
    if (!buff::rules::validRootCreator(world, creator))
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
    motion.motionFile = avatar::motionFile(def.resSpineId);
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
    buff::rules::registerRoot(world, creator, entity);
    // 角色时间轴出生后本帧立刻跑特效遍，与旧实现 create 后同帧 update 一致，不 defer。
    // 后继/受击/生命周期在特效遍之后才实体化，第一次推进自然落在下一帧。
    if (firstClip != 0)
    {
        const bool entered = timeline::rules::enterClip(world, entity, firstClip, true, false);
        if (!buff::rules::continueRootBirth(world, entity, creator))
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
            if (!buff::rules::continueRootBirth(world, entity, creator))
                return entity;
        }
    if (def.specialabilityId > 0)
    {
        buff::rules::admitAbility(world, request.owner, def.specialabilityId, request.owner);
        if (!buff::rules::continueRootBirth(world, entity, creator))
            return entity;
    }

    return entity;
}
}  // namespace mugen::sim::life::rules
