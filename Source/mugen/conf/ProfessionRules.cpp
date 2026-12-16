#include "mugen/conf/ProfessionRules.h"

#include "mugen/conf/ReflectedConfig.h"

#include <algorithm>
#include <cstdlib>

NS_MG_BEGIN

namespace profession
{
namespace
{
// 职业链规则只依赖这两张表；运行期与转换期分别从 Config 与 ConfigArchive 取得。
struct ProfessionTables
{
    const std::vector<conf::ProfessionConfig>& professions;
    const std::vector<conf::SkillTreeConfig>& trees;
};

ProfessionTables loadedTables()
{
    const auto& config = conf::Config::instance();
    return {config.table<conf::ProfessionConfig>(), config.table<conf::SkillTreeConfig>()};
}

ProfessionTables archiveTables(const conf::ConfigArchive& archive)
{
    return {archive.profession, archive.skill_tree};
}

const conf::ProfessionConfig* findProfession(const ProfessionTables& tables, conf::ProfessionId id)
{
    // 表按 id 升序保存。
    const auto it = std::lower_bound(tables.professions.begin(), tables.professions.end(), id,
                                     [](const conf::ProfessionConfig& row, conf::ProfessionId value) {
                                         return static_cast<int32_t>(row.id) < static_cast<int32_t>(value);
                                     });
    return it != tables.professions.end() && it->id == id ? &*it : nullptr;
}

const conf::ProfessionConfig& getProfession(const ProfessionTables& tables, conf::ProfessionId id)
{
    const auto* row = findProfession(tables, id);
    if (!row)
        MG_LOG_E("Profession not found: id={}", static_cast<int32_t>(id));
    MG_ASSERT(row);
    return *row;
}

// 只按当前职业的显式覆盖重建，不继承上次外观或兄弟职业的覆盖。
std::optional<BaseFashion> resolveBaseFashionIn(const ProfessionTables& tables, CharacterClass characterClass,
                                              conf::ProfessionId professionId, const BaseFashion& creationFashion)
{
    if (characterClass != CharacterClass::kSwordman && characterClass != CharacterClass::kRanger &&
        characterClass != CharacterClass::kMage)
        return std::nullopt;
    const auto* row = findProfession(tables, professionId);
    if (!row || row->baseClassId != characterClass)
        return std::nullopt;
    auto result = creationFashion;
    if (row->defaultHair > 0)
        result[FashionPosition::kHair] = row->defaultHair;
    if (row->defaultClothes > 0)
        result[FashionPosition::kClothes] = row->defaultClothes;
    if (row->defaultSkin > 0)
        result[FashionPosition::kSkin] = row->defaultSkin;
    return result;
}

// 从当前职业回溯到基础职业，返回基础职业在前的职业链。
std::vector<conf::ProfessionId> chainFromBase(const ProfessionTables& tables, conf::ProfessionId professionId)
{
    std::vector<conf::ProfessionId> chain;
    for (auto id = professionId; id != conf::ProfessionId::None; id = getProfession(tables, id).parentProfessionId)
        chain.push_back(id);
    std::reverse(chain.begin(), chain.end());
    return chain;
}

conf::EnumTreeCategory categoryAtDepth(size_t depth)
{
    // 链中下标 0 为基础职业，1 为一次转职。
    if (depth == 0)
        return conf::EnumTreeCategory::BaseProfession;
    if (depth == 1)
        return conf::EnumTreeCategory::FirstProfession;
    return conf::EnumTreeCategory::None;
}

conf::EnumTreeCategory treeCategoryIn(const ProfessionTables& tables, conf::ProfessionId professionId)
{
    return categoryAtDepth(chainFromBase(tables, professionId).size() - 1);
}

const conf::SkillTreeConfig* findSkillTreeIn(const ProfessionTables& tables,
                                             conf::ProfessionId professionId,
                                             conf::EnumTreeCategory category)
{
    for (const auto& tree : tables.trees)
    {
        if (tree.professionId == professionId && tree.category == category)
            return &tree;
    }
    return nullptr;
}

std::vector<conf::SkillLeafId> learnedLeafIdsIn(const ProfessionTables& tables, conf::ProfessionId professionId)
{
    std::vector<conf::SkillLeafId> leafIds;
    const auto chain = chainFromBase(tables, professionId);
    for (size_t depth = 0; depth < chain.size(); ++depth)
    {
        const auto* tree = findSkillTreeIn(tables, chain[depth], categoryAtDepth(depth));
        if (!tree)
            continue;
        const auto treeLeaves = treeLeafIds(*tree);
        leafIds.insert(leafIds.end(), treeLeaves.begin(), treeLeaves.end());
    }
    return leafIds;
}
}  // namespace

std::optional<BaseFashion> resolveBaseFashion(CharacterClass characterClass, conf::ProfessionId professionId,
                                            const BaseFashion& creationFashion)
{
    return resolveBaseFashionIn(loadedTables(), characterClass, professionId, creationFashion);
}

std::optional<BaseFashion> resolveBaseFashion(const conf::ConfigArchive& archive, CharacterClass characterClass,
                                            conf::ProfessionId professionId, const BaseFashion& creationFashion)
{
    return resolveBaseFashionIn(archiveTables(archive), characterClass, professionId, creationFashion);
}

const conf::ProfessionConfig& baseProfession(CharacterClass characterClass)
{
    for (const auto& row : loadedTables().professions)
    {
        if (row.parentProfessionId == conf::ProfessionId::None && row.baseClassId == characterClass)
            return row;
    }
    MG_LOG_E("Base profession not found: characterClass={}", static_cast<int32_t>(characterClass));
    MG_ASSERT(false);
    std::abort();
}

bool isSameOrDescendant(conf::ProfessionId child, conf::ProfessionId ancestor)
{
    const auto tables = loadedTables();
    for (auto id = child; id != conf::ProfessionId::None; id = getProfession(tables, id).parentProfessionId)
    {
        if (id == ancestor)
            return true;
    }
    return false;
}

const conf::SkillTreeConfig* findSkillTree(conf::ProfessionId professionId, conf::EnumTreeCategory category)
{
    return findSkillTreeIn(loadedTables(), professionId, category);
}

std::vector<conf::SkillLeafId> learnedLeafIds(conf::ProfessionId professionId)
{
    return learnedLeafIdsIn(loadedTables(), professionId);
}

std::vector<int32_t> learnedPassiveBuffIds(conf::ProfessionId professionId)
{
    std::vector<int32_t> buffIds;
    const auto& config = conf::Config::instance();
    for (const conf::SkillLeafId leafId : learnedLeafIds(professionId))
    {
        const auto& leaf = config.getById<conf::SkillLeafConfig>(leafId);
        if (leaf.activation != conf::EnumSkillActivation::Passive)
            continue;
        buffIds.insert(buffIds.end(), leaf.passiveBuffIds.begin(), leaf.passiveBuffIds.end());
    }
    return buffIds;
}

conf::EnumTreeCategory treeCategory(const conf::ConfigArchive& archive, conf::ProfessionId professionId)
{
    return treeCategoryIn(archiveTables(archive), professionId);
}

std::vector<conf::SkillLeafId> learnedLeafIds(const conf::ConfigArchive& archive, conf::ProfessionId professionId)
{
    return learnedLeafIdsIn(archiveTables(archive), professionId);
}

std::vector<conf::SkillLeafId> treeLeafIds(const conf::SkillTreeConfig& tree)
{
    std::vector<conf::SkillLeafId> leafIds;
    for (const conf::SkillLeafId leafId : tree.leafIds)
    {
        if (leafId != conf::SkillLeafId::None)
            leafIds.push_back(leafId);
    }
    return leafIds;
}
}  // namespace profession

NS_MG_END
