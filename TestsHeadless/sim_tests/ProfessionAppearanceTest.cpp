#include "doctest.h"
#include "../support/ContentVfs.h"

#include "mugen/conf/ProfessionRules.h"
#include "mugen/conf/ConfigFormat.h"
#include "mugen/conf/ReflectedConfig.h"

#include <array>

using namespace mugen;

namespace
{
// 使用独立资源值测试覆盖语义，不借用实际内容 id 之间的数值关系。
conf::ConfigArchive appearanceArchive()
{
    conf::ConfigArchive archive;
    conf::ProfessionConfig base;
    base.id = conf::ProfessionId{1};
    base.baseClassId = CharacterClass::kSwordman;
    archive.profession.push_back(base);
    auto first = base;
    first.id = conf::ProfessionId{11};
    first.parentProfessionId = base.id;
    first.defaultHair = 73;
    first.defaultClothes = 89;
    first.defaultSkin = 97;
    archive.profession.push_back(first);
    auto sibling = base;
    sibling.id = conf::ProfessionId{12};
    sibling.parentProfessionId = base.id;
    sibling.defaultClothes = 113;
    archive.profession.push_back(sibling);
    return archive;
}
}  // namespace

TEST_SUITE("ProfessionAppearance")
{
TEST_CASE("Packed profession appearance uses all explicit branch mappings")
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    const profession::BaseFashion creation = {{FashionPosition::kHair, 7}, {FashionPosition::kClothes, 19},
                                              {FashionPosition::kSkin, 31}};
    const std::array<std::array<int32_t, 5>, 6> mappings = {{{11, 1, 101162, 101164, 101167},
                                                          {12, 1, 101172, 101174, 101177},
                                                          {21, 2, 102162, 102164, 102167},
                                                          {22, 2, 102172, 102174, 102177},
                                                          {41, 4, 104162, 104164, 104167},
                                                          {42, 4, 104172, 104174, 104177}}};
    for (const auto& mapping : mappings)
    {
        CAPTURE(mapping[0]);
        const auto resolved = profession::resolveBaseFashion(static_cast<CharacterClass>(mapping[1]),
                                                             conf::ProfessionId{mapping[0]}, creation);
        REQUIRE(resolved.has_value());
        CHECK(resolved->at(FashionPosition::kClothes) == mapping[2]);
        CHECK(resolved->at(FashionPosition::kHair) == mapping[3]);
        CHECK(resolved->at(FashionPosition::kSkin) == mapping[4]);
        for (size_t index = 2; index < mapping.size(); ++index)
            CHECK(config.findById<conf::ResFashionConfig>(mapping[index]) != nullptr);
    }
    for (const auto characterClass : {CharacterClass::kSwordman, CharacterClass::kRanger, CharacterClass::kMage})
    {
        const auto& root = profession::baseProfession(characterClass);
        CHECK(root.defaultHair == 0);
        CHECK(root.defaultClothes == 0);
        CHECK(root.defaultSkin == 0);
        const auto resolved = profession::resolveBaseFashion(characterClass, root.id, creation);
        REQUIRE(resolved.has_value());
        CHECK(*resolved == creation);
    }
}

TEST_CASE("Profession overrides rebuild from immutable creation choices on every switch")
{
    const auto archive = appearanceArchive();
    const profession::BaseFashion creation = {{FashionPosition::kHair, 7}, {FashionPosition::kClothes, 19},
                                              {FashionPosition::kSkin, 31}, {FashionPosition::kBody, 43},
                                              {FashionPosition::kHat, 47}, {FashionPosition::kFace, 53},
                                              {FashionPosition::kWeapon, 59}, {FashionPosition::kWing, 61},
                                              {FashionPosition::kHalo, 67}, {FashionPosition::kPhantom, 71}};
    const auto original = creation;
    const auto root = profession::resolveBaseFashion(archive, CharacterClass::kSwordman, conf::ProfessionId{1}, creation);
    REQUIRE(root.has_value());
    CHECK(*root == creation);
    auto first = profession::resolveBaseFashion(archive, CharacterClass::kSwordman, conf::ProfessionId{11}, creation);
    REQUIRE(first.has_value());
    CHECK(first->at(FashionPosition::kHair) == 73);
    CHECK(first->at(FashionPosition::kClothes) == 89);
    CHECK(first->at(FashionPosition::kSkin) == 97);
    for (const auto& [position, resourceId] : creation)
        if (position != FashionPosition::kHair && position != FashionPosition::kClothes && position != FashionPosition::kSkin)
            CHECK(first->at(position) == resourceId);
    const auto sibling = profession::resolveBaseFashion(archive, CharacterClass::kSwordman, conf::ProfessionId{12}, creation);
    REQUIRE(sibling.has_value());
    CHECK(sibling->at(FashionPosition::kHair) == creation.at(FashionPosition::kHair));
    CHECK(sibling->at(FashionPosition::kSkin) == creation.at(FashionPosition::kSkin));
    CHECK(sibling->at(FashionPosition::kClothes) == 113);
    const auto restored = profession::resolveBaseFashion(archive, CharacterClass::kSwordman, conf::ProfessionId{1}, creation);
    REQUIRE(restored.has_value());
    CHECK(*restored == original);
    CHECK(creation == original);
    (*first)[FashionPosition::kHair] = 127;
    CHECK(creation == original);
}

TEST_CASE("Unknown professions and wrong creation classes are rejected")
{
    const auto archive = appearanceArchive();
    for (const auto id : {conf::ProfessionId::None, conf::ProfessionId{-1}, conf::ProfessionId{999}})
        CHECK_FALSE(profession::resolveBaseFashion(archive, CharacterClass::kSwordman, id, {}).has_value());
    for (const auto characterClass : {CharacterClass::kUnknown, CharacterClass::kRanger, CharacterClass::kMage,
                                      static_cast<CharacterClass>(3)})
        CHECK_FALSE(profession::resolveBaseFashion(archive, characterClass, conf::ProfessionId{11}, {}).has_value());
}

TEST_CASE("Zero overrides leave missing creation parts absent")
{
    const auto archive = appearanceArchive();
    const auto root = profession::resolveBaseFashion(archive, CharacterClass::kSwordman, conf::ProfessionId{1}, {});
    REQUIRE(root.has_value());
    CHECK(root->empty());
    const auto sibling = profession::resolveBaseFashion(archive, CharacterClass::kSwordman, conf::ProfessionId{12}, {});
    REQUIRE(sibling.has_value());
    REQUIRE(sibling->size() == 1);
    CHECK(sibling->at(FashionPosition::kClothes) == 113);
}
}
