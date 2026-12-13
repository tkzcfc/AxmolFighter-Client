#include "mugen/sim/view/AutoFightSkillView.h"
#include "mugen/sim/view/AutoFightView.h"
#include "mugen/sim/skill/CastQuery.h"
#include "mugen/conf/ReflectedConfig.h"
#include <algorithm>

namespace mugen::sim::view
{
namespace
{
// 技能树能区分转职和基础职业，同级保留装配顺序。指令叶子仅通过已装配的普通键参与。
enum class Priority
{
    Continuation,
    FirstProfession,
    Hotbar,
    EquippedCommand,
    Attack,
    None
};

// 爆气变体没有 AI 运行计时器，距离仍由该段自身的配置决定。
const conf::battle::SkillAiDef* distanceRule(const SkillRuntime& skill)
{
    const auto& config = conf::Config::instance();
    int32_t id = skill.aiConfigId;
    if (id <= 0)
    {
        const auto* def = config.find<conf::battle::SkillDef>(skill.configId);
        if (!def || def->aiGate <= 0)
            return nullptr;
        id = def->aiGate;
    }
    return config.find<conf::battle::SkillAiDef>(id);
}

// 同槽多次释放仍在原段，只有步进或换链才是续招。
Priority priorityOf(const SkillBookComponent& book, const SkillCastComponent& cast, const SkillRuntime& next, InputKey key)
{
    if (cast.skill != kNoSkill)
    {
        const auto& current = book.skills[static_cast<size_t>(cast.skill)];
        if (current.slot == next.slot && (current.step != next.step || current.link != next.link))
            return Priority::Continuation;
    }
    if (key == InputKey::Attack)
        return Priority::Attack;
    for (const auto& command : book.commands)
        if (command.slot == next.slot)
            return Priority::EquippedCommand;
    // 续段沿用来源叶子。没有独立的奥义分类，PVP 禁用标记只参与施放许可。
    for (const auto& tree : conf::Config::instance().table<conf::SkillTreeConfig>())
        if (tree.category == conf::EnumTreeCategory::FirstProfession && next.leafId != conf::SkillLeafId::None &&
            std::find(tree.leafIds.begin(), tree.leafIds.end(), next.leafId) != tree.leafIds.end())
            return Priority::FirstProfession;
    return Priority::Hotbar;
}
}  // namespace

// 普通请求可在取消窗前预约，窗口只影响切招时机。已有预约时避免覆盖它。
AutoFightSkill readAutoFightSkill(const World& world, Entity player, Entity target)
{
    AutoFightSkill result;
    const auto& ecs = world.ecs();
    const auto* book = ecs.tryGet<SkillBookComponent>(player);
    const auto* cast = ecs.tryGet<SkillCastComponent>(player);
    if (!book || !cast)
        return result;
    const bool practice = world.setup().pvp;
    result.casting = !practice && cast->skill != kNoSkill;
    if (!practice && cast->nextSkill != kNoSkill)
    {
        result.pending = true;
        return result;
    }
    const auto facts = readAutoFightTarget(world, player, target);
    if (!facts || facts->entity != target || !facts->canAttack)
        return result;

    const auto& delta = facts->delta;
    const Fixed gap = delta.x < Fixed{} ? -delta.x : delta.x;
    const Fixed depth = delta.z < Fixed{} ? -delta.z : delta.z;
    // 练习仅在近战带内按栏位顺序点按，贴墙时允许近身反击。
    if (practice && (gap > facts->maxGap || depth > facts->zTolerance || (gap < facts->minGap && facts->canRetreat)))
        return result;
    Priority best = Priority::None;
    const auto consider = [&](InputKey key) {
        if (practice && result.key != InputKey::None)
            return;
        const auto entry = skill::rules::resolvePlayerKeyEntry(world, player, key);
        if (!entry)
            return;
        const int32_t index = skill::rules::resolveCastSkill(world, player, *entry);
        if (skill::rules::queryCastAvailability(world, player, index, CastSource::PlayerKey) !=
            skill::rules::CastAvailability::Ok)
            return;

        const auto& next = book->skills[static_cast<size_t>(index)];
        const auto* row = distanceRule(next);
        const Fixed tolerance = next.aiConfigId > 0 ? next.aiMoveDistanceFrame : facts->step;
        const auto limit = row ? skill::rules::skillAiMaxGap(*row, tolerance) : std::nullopt;
        // 普攻和跑攻的 AI 范围可能宽于实际攻击盒，起手限制在职业追击区内。
        Fixed reach = limit.value_or(facts->maxGap);
        if (key == InputKey::Attack)
            reach = std::min(reach, facts->maxGap);
        if (!practice && (!result.approachGap || reach > *result.approachGap))
            result.approachGap = reach;
        if (gap > reach || ((key == InputKey::Attack || !limit) && depth > facts->zTolerance) ||
            (row && !skill::rules::skillAiInRange(*row, delta, tolerance)))
            return;

        const auto priority = practice ? Priority::Hotbar : priorityOf(*book, *cast, next, key);
        if (priority < best)
        {
            result.key = key;
            result.continuing = priority == Priority::Continuation;
            best = priority;
        }
    };
    for (size_t i = 0; i < book->hotbar.size(); ++i)
        if (book->hotbar[i] != kNoSkill)
            consider(hotbarKey(i));
    consider(InputKey::Attack);
    return result;
}
}  // namespace mugen::sim::view
