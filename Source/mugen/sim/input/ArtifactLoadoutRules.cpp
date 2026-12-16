#include "mugen/sim/input/ArtifactLoadoutRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/BuffDef.h"
#include <algorithm>
#include <limits>

namespace mugen::sim::artifact::rules
{
// 职业归属来自显式配置，创角职业只用于校验同一谱系。
std::optional<CharacterClass> resolveBaseClass(CharacterClass creationClass, conf::ProfessionId professionId,
                                             std::string& error)
{
    error.clear();
    const auto* profession = conf::Config::instance().find<conf::ProfessionConfig>(static_cast<int32_t>(professionId));
    if (creationClass == CharacterClass::kUnknown || !profession || profession->baseClassId != creationClass)
    {
        error = "Artifact profession does not match the character base class";
        return std::nullopt;
    }
    return profession->baseClassId;
}

// 星级表的主键是行 id，运行时三元组按作者字段匹配。
const conf::ArtifactConfig* findStarRow(int32_t armamentId, int32_t occupation, int32_t star)
{
    const auto& rows = conf::Config::instance().table<conf::ArtifactConfig>();
    const auto found = std::find_if(rows.begin(), rows.end(), [&](const conf::ArtifactConfig& row) {
        return row.armamentId == armamentId && row.occupation == occupation && row.star == star;
    });
    return found == rows.end() ? nullptr : &*found;
}

// 此处只验证配置准入；库存所有权由指派列表和服务端权威验证。
bool validateSlots(CharacterClass creationClass, conf::ProfessionId professionId,
                   const std::vector<ArtifactSlotSetup>& slots, std::string& error)
{
    error.clear();
    if (slots.size() > 2)
    {
        error = "More than two artifact slots";
        return false;
    }
    const auto& config = conf::Config::instance();
    for (size_t i = 0; i < slots.size(); ++i)
    {
        const auto& slot = slots[i];
        const auto where = "Artifact slot " + std::to_string(i + 1);
        if (slot.armamentId == 0)
        {
            if (slot.occupation != 0 || slot.star != 0)
            {
                error = where + " is empty but has a nonzero occupation or star";
                return false;
            }
            continue;
        }
        const auto baseClass = resolveBaseClass(creationClass, professionId, error);
        if (!baseClass)
            return false;
        if (slot.armamentId < 0 || slot.occupation < 1 || slot.occupation > 4 || slot.star < 1 || slot.star > 25)
        {
            error = where + " has an invalid armament, occupation or star";
            return false;
        }
        if (slot.occupation != static_cast<int32_t>(*baseClass))
        {
            error = where + " does not match the current profession base class";
            return false;
        }
        if (!config.find<conf::ArmamentConfig>({slot.armamentId, slot.occupation}))
        {
            error = where + " references an unknown armament occupation row";
            return false;
        }
        const auto* row = findStarRow(slot.armamentId, slot.occupation, slot.star);
        if (!row || !row->skillIdPresent || row->skillId <= 0 ||
            row->skillId > std::numeric_limits<int32_t>::max() || !row->skill.metadataFound)
        {
            error = where + " has no valid authored artifact star skill metadata";
            return false;
        }
        for (const int64_t buffId : row->skill.buffIds)
        {
            if (buffId > 0 && (buffId > std::numeric_limits<int32_t>::max() ||
                              !config.find<conf::battle::BuffDef>(static_cast<int32_t>(buffId))))
            {
                error = where + " references an unknown artifact buff " + std::to_string(buffId);
                return false;
            }
        }
    }
    return true;
}
}  // namespace mugen::sim::artifact::rules
