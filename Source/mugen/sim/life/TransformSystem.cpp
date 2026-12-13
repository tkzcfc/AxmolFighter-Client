// [9.2] TransformSystem
// 读：角色配置、身份、位置、生命、状态、休眠与回收标记、Buff、输入、技能和变身组
// 写：新形态及其继承状态、玩家槽位与控制权、旧形态休眠标记、变身组成员表
// 消费：`TransformRequest`
// 产生：`SpawnEvent`、`CueEvent`（形态切换），出生与继承可同步触发 Buff
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/conf/ReflectedConfig.h"

namespace mugen::sim
{
namespace
{
// 把成员表写到组内每个形态上。
void writeLink(World& world, const std::vector<Entity>& members)
{
    for (int32_t i = 0; i < static_cast<int32_t>(members.size()); ++i)
    {
        const Entity member = members[static_cast<size_t>(i)];
        if (!world.ecs().alive(member))
            continue;
        if (world.ecs().has<TransformLinkComponent>(member))
        {
            auto& link     = world.ecs().get<TransformLinkComponent>(member);
            link.members = members;
            link.index   = i;
        }
        else
        {
            TransformLinkComponent link;
            link.members = members;
            link.index   = i;
            world.ecs().add(member, link);
        }
    }
}
}  // namespace

// 新形态创建成功后才移交控制权、休眠旧形态，并依次通知出生和形态切换。
void runTransform(World& world)
{
    auto& requests = world.ecs().singleton<EventQueue<TransformRequest>>().items;
    auto& ecs      = world.ecs();
    for (const TransformRequest& request : requests)
    {
        const Entity old = request.entity;
        if (!ecs.alive(old) || ecs.has<InactiveComponent>(old) || ecs.has<DespawningComponent>(old))
            continue;
        if (ecs.has<HealthComponent>(old) && ecs.get<HealthComponent>(old).dead)
            continue;
        if (ecs.has<RoleStateComponent>(old) && ecs.get<RoleStateComponent>(old).state == RoleStateId::Death)
            continue;
        const auto* row = conf::Config::instance().find<conf::battle::RoleDef>(request.targetRoleId);
        if (!row)
            continue;
        const auto& oldId        = ecs.get<IdentityComponent>(old);
        const auto& oldTransform = ecs.get<TransformComponent>(old);
        SpawnRequest spawn;
        spawn.kind         = SpawnKind::Role;
        spawn.configId     = request.targetRoleId;
        spawn.owner        = oldId.owner;
        spawn.position     = oldTransform.position;
        spawn.towardX      = oldTransform.towardX;
        spawn.vectorX      = oldTransform.vectorX;
        spawn.vectorZ      = oldTransform.vectorZ;
        spawn.level        = oldId.level;
        spawn.camp         = static_cast<int32_t>(oldId.camp);
        spawn.isAi         = !oldId.playerSlot.has_value();
        if (oldId.playerSlot)
        {
            spawn.hasPlayerSlot = true;
            spawn.playerSlot    = *oldId.playerSlot;
        }
        const Entity neu = life::rules::materialize(world, spawn, SpawnStage::Lifecycle);
        if (neu.value == 0)
            continue;
        if (request.type == 0 && ecs.has<HealthComponent>(old) && ecs.has<HealthComponent>(neu))
        {
            const auto& src = ecs.get<HealthComponent>(old);
            auto& dst       = ecs.get<HealthComponent>(neu);
            dst.maxHp     = src.maxHp;
            dst.hp        = src.hp;
            dst.prevHp    = src.hp;
        }
        life::rules::inheritBuffs(world, old, neu, 2);
        if (ecs.has<PlayerControlComponent>(old))
            ecs.remove<PlayerControlComponent>(old);
        // 玩家仍按着的键与方向随控制权转给变身后的实体，状态不因变身重置。
        if (const auto* inputState = ecs.tryGet<PlayerInputStateComponent>(old))
        {
            if (auto* target = ecs.tryGet<PlayerInputStateComponent>(neu))
                *target = *inputState;
            ecs.remove<PlayerInputStateComponent>(old);
        }
        // 新形态保留施法键和指令消费边界，避免重复使用已消费的指令。
        if (const auto* book = ecs.tryGet<SkillBookComponent>(old))
            if (auto* target = ecs.tryGet<SkillBookComponent>(neu))
                target->commandHistoryFloor = book->commandHistoryFloor;
        if (const auto* cast = ecs.tryGet<SkillCastComponent>(old))
            if (auto* target = ecs.tryGet<SkillCastComponent>(neu))
                target->castKey = cast->castKey;
        ecs.add(old, InactiveComponent{});
        std::vector<Entity> members;
        if (ecs.has<TransformLinkComponent>(old))
            members = ecs.get<TransformLinkComponent>(old).members;
        else
            members.push_back(old);
        members.push_back(neu);
        writeLink(world, members);
        SpawnEvent spawned;
        spawned.entity   = neu;
        spawned.kind     = SpawnKind::Role;
        spawned.configId = request.targetRoleId;
        spawned.owner    = oldId.owner;
        spawned.ordinal  = ecs.get<IdentityComponent>(neu).ordinal;
        ecs.singleton<EventQueue<SpawnEvent>>().push(spawned);
        CueEvent cue;
        cue.entity = old;
        cue.kind   = CueKind::TransformSwap;
        cue.id     = request.targetRoleId;
        cue.param  = static_cast<int32_t>(neu.value);
        ecs.singleton<EventQueue<CueEvent>>().push(cue);
    }
    requests.clear();
}
}  // namespace mugen::sim
