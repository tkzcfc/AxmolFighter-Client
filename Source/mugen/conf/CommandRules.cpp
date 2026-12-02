#include "mugen/conf/CommandRules.h"

#include "mugen/conf/ConfigFormat.h"
#include "mugen/conf/ProfessionRules.h"

#include <algorithm>
#include <array>
#include <map>
#include <set>

namespace mugen::conf::command
{
namespace
{
// 一个方向符号（UTF-8）及其编译结果。
struct DirectionToken
{
    std::string_view text;
    battle::CommandDirection direction;
};
constexpr std::array<DirectionToken, 8> kDirectionTokens = {{
    {"↑", battle::CommandDirection::Up},
    {"↓", battle::CommandDirection::Down},
    {"←", battle::CommandDirection::Back},
    {"→", battle::CommandDirection::Forward},
    {"↖", battle::CommandDirection::UpBack},
    {"↗", battle::CommandDirection::UpForward},
    {"↙", battle::CommandDirection::DownBack},
    {"↘", battle::CommandDirection::DownForward},
}};

// 一个按键标记及其编译结果。
struct KeyToken
{
    std::string_view text;
    battle::CommandKey key;
};
constexpr std::array<KeyToken, 3> kKeyTokens = {{
    {"<Attack>", battle::CommandKey::Attack},
    {"<Jump>", battle::CommandKey::Jump},
    {"<Skill>", battle::CommandKey::Skill},
}};
}  // namespace

bool compile(std::string_view text, std::vector<battle::CommandStep>& steps, std::string& error)
{
    steps.clear();
    size_t pos = 0;
    while (pos < text.size())
    {
        const std::string_view rest = text.substr(pos);
        bool matched                = false;
        for (const auto& token : kDirectionTokens)
            if (rest.starts_with(token.text))
            {
                steps.push_back({battle::CommandStepKind::Direction, token.direction, battle::CommandKey::Skill});
                pos += token.text.size();
                matched = true;
                break;
            }
        if (!matched)
            for (const auto& token : kKeyTokens)
                if (rest.starts_with(token.text))
                {
                    steps.push_back({battle::CommandStepKind::Key, battle::CommandDirection::Up, token.key});
                    pos += token.text.size();
                    matched = true;
                    break;
                }
        if (!matched)
        {
            error = "unknown token at byte " + std::to_string(pos) + " in command \"" + std::string(text) + "\"";
            steps.clear();
            return false;
        }
    }
    if (steps.empty())
    {
        error = "command is empty";
        return false;
    }
    if (steps.size() > battle::kMaxCommandSteps)
    {
        error = "command \"" + std::string(text) + "\" has " + std::to_string(steps.size()) + " steps, max " +
                std::to_string(battle::kMaxCommandSteps);
        steps.clear();
        return false;
    }
    if (steps.back().kind != battle::CommandStepKind::Key)
    {
        error = "command \"" + std::string(text) + "\" must end with a key";
        steps.clear();
        return false;
    }
    return true;
}

void build(const ConfigArchive& archive, std::vector<battle::CommandDef>& out, std::vector<std::string>& errors)
{
    out.clear();
    for (const auto& leaf : archive.skill_leaf)
    {
        if (leaf.command.empty())
            continue;
        const std::string prefix = "leaf " + std::to_string(static_cast<int32_t>(leaf.id)) + ": ";
        if (leaf.activation != EnumSkillActivation::Active)
        {
            errors.push_back(prefix + "passive leaf must not have a command");
            continue;
        }
        if (leaf.basicAction != EnumBasicAction::None)
        {
            errors.push_back(prefix + "basicAction leaf must not have a command");
            continue;
        }
        battle::CommandDef def;
        def.id       = leaf.id;
        def.skillId  = leaf.skillId;
        def.priority = leaf.commandPriority;
        std::string error;
        if (!compile(leaf.command, def.steps, error))
        {
            errors.push_back(prefix + error);
            continue;
        }
        out.push_back(std::move(def));
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.id < b.id; });

    // 同一基础职业谱系（同一创角职业的全部职业）能学到的指令叶子集合。
    std::map<int32_t, std::set<SkillLeafId>> lineageLeaves;
    for (const auto& row : archive.profession)
        for (const SkillLeafId leafId : profession::learnedLeafIds(archive, row.id))
            lineageLeaves[static_cast<int32_t>(row.baseClassId)].insert(leafId);
    const auto isSuffix = [](const std::vector<battle::CommandStep>& shorter,
                             const std::vector<battle::CommandStep>& longer) {
        return !shorter.empty() && shorter.size() < longer.size() &&
               std::equal(shorter.begin(), shorter.end(), longer.end() - shorter.size());
    };
    for (const auto& [baseClass, leaves] : lineageLeaves)
        for (size_t i = 0; i < out.size(); ++i)
        {
            if (!leaves.contains(out[i].id))
                continue;
            for (size_t j = i + 1; j < out.size(); ++j)
            {
                if (!leaves.contains(out[j].id))
                    continue;
                if (out[i].steps == out[j].steps)
                {
                    errors.push_back("leaf " + std::to_string(static_cast<int32_t>(out[i].id)) + " and leaf " + std::to_string(static_cast<int32_t>(out[j].id)) +
                                     " have identical commands in the lineage of class " +
                                     std::to_string(baseClass));
                    continue;
                }
                // 短串是长串后缀且终键相同、长串优先级更低时，识别总先命中短串，长串永远放不出。
                const battle::CommandDef* shorter = &out[i];
                const battle::CommandDef* longer  = &out[j];
                if (shorter->steps.size() > longer->steps.size())
                    std::swap(shorter, longer);
                if (isSuffix(shorter->steps, longer->steps) && shorter->steps.back().key == longer->steps.back().key &&
                    longer->priority < shorter->priority)
                    errors.push_back("leaf " + std::to_string(static_cast<int32_t>(shorter->id)) + " command shadows leaf " +
                                     std::to_string(static_cast<int32_t>(longer->id)) + " in the lineage of class " +
                                     std::to_string(baseClass));
            }
        }
}
}  // namespace mugen::conf::command
