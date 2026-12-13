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
    Attack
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

// 共用施放许可与射程查询。可追击但尚未进入射程的候选仍交给正式战斗策略。
std::optional<AutoFightSkillOption> queryOption(const World& world, Entity player, const AutoFightTarget& target,
                                               const SkillBookComponent& book, SkillEntryKey entry, InputKey key,
                                               CastSource source)
{
    const int32_t index = skill::rules::resolveCastSkill(world, player, entry);
    if (skill::rules::queryCastAvailability(world, player, index, source) != skill::rules::CastAvailability::Ok)
        return std::nullopt;
    const auto& runtime = book.skills[static_cast<size_t>(index)];
    AutoFightSkillOption option;
    option.key = key;
    option.entry = entry;
    option.leafId = runtime.leafId;
    option.skillIndex = index;
    option.skillId = runtime.configId;
    option.maxGap = target.maxGap;
    const auto* ai = aiDefinition(runtime);
    if (ai)
    {
        const Fixed tolerance = runtime.aiConfigId > 0 ? runtime.aiMoveDistanceFrame : target.step;
        const auto match = skill::rules::querySkillAiMatch(world, player, target.entity, *ai, tolerance);
        if (!match.reachable)
            return std::nullopt;
        option.aiConfigId = ai->id;
        option.inRange = match.matches;
        option.maxGap = match.maxGap.value_or(target.maxGap);
        option.probability = ai->prob;
        option.loadCdMs = ai->loadCd;
        option.checkCdMs = ai->checkCd;
        option.useCount = ai->useCount;
    }
    // 终键为普攻的指令仍使用自身射程。
    if (!ai || (source == CastSource::PlayerKey && key == InputKey::Attack))
    {
        const Fixed gap = target.delta.x < Fixed{} ? -target.delta.x : target.delta.x;
        const Fixed depth = target.delta.z < Fixed{} ? -target.delta.z : target.delta.z;
        option.maxGap = std::min(option.maxGap, target.maxGap);
        option.inRange &= gap <= option.maxGap && depth <= target.zTolerance;
    }
    return option;
}
}  // namespace

// 练习只按装配顺序点按，已装配指令叶子也使用热栏键。
AutoFightSkill readAutoFightSkill(const World& world, Entity player, Entity target)
{
    AutoFightSkill result;
    const auto& ecs = world.ecs();
    const auto* book = ecs.tryGet<SkillBookComponent>(player);
    if (!book || !ecs.has<SkillCastComponent>(player))
        return result;
    const auto facts = readAutoFightTarget(world, player, target);
    if (!facts || facts->entity != target || !facts->canAttack)
        return result;

    const auto& delta = facts->delta;
    const Fixed gap = delta.x < Fixed{} ? -delta.x : delta.x;
    const Fixed depth = delta.z < Fixed{} ? -delta.z : delta.z;
    // 即使 SkillAi 没有横向上限，也要进入近战带并对齐纵深。贴墙时允许近身反击。
    if (gap > facts->maxGap || depth > facts->zTolerance || (gap < facts->minGap && facts->canRetreat))
        return result;
    const auto ready = [&](InputKey key) {
        const auto entry = skill::rules::resolvePlayerKeyEntry(world, player, key);
        if (!entry)
            return false;
        const auto option = queryOption(world, player, *facts, *book, *entry, key, CastSource::PlayerKey);
        return option && option->inRange && gap <= option->maxGap;
    };
    for (size_t i = 0; i < book->hotbar.size(); ++i)
        if (book->hotbar[i] != kNoSkill && ready(hotbarKey(i)))
        {
            result.key = hotbarKey(i);
            return result;
        }
    if (ready(InputKey::Attack))
        result.key = InputKey::Attack;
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
    std::vector<std::pair<Priority, AutoFightSkillOption>> ordered;
    const auto add = [&](SkillEntryKey entry, InputKey key, const conf::battle::CommandDef* command) {
        const auto source = command ? CastSource::Command : CastSource::PlayerKey;
        auto option = queryOption(world, player, *facts, *book, entry, key, source);
        if (!option)
            return;
        const auto& runtime = book->skills[static_cast<size_t>(option->skillIndex)];
        const auto priority = priorityOf(*book, *cast, runtime, command ? InputKey::None : key);
        option->continuing = priority == Priority::Continuation;
        if (command)
        {
            option->command = true;
            option->steps = command->steps;
        }
        ordered.emplace_back(priority, std::move(*option));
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
