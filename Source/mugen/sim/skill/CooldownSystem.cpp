// [2.1] CooldownSystem
// 读：技能簿、世界帧时长、房间阻断、待回收和停用标记
// 写：技能冷却、可用次数、AI 加载和检查倒计时
// 消费：—
// 产生：首次恢复可用次数时同步触发 SkillColdEnd
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/sim/room/RoomWarning.h"

namespace mugen::sim
{
// 冷却按世界时钟的毫秒数递减，角色顿帧期间仍计时。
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
                // 充能前没有可用次数才通知冷却结束。回调可见恢复后的次数和下一轮倒计时。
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
