#include "mugen/sim/life/EffectAssembly.h"
#include "mugen/sim/Events.h"
#include "mugen/sim/World.h"
#include "mugen/sim/buff/AbilityRules.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/sim/skill/TimelineRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/GameDef.h"
#include "mugen/avatar/data/SpineAssetQuery.h"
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

// 特效自身为中立阵营，碰撞时再按最终主人判断敌我。
void attachIdentityAndMotion(World& world, Entity entity, const SpawnRequest& request, SpawnStage stage,
                             const conf::battle::EffectDef& def)
{
    auto& ecs = world.ecs();
    IdentityComponent identity;
    identity.kind        = SpawnKind::Effect;
    identity.configId    = request.configId;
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
}

// 技能来源随特效传递，能力根的归属由创建者单独登记。
void attachCombatAndLifetime(World& world, Entity entity, const SpawnRequest& request, const conf::battle::EffectDef& def)
{
    auto& ecs = world.ecs();
    EffectInfoComponent info;
    info.configId        = request.configId;
    info.owner           = request.owner;
    info.skillId         = request.source.skillId;
    info.baseSkillId     = request.source.baseSkillId;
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
}

// 只装配时间轴，等根登记后再进入首片段。
int32_t attachTimeline(World& world, Entity entity, const conf::battle::EffectDef& def)
{
    auto& ecs = world.ecs();
    ActionTimelineComponent timeline;
    timeline.clips    = def.clips;
    timeline.index    = 0;
    timeline.finished = def.clips.empty();
    const int32_t firstClip = timeline.finished ? 0 : timeline.clips.front();
    ecs.add(entity, std::move(timeline));
    ecs.add(entity, ContactMemoryComponent{});
    return firstClip;
}

// 单个特效的出生回调。每次同步调用都可能撤销根或让实体进入回收队列。
class EffectBirth
{
public:
    // 只保存实体和创建者的身份，回调后按身份重新校验。
    EffectBirth(World& world, Entity entity, AbilityRef creator) : m_world(world), m_entity(entity), m_creator(creator) {}

    // 首片段即可触发能力退出，退出时必须能找到这个根。
    void start(int32_t firstClip, const SpawnRequest& request, const conf::battle::EffectDef& def)
    {
        buff::rules::registerRoot(m_world, m_creator, m_entity);
        if (firstClip != 0 && !enterFirstClip(firstClip))
            return;
        if (!admitBirthBuffs(request, def))
            return;
        if (def.specialabilityId > 0)
        {
            buff::rules::admitAbility(m_world, request.owner, def.specialabilityId, request.owner);
            if (!buff::rules::continueRootBirth(m_world, m_entity, m_creator))
                return;
        }
    }

private:
    // 返回值表示出生能否继续。首片段失败只结束时间轴，根仍有效时照常准入出生效果。
    bool enterFirstClip(int32_t firstClip)
    {
        const bool entered = timeline::rules::enterClip(m_world, m_entity, firstClip, true, false);
        if (!buff::rules::continueRootBirth(m_world, m_entity, m_creator))
            return false;
        if (!entered)
            m_world.ecs().get<ActionTimelineComponent>(m_entity).finished = true;
        return true;
    }

    // 主人对自身施加出生 Buff，根失效时跳过余下的 Buff 和特殊能力。
    bool admitBirthBuffs(const SpawnRequest& request, const conf::battle::EffectDef& def)
    {
        BuffContext effectBuff;
        effectBuff.applicator   = request.owner;
        effectBuff.target       = request.owner;
        effectBuff.frontSkillId = request.source.baseSkillId > 0 ? request.source.baseSkillId : 0;
        effectBuff.effectId     = request.configId;
        for (const int32_t buffId : def.buffId)
        {
            if (buffId <= 0)
                continue;
            buff::rules::admit(m_world, request.owner, buffId, effectBuff);
            if (!buff::rules::continueRootBirth(m_world, m_entity, m_creator))
                return false;
        }
        return true;
    }

    World& m_world;        // 本次出生所在的世界。
    Entity m_entity;       // 已装配的特效。
    AbilityRef m_creator;  // 普通特效的创建者引用为空。
};
}  // namespace

// 先校验创建者再分配实体，避免无效请求占用出生序号。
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

    const Entity entity = world.ecs().create();
    attachIdentityAndMotion(world, entity, request, stage, def);
    attachCombatAndLifetime(world, entity, request, def);
    const int32_t firstClip = attachTimeline(world, entity, def);
    EffectBirth(world, entity, creator).start(firstClip, request, def);
    return entity;
}
}  // namespace mugen::sim::life::rules
