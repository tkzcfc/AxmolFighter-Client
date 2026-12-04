// [2.1] CooldownSystem
// 读：`SkillBookComponent`、`WorldClock`
// 写：`SkillBookComponent`（CD、次数）
// 消费：—
// 产生：—
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/sim/room/RoomWarning.h"

namespace mugen::sim
{
// 系统 CooldownSystem：2.1 行，见 DESIGN.md §3.2。递减技能冷却并恢复次数。
void runCooldown(World& world)
{
    const Fixed dt = world.ecs().singleton<WorldClock>().dtMs;
    world.ecs().each<SkillBookComponent>([&](Entity entity, SkillBookComponent& book) {
        if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
            return;
        if (room::rules::roleUpdatesBlocked(world, entity))
            return;
        for (auto& skill : book.skills)
        {
            skill.aiLoadCd  = std::max(Fixed{}, skill.aiLoadCd - dt);
            skill.aiCheckCd = std::max(Fixed{}, skill.aiCheckCd - dt);
            if (!skill.timing)
                continue;
            skill.cd = std::max(Fixed{}, skill.cd - dt);
            if (skill.cd == Fixed{})
            {
                // 次数用尽才算冷却结束；未满则立刻进入下一轮充能。
                const bool exhausted = skill.releaseCount == 0;
                skill.releaseCount   = std::min(skill.releaseCount + 1, skill.releaseMax);
                const bool recharging = skill.releaseCount < skill.releaseMax && skill.coldMaxTime > Fixed{};
                skill.timing          = recharging;
                if (recharging)
                    skill.cd = skill.coldMaxTime;
                if (exhausted)
                {
                    BuffContext ctx;
                    ctx.target  = entity;
                    ctx.skillId = skill.configId;
                    buff::rules::fire(world, entity, conf::battle::TriggerPoint::SkillColdEnd, ctx);
                }
            }
        }
    });
}
}  // namespace mugen::sim
