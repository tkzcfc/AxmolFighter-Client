#include "mugen/sim/view/AutoFightSkillView.h"
#include "mugen/sim/view/AutoFightView.h"
#include "mugen/sim/skill/CastQuery.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/InputTables.h"
#include <algorithm>

namespace mugen::sim::view
{
namespace
{
// 技能树能区分转职和基础职业，同级保留装配顺序。未装配指令沿用技能簿顺序。
enum class Priority
{
    Continuation,
    FirstProfession,
    Hotbar,
    Command,
    Attack,
    None
};

// 爆气变体没有 AI 运行计时器，距离仍由该段自身的配置决定。
const conf::battle::SkillAiDef* aiDefinition(const SkillRuntime& skill)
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
    // 指令叶子也可属于转职树，仍须排在普通栏位之后逐步输入。
    for (const auto& command : book.commands)
        if (command.slot == next.slot)
            return Priority::Command;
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
        const auto* row = aiDefinition(next);
        const Fixed tolerance = next.aiConfigId > 0 ? next.aiMoveDistanceFrame : facts->step;
        const auto match = row ? skill::rules::querySkillAiMatch(world, player, target, *row, tolerance)
                               : skill::rules::SkillAiMatch{true, true, std::nullopt};
        if (!match.reachable) return;
        const auto limit = match.maxGap;
        // 普攻和跑攻的 AI 范围可能宽于实际攻击盒，起手限制在职业追击区内。
        Fixed reach = limit.value_or(facts->maxGap);
        if (key == InputKey::Attack)
            reach = std::min(reach, facts->maxGap);
        if (!practice && (!result.approachGap || reach > *result.approachGap))
            result.approachGap = reach;
        if (gap > reach || ((key == InputKey::Attack || !limit) && depth > facts->zTolerance) ||
            !match.matches)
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

namespace
{
// 配置按键是技能簿候选的唯一按键来源。
InputKey commandEndKey(const conf::battle::CommandDef& command)
{
    switch (command.steps.back().key)
    {
    case conf::battle::CommandKey::Attack:
        return InputKey::Attack;
    case conf::battle::CommandKey::Jump:
        return InputKey::Jump;
    case conf::battle::CommandKey::Skill:
        return InputKey::Skill;
    }
    return InputKey::None;
}

}  // namespace

std::vector<AutoFightSkillOption> readAutoFightSkillOptions(const World& world, Entity player, Entity target)
{
    std::vector<AutoFightSkillOption> result;
    const auto& ecs = world.ecs();
    const auto* book = ecs.tryGet<SkillBookComponent>(player);
    const auto* cast = ecs.tryGet<SkillCastComponent>(player);
    const auto facts = readAutoFightTarget(world, player, target);
    if (!book || !cast || !facts || facts->entity != target || !facts->canAttack)
        return result;
    const auto gap = facts->delta.x < Fixed{} ? -facts->delta.x : facts->delta.x;
    const auto depth = facts->delta.z < Fixed{} ? -facts->delta.z : facts->delta.z;
    std::vector<std::pair<Priority, AutoFightSkillOption>> ordered;
    const auto add = [&](SkillEntryKey entry, InputKey key, const conf::battle::CommandDef* command) {
        const int32_t index = skill::rules::resolveCastSkill(world, player, entry);
        const auto source = command ? CastSource::Command : CastSource::PlayerKey;
        if (skill::rules::queryCastAvailability(world, player, index, source) != skill::rules::CastAvailability::Ok)
            return;
        const auto& runtime = book->skills[static_cast<size_t>(index)];
        const auto priority = priorityOf(*book, *cast, runtime, command ? InputKey::None : key);
        AutoFightSkillOption option;
        option.key = key;
        option.entry = entry;
        option.leafId = runtime.leafId;
        option.skillIndex = index;
        option.skillId = runtime.configId;
        option.continuing = priority == Priority::Continuation;
        option.maxGap = facts->maxGap;
        const bool attack = !command && key == InputKey::Attack;
        if (const auto* ai = aiDefinition(runtime))
        {
            const Fixed tolerance = runtime.aiConfigId > 0 ? runtime.aiMoveDistanceFrame : facts->step;
            const auto match = skill::rules::querySkillAiMatch(world, player, target, *ai, tolerance);
            if (!match.reachable) return;
            option.aiConfigId = ai->id;
            option.inRange = match.matches;
            option.maxGap = match.maxGap.value_or(facts->maxGap);
            option.probability = ai->prob;
            option.loadCdMs = ai->loadCd;
            option.checkCdMs = ai->checkCd;
            option.useCount = ai->useCount;
        }
        else
            option.inRange = gap <= facts->maxGap && depth <= facts->zTolerance;
        if (attack)
        {
            option.maxGap = std::min(option.maxGap, facts->maxGap);
            option.inRange &= gap <= option.maxGap && depth <= facts->zTolerance;
        }
        if (command)
        {
            option.command = true;
            option.steps = command->steps;
        }
        ordered.emplace_back(priority, std::move(option));
    };
    // 已装配指令也走真实指令历史，不重复生成快捷键候选。
    const auto collect = [&](InputKey key) {
        if (const auto entry = skill::rules::resolvePlayerKeyEntry(world, player, key))
            add(*entry, key, nullptr);
    };
    for (size_t i = 0; i < book->hotbar.size(); ++i)
        if (book->hotbar[i] != kNoSkill && std::none_of(book->commands.begin(), book->commands.end(),
            [&](const auto& command) { return command.slot == book->hotbar[i]; }))
            collect(hotbarKey(i));
    for (const auto& candidate : book->commands)
    {
        const auto entry = book->entries[static_cast<size_t>(candidate.slot)];
        const auto& def = conf::Config::instance().getById<conf::battle::CommandDef>(candidate.leafId);
        add(entry, commandEndKey(def), &def);
    }
    collect(InputKey::Attack);
    std::stable_sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (auto& item : ordered)
        result.push_back(std::move(item.second));
    return result;
}

// 只读取保留到下一次采样的活动技能。
bool didAutoFightSkillBegin(const World& world, Entity player, int32_t skillId)
{
    const auto* cast = world.ecs().tryGet<SkillCastComponent>(player);
    const auto* book = world.ecs().tryGet<SkillBookComponent>(player);
    return cast && book && cast->skill != kNoSkill && book->skills[static_cast<size_t>(cast->skill)].configId == skillId;
}

// 方向和按键均使用输入系统实际记入的历史，冻结期间的预约独立于已激活技能。
std::optional<AutoFightPlayerFacts> readAutoFightPlayerFacts(const World& world, Entity player)
{
    const auto& ecs = world.ecs();
    const auto* transform = ecs.tryGet<TransformComponent>(player);
    if (!transform) return std::nullopt;
    AutoFightPlayerFacts facts;
    facts.dtMs = ecs.singleton<WorldClock>().dtMs;
    facts.position = transform->position;
    facts.towardX = transform->towardX;
    facts.frame = world.frame();
    facts.seed = world.setup().seed;
    const auto* book = ecs.tryGet<SkillBookComponent>(player);
    if (book) facts.historyFloor = book->commandHistoryFloor;
    if (const auto* cast = ecs.tryGet<SkillCastComponent>(player))
    {
        facts.nextSkill = cast->nextSkill;
        facts.cast.skill = cast->skill;
        if (book && cast->skill != kNoSkill)
            facts.cast.charges = book->skills[static_cast<size_t>(cast->skill)].releaseCount;
        if (const auto* timeline = ecs.tryGet<ActionTimelineComponent>(player))
        {
            facts.cast.clip = timeline->index;
            facts.cast.clipMs = timeline->clipMs;
        }
    }
    if (const auto* control = ecs.tryGet<PlayerControlComponent>(player))
        facts.bufferedKey = control->pending.key;
    if (const auto* input = ecs.tryGet<PlayerInputStateComponent>(player))
    {
        facts.direction = input->direction;
        facts.commandStepFrames = conf::Config::instance().getById<conf::InputRuleConfig>(conf::kInputRuleId).commandStepFrames;
        if (input->historyCount)
        {
            const auto& last = input->history[(input->historyHead + kInputHistoryCapacity - 1) % kInputHistoryCapacity];
            facts.historySerial = input->nextHistorySerial - 1;
            facts.historyFrame = last.frame;
            facts.historyFacing = last.facing;
            facts.historyKey = last.key;
        }
    }
    return facts;
}
}  // namespace mugen::sim::view
