#pragma once

#include "doctest.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/core/serialize/BinaryArchive.h"

namespace mugen::test
{
// 定向规则测试的固定数据，经生产二进制归档入口加载，不依赖生成产物。
inline bool loadSkillClientConfig()
{
    conf::ConfigArchive archive;
    conf::CreateRoleConfig createRole;
    createRole.id = static_cast<int32_t>(CharacterClass::kSwordman);
    archive.create_role.push_back(createRole);
    for (int32_t id = 1; id <= static_cast<int32_t>(conf::battle::HitProtectRole::Wake); ++id)
    {
        conf::battle::BuffDef row;
        row.id = id;
        row.hitProtectRole = static_cast<conf::battle::HitProtectRole>(id);
        archive.battle_buff.push_back(row);
    }
    for (int32_t id = 1; id <= static_cast<int32_t>(conf::GoodsDropRole::EpPotion); ++id)
    {
        conf::GoodsConfig row;
        row.id = id;
        row.dropRole = static_cast<conf::GoodsDropRole>(id);
        archive.goods.push_back(row);
    }
    for (const int32_t id : {1, 11})
    {
        conf::ProfessionConfig profession;
        profession.id = conf::ProfessionId{id};
        profession.baseClassId = CharacterClass::kSwordman;
        profession.parentProfessionId = id == 1 ? conf::ProfessionId::None : conf::ProfessionId{1};
        archive.profession.push_back(profession);
        conf::SkillTreeConfig tree;
        tree.id = id;
        tree.professionId = profession.id;
        tree.category = id == 1 ? conf::EnumTreeCategory::BaseProfession : conf::EnumTreeCategory::FirstProfession;
        tree.leafIds = id == 1 ? std::vector<conf::SkillLeafId>{conf::SkillLeafId{1}, conf::SkillLeafId{2},
                                                            conf::SkillLeafId{3}, conf::SkillLeafId{4},
                                                            conf::SkillLeafId{5}}
                              : std::vector<conf::SkillLeafId>{conf::SkillLeafId{6}};
        archive.skill_tree.push_back(tree);
        conf::DefaultLoadoutConfig defaults;
        defaults.id = profession.id;
        defaults.hotbarLeafIds = {conf::SkillLeafId{1}, conf::SkillLeafId{2}, conf::SkillLeafId{3}};
        archive.default_loadout.push_back(defaults);
    }
    for (int32_t id = 1; id <= 6; ++id)
    {
        conf::SkillLeafConfig leaf;
        leaf.id = conf::SkillLeafId{id};
        leaf.skillId = id;
        leaf.unlockRoleLevel = 1;
        leaf.upgradeLevelStep = 2;
        leaf.upgradeLevelLimit = 10;
        if (id == 4)
            leaf.activation = conf::EnumSkillActivation::Passive;
        if (id == 5)
            leaf.basicAction = conf::EnumBasicAction::Attack;
        archive.skill_leaf.push_back(leaf);
    }
    for (int32_t id = 1; id <= 3; ++id)
    {
        conf::HotbarSlotConfig slot;
        slot.id = conf::HotbarSlotId{id};
        slot.page = 1;
        archive.hotbar_slot.push_back(slot);
    }
    ByteBuffer buffer;
    for (const auto value : conf::kConfigMagic)
        buffer.writeByte(value);
    buffer.writeUint32(conf::kConfigVersion);
    buffer.writeUint64(conf::configSchemaHash());
    BinaryWriter writer(buffer);
    if (!writer.write(archive))
        return false;
    writer.finish();
    return conf::Config::instance().loadBytes(std::vector<uint8_t>(buffer.data(), buffer.data() + buffer.len()));
}

// 即使断言提前退出也恢复全局配置，不影响依赖真实 Content 的原有测试。
class ScopedSkillClientConfig
{
public:
    ScopedSkillClientConfig() : m_original(conf::Config::instance())
    {
        REQUIRE(loadSkillClientConfig());
    }
    ~ScopedSkillClientConfig() { conf::Config::instance() = std::move(m_original); }

private:
    conf::Config m_original;
};
}
