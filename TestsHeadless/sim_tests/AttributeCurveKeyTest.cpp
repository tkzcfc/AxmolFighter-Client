#include "doctest.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/core/serialize/BinaryArchive.h"

#include <limits>
#include <type_traits>

using namespace mugen;
using namespace mugen::conf;

static_assert(std::is_same_v<ConfigKey<AttributeConfig>, AttributeCurveKey>);
static_assert(std::is_same_v<ConfigKey<EquipConfig>, std::pair<int32_t, int32_t>>);
static_assert(!std::is_convertible_v<int32_t, AttributeProfileId>);
static_assert(!std::is_convertible_v<int32_t, AttributeLevel>);
static_assert(!std::is_constructible_v<AttributeProfileId, AttributeLevel>);
static_assert(!std::is_constructible_v<AttributeLevel, AttributeProfileId>);
static_assert(!std::is_constructible_v<AttributeCurveKey, int32_t, int32_t>);
static_assert(!std::is_constructible_v<AttributeCurveKey, AttributeLevel, AttributeProfileId>);
static_assert(!std::is_convertible_v<std::pair<int32_t, int32_t>, AttributeCurveKey>);

namespace
{
// 内存归档覆盖真实 Config 查询，不替换共享实例或依赖外部资源。
ConfigArchive attributeFixture()
{
    ConfigArchive archive;
    for (int32_t slot = 1; slot <= static_cast<int32_t>(battle::HitProtectRole::Wake); ++slot)
    {
        battle::BuffDef row;
        row.id = slot;
        row.hitProtectRole = static_cast<battle::HitProtectRole>(slot);
        archive.battle_buff.push_back(row);
    }
    for (int32_t slot = 1; slot <= static_cast<int32_t>(GoodsDropRole::EpPotion); ++slot)
    {
        GoodsConfig row;
        row.id = slot;
        row.dropRole = static_cast<GoodsDropRole>(slot);
        archive.goods.push_back(row);
    }
    for (const auto [profile, level, id] : std::array<std::array<int32_t, 3>, 5>{{
             {-7, -2, 91}, {-7, 0, 13}, {-7, 100, 5}, {0, -1, 77}, {3, 0, 2}}})
    {
        AttributeConfig row;
        row.profileId = profile;
        row.level = level;
        row.id = id;
        row.hp = -1234567890123LL + id;
        archive.attribute.push_back(row);
    }
    return archive;
}

// 使用正式文件头与反射写入器，键本身不进入载荷。
std::vector<uint8_t> archiveBytes(const ConfigArchive& archive)
{
    ByteBuffer buffer;
    for (const auto byte : kConfigMagic)
        buffer.writeByte(byte);
    buffer.writeUint32(kConfigVersion);
    buffer.writeUint64(configSchemaHash());
    BinaryWriter writer(buffer);
    writer.write(archive);
    writer.finish();
    return {buffer.data(), buffer.data() + buffer.len()};
}
}

TEST_CASE("Attribute curve key preserves signed profile then level ordering")
{
    constexpr auto minimum = std::numeric_limits<int32_t>::min();
    constexpr auto maximum = std::numeric_limits<int32_t>::max();
    constexpr AttributeCurveKey first{AttributeProfileId{minimum}, AttributeLevel{maximum}};
    constexpr AttributeCurveKey next{AttributeProfileId{-7}, AttributeLevel{minimum}};
    static_assert(first < next);
    static_assert(AttributeCurveKey{AttributeProfileId{-7}, AttributeLevel{-1}} <
                  AttributeCurveKey{AttributeProfileId{-7}, AttributeLevel{0}});
    CHECK(first.profileId.value() == minimum);
    CHECK(first.level.value() == maximum);
    const auto archive = attributeFixture();
    for (size_t i = 1; i < archive.attribute.size(); ++i)
        CHECK(KeyByProfileAndLevel::get(archive.attribute[i - 1]) <
              KeyByProfileAndLevel::get(archive.attribute[i]));
}

TEST_CASE("Attribute curve typed lookup leaves config schema and archive bytes unchanged")
{
    const auto archive = attributeFixture();
    const auto bytes = archiveBytes(archive);
    CHECK(configSchemaHash() == 7073513250190217224ULL);
    CHECK(kConfigVersion == 1);
    Config config;
    REQUIRE(config.loadBytes(bytes));
    for (const auto& row : archive.attribute)
    {
        const auto key = KeyByProfileAndLevel::get(row);
        const auto* found = config.find<AttributeConfig>(key);
        REQUIRE(found);
        CHECK(found->id == row.id);
        CHECK(found->hp == row.hp);
        CHECK(&config.get<AttributeConfig>(key) == found);
    }
    CHECK(config.find<AttributeConfig>(AttributeCurveKey{AttributeProfileId{-7}, AttributeLevel{1}}) == nullptr);
    CHECK(config.find<AttributeConfig>(AttributeCurveKey{AttributeProfileId{1}, AttributeLevel{-7}}) == nullptr);
    CHECK(config.find<AttributeConfig>(AttributeCurveKey{AttributeProfileId{4}, AttributeLevel{0}}) == nullptr);
    ConfigArchive queried = archive;
    queried.attribute = config.table<AttributeConfig>();
    CHECK(archiveBytes(queried) == bytes);
}
