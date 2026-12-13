#include "mugen/sim/skill/LoadoutBook.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/ProfessionRules.h"
#include "mugen/conf/tables/LoadoutTables.h"
#include "mugen/conf/battle/CommandDef.h"
#include <algorithm>

namespace mugen::sim
{
namespace
{
// 只有已配置指令的技能条目才参与输入匹配。
bool hasCommand(conf::SkillLeafId leafId)
{
    return conf::Config::instance().findById<conf::battle::CommandDef>(leafId) != nullptr;
}

// 把一个模式的 next 链加入同一槽位与连携，保留该模式自己的连段长度。
void addModeChain(World& world, Entity entity, SkillBookComponent& book, int32_t slotIndex, int32_t firstId,
                  conf::SkillLeafId leafId, int32_t link, int32_t mode)
{
    int32_t id    = firstId;
    int32_t step  = 1;
    const size_t start = book.skills.size();
    while (id != -1)
    {
        const auto* def = conf::Config::instance().find<conf::battle::SkillDef>(id);
        if (!def)
            break;
        SkillRuntime rt;
        rt.slot         = slotIndex;
        rt.configId     = id;
        rt.leafId       = leafId;
        rt.step         = step;
        rt.link         = link;
        rt.mode         = mode;
        rt.releaseMax   = def->charges == -1 ? 1 : std::max(1, def->charges);
        rt.releaseCount = rt.releaseMax;
        rt.coldMaxTime  = Fixed::fromInt(def->cdMs);
        rt.cd           = {};
        book.skills.push_back(rt);
        if (rt.mode == 1 && def->aiGate > 0)
            skill::rules::initSkillAiRuntime(world, entity, book.skills.back(), def->aiGate, true);
        ++step;
        id = def->next;
    }
    for (size_t i = start; i < book.skills.size(); ++i)
        book.skills[i].stepCount = step - 1;
    if (start < book.skills.size())
        book.skills.back().finally = true;
}

// 相同条目追加连携，普通攻击和爆气攻击共用槽位和连携，按模式区分。
int32_t addSlotChain(World& world, Entity entity, SkillBookComponent& book, SkillEntryKey slot, int32_t firstId,
                     conf::SkillLeafId leafId)
{
    int32_t slotIndex = kNoSkill;
    int32_t link = 1;
    for (size_t i = 0; i < book.entries.size(); ++i)
    {
        if (book.entries[i] != slot)
            continue;
        slotIndex = static_cast<int32_t>(i);
        for (const auto& skill : book.skills)
            if (skill.slot == slotIndex)
                link = std::max(link, skill.link + 1);
        break;
    }
    if (slotIndex == kNoSkill)
    {
        slotIndex = static_cast<int32_t>(book.entries.size());
        book.entries.emplace_back(slot);
    }
    for (auto& skill : book.skills)
        if (skill.slot == slotIndex)
            skill.finally = false;
    addModeChain(world, entity, book, slotIndex, firstId, leafId, link, 1);
    if (slot == basicActionKey(conf::EnumBasicAction::Attack))
    {
        const auto* def = conf::Config::instance().find<conf::battle::SkillDef>(firstId);
        if (def && def->crazyVariantSkillId > 0)
            addModeChain(world, entity, book, slotIndex, def->crazyVariantSkillId, leafId, link, 2);
    }
    return slotIndex;
}
}  // namespace

namespace skill::rules
{
// 固定动作、装配栏和未装配指令依次入簿，已装配的指令沿用栏位条目。
std::vector<LoadoutSlotEntry> loadoutEntries(const PlayerSetup& setup)
{
    const auto& config = conf::Config::instance();
    const auto learned = profession::learnedLeafIds(setup.professionId);
    std::vector<LoadoutSlotEntry> entries;

    for (const conf::SkillLeafId leafId : learned)
    {
        const auto& leaf = config.getById<conf::SkillLeafConfig>(leafId);
        if (leaf.basicAction == conf::EnumBasicAction::None || leaf.skillId <= 0)
            continue;
        entries.push_back({basicActionKey(leaf.basicAction), leafId, leaf.skillId, leaf.basicAction, -1});
    }

    const size_t hotbarCount = config.table<conf::HotbarSlotConfig>().size();
    MG_ASSERT(setup.hotbarLeafIds.size() == hotbarCount && "Loadout must pass loadout::validate");
    for (size_t i = 0; i < hotbarCount; ++i)
    {
        const conf::SkillLeafId leafId = setup.hotbarLeafIds[i];
        if (leafId == conf::SkillLeafId::None)
            continue;
        const auto& leaf = config.getById<conf::SkillLeafConfig>(leafId);
        if (leaf.skillId <= 0)
            continue;
        entries.push_back({hotbarEntryKeyAtIndex(i), leafId, leaf.skillId, conf::EnumBasicAction::None, static_cast<int32_t>(i)});
    }

    for (const conf::SkillLeafId leafId : learned)
    {
        if (!hasCommand(leafId))
            continue;
        if (std::find(setup.hotbarLeafIds.begin(), setup.hotbarLeafIds.end(), leafId) != setup.hotbarLeafIds.end())
            continue;
        const auto& leaf = config.getById<conf::SkillLeafConfig>(leafId);
        entries.push_back({SkillEntryKey{SkillEntryKind::Command, static_cast<int32_t>(leafId)}, leafId, leaf.skillId, conf::EnumBasicAction::None, -1});
    }
    return entries;
}

// 将已校验的玩家装配展开为运行时技能簿，并初始化施法和时间轴状态。
void buildSkillBook(World& world, Entity entity, const PlayerSetup& setup)
{
    SkillBookComponent book;
    book.hotbar.assign(conf::Config::instance().table<conf::HotbarSlotConfig>().size(), kNoSkill);
    for (const auto& entry : loadoutEntries(setup))
    {
        const int32_t slotIndex = addSlotChain(world, entity, book, entry.key, entry.skillId, entry.leafId);
        if (entry.hotbarIndex >= 0)
            book.hotbar[static_cast<size_t>(entry.hotbarIndex)] = slotIndex;
        if (hasCommand(entry.leafId))
            book.commands.push_back({entry.leafId, slotIndex});
    }
    // 优先级、步数和技能编号都相同的候选保留入簿顺序。
    const auto& config = conf::Config::instance();
    std::stable_sort(book.commands.begin(), book.commands.end(), [&](const CommandCandidate& a, const CommandCandidate& b) {
        const auto& da = config.getById<conf::battle::CommandDef>(a.leafId);
        const auto& db = config.getById<conf::battle::CommandDef>(b.leafId);
        if (da.priority != db.priority)
            return da.priority > db.priority;
        if (da.steps.size() != db.steps.size())
            return da.steps.size() > db.steps.size();
        return da.skillId < db.skillId;
    });
    world.ecs().add(entity, std::move(book));
    world.ecs().add(entity, SkillCastComponent{});
    world.ecs().add(entity, ActionTimelineComponent{});
}
}  // namespace skill::rules
}  // namespace mugen::sim
