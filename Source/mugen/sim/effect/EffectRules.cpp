#include "mugen/sim/effect/EffectRules.h"
#include "mugen/sim/skill/TimelineRules.h"
#include "mugen/conf/ReflectedConfig.h"

namespace mugen::sim
{
namespace
{
// 区域比例坐标以首个移动范围为准，相对坐标则按特效朝向镜像横向偏移。
void placement(const conf::battle::EffectDef& row, const TransformComponent& source, const MapRegion& region, TransformComponent& target)
{
    target.towardX = row.orientationX == 0 ? -1 : row.orientationX == 1 ? 1 : source.towardX;
    target.vectorX = row.orientationX == 0 ? "-1"_fx : row.orientationX == 1 ? "1"_fx : source.vectorX;
    target.vectorZ = row.orientationZ == 1 ? "1"_fx : source.vectorZ;
    const auto axis   = [&](size_t i) { return i < row.relativePosition.size() ? row.relativePosition[i] : Fixed{}; };
    FixedVec3 position{axis(0), axis(1), axis(2)};
    const auto& ranges = region.moveRanges;
    if (row.positionType == 0 && !ranges.empty())
    {
        position.x = ranges.front().x + ranges.front().width * position.x;
        position.z = ranges.front().y + ranges.front().height * position.z;
    }
    if (row.positionType == 0 || row.positionType == 1)
        position.x += Fixed::fromInt(target.towardX);
    else
    {
        position.x = source.position.x + Fixed::fromInt(target.towardX) * position.x;
        position.y += source.position.y;
        position.z += source.position.z - "1"_fx;
    }
    target.position = position;
}
}  // namespace

namespace effect::rules
{
// 跟随时先按配置重新定位，贴地模式最后清零高度。
void placeFrom(World& world, Entity entity, Entity base, bool ground)
{
    const auto& info = world.ecs().get<EffectInfoComponent>(entity);
    const auto* row  = conf::Config::instance().find<conf::battle::EffectDef>(info.configId);
    if (!row)
        return;
    auto& target = world.ecs().get<TransformComponent>(entity);
    placement(*row, world.ecs().get<TransformComponent>(base), world.ecs().singleton<MapRegion>(), target);
    if (ground)
        target.position.y = {};
}

// 普通角色特效以主人为放置基准。
void spawnFromRole(World& world, Entity owner, int32_t effectId, const SourceContext& source)
{
    spawnFromBase(world, owner, owner, effectId, source);
}

// 放置基准不改变伤害归属；失效世代不能借用回收槽的新实体。
void spawnFromBase(World& world, Entity owner, Entity base, int32_t effectId, const SourceContext& source,
                   AbilityRef abilityRootCreator)
{
    const auto* row = conf::Config::instance().find<conf::battle::EffectDef>(effectId);
    if (!row)
        return;
    const auto* baseTransform = world.ecs().tryGet<TransformComponent>(base);
    if (!baseTransform)
        return;
    SpawnRequest request;
    request.kind     = SpawnKind::Effect;
    request.configId = effectId;
    request.owner    = owner;
    request.source   = source;
    request.abilityRootCreator = abilityRootCreator;
    TransformComponent target;
    placement(*row, *baseTransform, world.ecs().singleton<MapRegion>(), target);
    request.position = target.position;
    request.towardX  = target.towardX;
    request.vectorX  = target.vectorX;
    request.vectorZ  = target.vectorZ;
    world.ecs().singleton<EventQueue<SpawnRequest>>().push(request);
}

// 后继按父特效定位，继承主人和创建类别，不登记为新的能力根。
void spawnChild(World& world, Entity parent, int32_t effectId)
{
    const auto& info = world.ecs().get<EffectInfoComponent>(parent);
    const auto* row  = conf::Config::instance().find<conf::battle::EffectDef>(effectId);
    if (!row)
        return;
    SpawnRequest request;
    request.kind     = SpawnKind::Effect;
    request.configId = effectId;
    request.owner    = info.owner;
    request.source.skillId     = info.skillId;
    request.source.baseSkillId = info.baseSkillId;
    request.source.slot        = info.slot;
    request.source.creatorKind = info.creatorKind;
    TransformComponent target;
    placement(*row, world.ecs().get<TransformComponent>(parent), world.ecs().singleton<MapRegion>(), target);
    request.position = target.position;
    request.towardX  = target.towardX;
    request.vectorX  = target.vectorX;
    request.vectorZ  = target.vectorZ;
    world.ecs().singleton<EventQueue<SpawnRequest>>().push(request);
}

// 按创建顺序复用首个配置与目标均相同、尚未回收的实例。
void spawnHitEffect(World& world, Entity owner, Entity sourceEffect, int32_t effectId, Entity hitEntity,
                    const SourceContext& source, const ContactEvent& contact)
{
    const auto* row = conf::Config::instance().find<conf::battle::EffectDef>(effectId);
    if (!row)
        return;
    const auto facing = world.ecs().get<TransformComponent>(sourceEffect);
    SourceContext inherited = source;
    inherited.creatorKind = world.ecs().get<EffectInfoComponent>(sourceEffect).creatorKind;
    // 接触点是世界坐标：x 横向，y 高度，z 纵深。纵深减 1，让火花画在重叠中心前方。
    const FixedVec3 position{contact.point.x, contact.point.y, contact.point.z - Fixed::fromInt(1)};
    Entity reused;
    world.ecs().each<EffectInfoComponent>([&](Entity entity, const EffectInfoComponent& info) {
        if (reused.value == 0 && info.configId == effectId && info.hitEntity == hitEntity &&
            !world.ecs().has<DespawningComponent>(entity))
            reused = entity;
    });
    if (reused.value != 0)
    {
        // 复用保留原主人，只更新位姿和技能来源。重进片段前结束组件借用。
        int32_t firstClip = 0;
        {
            auto& transform      = world.ecs().get<TransformComponent>(reused);
            transform.position   = position;
            transform.towardX    = facing.towardX;
            transform.vectorX    = facing.vectorX;
            transform.vectorZ    = facing.vectorZ;
            auto& info           = world.ecs().get<EffectInfoComponent>(reused);
            info.skillId         = inherited.skillId;
            info.baseSkillId     = inherited.baseSkillId;
            info.slot            = inherited.slot;
            info.creatorKind     = inherited.creatorKind;
            const auto& clips    = world.ecs().get<ActionTimelineComponent>(reused).clips;
            if (!clips.empty())
                firstClip = clips.front();
        }
        if (firstClip != 0)
            timeline::rules::enterClip(world, reused, firstClip, true, true);
        return;
    }
    SpawnRequest request;
    request.kind             = SpawnKind::Effect;
    request.configId         = effectId;
    request.owner            = owner;
    request.source           = inherited;
    request.position         = position;
    request.towardX          = facing.towardX;
    request.vectorX          = facing.vectorX;
    request.vectorZ          = facing.vectorZ;
    request.hitEntity        = hitEntity;
    world.ecs().singleton<EventQueue<SpawnRequest>>().push(request);
}
}  // namespace effect::rules
}  // namespace mugen::sim
