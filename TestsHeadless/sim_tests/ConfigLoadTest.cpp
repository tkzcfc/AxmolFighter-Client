#include "doctest.h"

#include "../support/ContentVfs.h"
#include "vfs/VirtualFileSystem.h"
#include <vector>

#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/tables/ArmamentTables.h"
#include "mugen/avatar/FashionResolver.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/core/serialize/BinaryArchive.h"

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace
{

// 测试通过正常归档加载注入边界数据，离开作用域时恢复共享配置。
class ScopedResolverConfig
{
public:
    // 保存调用方已加载的生产配置。
    ScopedResolverConfig() : m_original(mugen::conf::Config::instance()) {}
    // 包括断言提前退出时也恢复配置，避免影响后续用例。
    ~ScopedResolverConfig() { mugen::conf::Config::instance() = std::move(m_original); }

    // 复制各表以构造测试归档，不修改配置的只读查询结果。
    mugen::conf::ConfigArchive archive() const
    {
        mugen::conf::ConfigArchive result;
#define MG_COPY_RESOLVER_TABLE(kind, Type, Key) result.kind = m_original.table<mugen::conf::Type>();
        MG_CONFIG_TABLES(MG_COPY_RESOLVER_TABLE)
#undef MG_COPY_RESOLVER_TABLE
        return result;
    }

    // 使用与生产一致的文件头、模式哈希和二进制归档加载路径。
    bool load(const mugen::conf::ConfigArchive& archive) const
    {
        return mugen::conf::Config::instance().loadBytes(bytes(archive));
    }

    // 保留完整归档字节以构造文件边界故障并比较发布结果。
    static std::vector<uint8_t> bytes(const mugen::conf::ConfigArchive& archive)
    {
        mugen::ByteBuffer buffer;
        for (const auto value : mugen::conf::kConfigMagic)
            buffer.writeByte(value);
        buffer.writeUint32(mugen::conf::kConfigVersion);
        buffer.writeUint64(mugen::conf::configSchemaHash());
        mugen::BinaryWriter writer(buffer);
        if (!writer.write(archive))
            return {};
        writer.finish();
        return std::vector<uint8_t>(buffer.data(), buffer.data() + buffer.len());
    }

private:
    // 原始配置的完整所有权副本。
    mugen::conf::Config m_original;
};

}  // namespace

TEST_CASE("Config reload failure preserves prior archive and both derived indexes")
{
    using namespace mugen::conf;
    REQUIRE(mugen::test::ensureContentVfs());
    REQUIRE(Config::instance().load("/mugen/config/config.bin"));
    const ScopedResolverConfig scopedConfig;
    auto& config = Config::instance();
    const auto original = scopedConfig.archive();
    const auto originalBytes = ScopedResolverConfig::bytes(original);
    const auto* buffStorage = config.table<battle::BuffDef>().data();
    const auto* goodsStorage = config.table<GoodsConfig>().data();
    std::vector<const void*> tableStorage;
#define MG_CAPTURE_TRANSACTION_STORAGE(kind, Type, Key) tableStorage.push_back(config.table<Type>().data());
    MG_CONFIG_TABLES(MG_CAPTURE_TRANSACTION_STORAGE)
#undef MG_CAPTURE_TRANSACTION_STORAGE
    const auto hitRoles = {battle::HitProtectRole::AirJuggle, battle::HitProtectRole::PvpHit,
                           battle::HitProtectRole::GetUp, battle::HitProtectRole::Frame,
                           battle::HitProtectRole::Revive, battle::HitProtectRole::Wake};
    const auto goodsRoles = {GoodsDropRole::HpPotion, GoodsDropRole::EpPotion};
    std::vector<int32_t> hitIds;
    std::vector<int32_t> goodsIds;
    for (auto role : hitRoles)
        hitIds.push_back(config.hitProtectBuffId(role));
    for (auto role : goodsRoles)
        goodsIds.push_back(config.goodsDropId(role));
    const auto* borrowedBuff = config.find<battle::BuffDef>(hitIds.front());
    const auto* borrowedGoods = config.find<GoodsConfig>(goodsIds.front());
    REQUIRE(borrowedBuff != nullptr);
    REQUIRE(borrowedGoods != nullptr);
    const auto* nestedStorage = borrowedGoods->relativePosition.data();
    const auto nestedValues = borrowedGoods->relativePosition;

    auto invalid = originalBytes;
    bool readFailure = false;
    SUBCASE("empty") { invalid.clear(); }
    SUBCASE("magic") { invalid[0] ^= 1; }
    SUBCASE("version") { invalid[7] ^= 1; }
    SUBCASE("schema") { invalid[8] ^= 1; }
    SUBCASE("truncated header") { invalid.resize(10); }
    SUBCASE("truncated archive") { invalid.pop_back(); }
    SUBCASE("trailing bytes") { invalid.push_back(0); }
    SUBCASE("hit index failure")
    {
        auto candidate = original;
        candidate.battle_buff.push_back(*borrowedBuff);
        invalid = ScopedResolverConfig::bytes(candidate);
    }
    SUBCASE("late goods failure after valid changed hit candidate")
    {
        auto candidate = original;
        // 交换现有角色归属，形成有效且与旧值不同的候选索引。
        for (auto& row : candidate.battle_buff)
        {
            if (row.id == hitIds[0]) row.hitProtectRole = battle::HitProtectRole::PvpHit;
            if (row.id == hitIds[1]) row.hitProtectRole = battle::HitProtectRole::AirJuggle;
        }
        candidate.goods.push_back(*borrowedGoods);
        invalid = ScopedResolverConfig::bytes(candidate);
    }
    SUBCASE("filename read failure") { readFailure = true; }
    if (readFailure)
        CHECK_FALSE(config.load("/mugen/config/phase3-absent-config.bin"));
    else
        CHECK_FALSE(config.loadBytes(invalid));
    CHECK(config.loaded());
    CHECK(config.table<battle::BuffDef>().data() == buffStorage);
    CHECK(config.table<GoodsConfig>().data() == goodsStorage);
    CHECK(config.find<battle::BuffDef>(hitIds.front()) == borrowedBuff);
    CHECK(config.find<GoodsConfig>(goodsIds.front()) == borrowedGoods);
    // 当前指针仍相同时才解引用旧借用，失败实现也不会触发悬空读取。
    if (config.find<battle::BuffDef>(hitIds.front()) == borrowedBuff)
        CHECK(borrowedBuff->hitProtectRole == battle::HitProtectRole::AirJuggle);
    if (config.find<GoodsConfig>(goodsIds.front()) == borrowedGoods)
    {
        CHECK(borrowedGoods->dropRole == GoodsDropRole::HpPotion);
        CHECK(borrowedGoods->relativePosition.data() == nestedStorage);
        CHECK(borrowedGoods->relativePosition == nestedValues);
    }
    size_t storageIndex = 0;
#define MG_CHECK_TRANSACTION_STORAGE(kind, Type, Key) CHECK(config.table<Type>().data() == tableStorage[storageIndex++]);
    MG_CONFIG_TABLES(MG_CHECK_TRANSACTION_STORAGE)
#undef MG_CHECK_TRANSACTION_STORAGE
    ConfigArchive current;
#define MG_COPY_TRANSACTION_TABLE(kind, Type, Key) current.kind = config.table<Type>();
    MG_CONFIG_TABLES(MG_COPY_TRANSACTION_TABLE)
#undef MG_COPY_TRANSACTION_TABLE
    CHECK(ScopedResolverConfig::bytes(current) == originalBytes);
    size_t index = 0;
    for (auto role : hitRoles) CHECK(config.hitProtectBuffId(role) == hitIds[index++]);
    index = 0;
    for (auto role : goodsRoles) CHECK(config.goodsDropId(role) == goodsIds[index++]);
}

TEST_CASE("Config reload commits archive and derived indexes together")
{
    using namespace mugen::conf;
    REQUIRE(mugen::test::ensureContentVfs());
    REQUIRE(Config::instance().load("/mugen/config/config.bin"));
    const ScopedResolverConfig scopedConfig;
    auto& config = Config::instance();
    auto candidate = scopedConfig.archive();
    const auto air = config.hitProtectBuffId(battle::HitProtectRole::AirJuggle);
    const auto pvp = config.hitProtectBuffId(battle::HitProtectRole::PvpHit);
    const auto hp = config.goodsDropId(GoodsDropRole::HpPotion);
    const auto ep = config.goodsDropId(GoodsDropRole::EpPotion);
    for (auto& row : candidate.battle_buff)
    {
        if (row.id == air) row.hitProtectRole = battle::HitProtectRole::PvpHit;
        if (row.id == pvp) row.hitProtectRole = battle::HitProtectRole::AirJuggle;
    }
    for (auto& row : candidate.goods)
    {
        if (row.id == hp) row.dropRole = GoodsDropRole::EpPotion;
        if (row.id == ep) row.dropRole = GoodsDropRole::HpPotion;
    }
    REQUIRE(scopedConfig.load(candidate));
    CHECK(config.loaded());
    CHECK(config.hitProtectBuffId(battle::HitProtectRole::AirJuggle) == pvp);
    CHECK(config.hitProtectBuffId(battle::HitProtectRole::PvpHit) == air);
    CHECK(config.goodsDropId(GoodsDropRole::HpPotion) == ep);
    CHECK(config.goodsDropId(GoodsDropRole::EpPotion) == hp);
    CHECK(config.get<battle::BuffDef>(pvp).hitProtectRole == battle::HitProtectRole::AirJuggle);
    CHECK(config.get<GoodsConfig>(ep).dropRole == GoodsDropRole::HpPotion);
    ConfigArchive current;
#define MG_COPY_COMMITTED_TABLE(kind, Type, Key) current.kind = config.table<Type>();
    MG_CONFIG_TABLES(MG_COPY_COMMITTED_TABLE)
#undef MG_COPY_COMMITTED_TABLE
    CHECK(ScopedResolverConfig::bytes(current) == ScopedResolverConfig::bytes(candidate));
}

TEST_CASE("Initial config failure remains unloaded")
{
    using namespace mugen::conf;
    Config config;
    auto invalid = ScopedResolverConfig::bytes(ConfigArchive{});
    SUBCASE("empty") { invalid.clear(); }
    SUBCASE("magic") { invalid[0] ^= 1; }
    SUBCASE("schema") { invalid[8] ^= 1; }
    SUBCASE("truncated") { invalid.pop_back(); }
    SUBCASE("trailing") { invalid.push_back(0); }
    SUBCASE("missing hit roles") {}
    SUBCASE("late goods failure after valid hit candidate")
    {
        REQUIRE(mugen::test::ensureContentVfs());
        REQUIRE(Config::instance().load("/mugen/config/config.bin"));
        const ScopedResolverConfig scopedConfig;
        auto candidate = scopedConfig.archive();
        candidate.goods.clear();
        invalid = ScopedResolverConfig::bytes(candidate);
    }
    CHECK_FALSE(config.loadBytes(invalid));
    CHECK_FALSE(config.loaded());
#define MG_CHECK_UNLOADED_TABLE(kind, Type, Key) CHECK(config.table<Type>().empty());
    MG_CONFIG_TABLES(MG_CHECK_UNLOADED_TABLE)
#undef MG_CHECK_UNLOADED_TABLE
    CHECK(config.hitProtectBuffId(battle::HitProtectRole::AirJuggle) == 0);
    CHECK(config.goodsDropId(GoodsDropRole::HpPotion) == 0);
}

TEST_CASE("ConfigLoad finds real skill 920000")
{
    REQUIRE(mugen::test::ensureContentVfs());
    mugen::conf::Config config;
    REQUIRE(config.load("/mugen/config/config.bin"));
    const auto* skill = config.find<mugen::conf::battle::SkillDef>(920000);
    REQUIRE(skill != nullptr);
    CHECK_FALSE(skill->sequences.empty());
    CHECK(config.find<mugen::conf::battle::SkillDef>(-123456) == nullptr);
}

TEST_CASE("AvatarAssetLoad finds lilimu motion and box timeline")
{
    REQUIRE(mugen::test::ensureContentVfs());
    auto* cache = mugen::AvatarAssetCache::getInstance();
    REQUIRE(cache->load("/mugen/config/avatar.bin"));
    const auto* motionMap = cache->getMotionMap("/mugen/motion/hero/rw_newzhujue_lilimu.motion");
    REQUIRE(motionMap != nullptr);
    const auto* motion = motionMap->findMotion("101");
    REQUIRE(motion != nullptr);
    REQUIRE(motion->clipCount() == 1);
    CHECK(motion->clipAtIndex(0)->timeline != nullptr);
}

TEST_CASE("AvatarAssetLoad refuses a schema-mismatched archive")
{
    REQUIRE(mugen::test::ensureContentVfs());
    std::vector<uint8_t> bytes;
    REQUIRE(mugen::io::vfs()->readFile("/mugen/config/avatar.bin", bytes) == vfs::Error::OK);
    REQUIRE(bytes.size() > 9);
    bytes[8] = 0;
    const char* invalidPath = "/user/mugen-avatar-schema-mismatch.bin";
    REQUIRE(mugen::io::vfs()->writeFile(invalidPath, bytes.data(), bytes.size()) == vfs::Error::OK);

    auto* cache = mugen::AvatarAssetCache::getInstance();
    CHECK_FALSE(cache->load(invalidPath));
}

TEST_CASE("ConfigLoad resolves every real row by its registered key policy")
{
    // Given the production archive.
    REQUIRE(mugen::test::ensureContentVfs());
    mugen::conf::Config config;
    REQUIRE(config.load("/mugen/config/config.bin"));

    // When each table is addressed using its declared identity.
    const auto checkTable = [&config]<class T>() {
        using namespace mugen::conf;
        using Policy     = typename ConfigTablePolicy<T>::Policy;
        const auto& rows = config.table<T>();
        REQUIRE_FALSE(rows.empty());
        for (size_t index = 0; index < rows.size(); ++index)
        {
            const auto key = [&]() {
                if constexpr (std::is_same_v<Policy, KeyByOrdinal>)
                    return static_cast<int32_t>(index + 1);
                else
                    return Policy::get(rows[index]);
            }();
            // Then the lookup identifies that exact row, including duplicate ids.
            CHECK(config.find<T>(key) == &rows[index]);
            CHECK(&config.get<T>(key) == &rows[index]);
        }
        if constexpr (std::is_same_v<Policy, KeyByOrdinal>)
        {
            CHECK(config.find<T>(0) == nullptr);
            CHECK(config.find<T>(static_cast<int32_t>(rows.size() + 1)) == nullptr);
        }
    };
#define MG_CHECK_CONFIG_TABLE(kind, Type, Key) checkTable.operator()<mugen::conf::Type>();
    MG_CONFIG_TABLES(MG_CHECK_CONFIG_TABLE)
#undef MG_CHECK_CONFIG_TABLE
}

TEST_CASE("ConfigLoad selects occupation specific fashion when ids overlap")
{
    // Given the production archive with shared fashion ids.
    REQUIRE(mugen::test::ensureContentVfs());
    mugen::conf::Config config;
    REQUIRE(config.load("/mugen/config/config.bin"));
    for (int32_t occupation : {1, 2, 4})
    {
        // When the full composite key is requested.
        const auto* fashion = config.find<mugen::conf::FashionConfig>({6001, occupation});
        // Then both key components match, rather than the first duplicate id.
        REQUIRE(fashion != nullptr);
        CHECK(fashion->id == 6001);
        CHECK(fashion->occupation == occupation);
    }
    CHECK(config.find<mugen::conf::FashionConfig>({6001, 99}) == nullptr);
}

TEST_CASE("ConfigLoad returns null when real reference chains dangle")
{
    // Given known source rows whose targets are absent.
    REQUIRE(mugen::test::ensureContentVfs());
    mugen::conf::Config config;
    REQUIRE(config.load("/mugen/config/config.bin"));
    const auto* clip = config.find<mugen::conf::battle::ClipDef>(501750);
    const auto* role = config.find<mugen::conf::battle::RoleDef>(41211);
    REQUIRE(clip != nullptr);
    REQUIRE(role != nullptr);
    int32_t spawnedEffectId = 0;
    for (const auto& cue : clip->cues)
    {
        if (cue.kind == mugen::conf::battle::ClipCueKind::SpawnEffect)
        {
            spawnedEffectId = cue.effectId;
            break;
        }
    }
    REQUIRE(spawnedEffectId != 0);
    REQUIRE_FALSE(role->aiId.empty());
    // When traversing the actual reference fields, then misses remain nullable.
    CHECK(config.find<mugen::conf::battle::EffectDef>(spawnedEffectId) == nullptr);
    CHECK(config.find<mugen::conf::battle::AiDef>(role->aiId.front()) == nullptr);
}

TEST_CASE("FashionResolver uses occupation and skips missing referenced fashion")
{
    // Given the same production configuration used by avatar callers.
    REQUIRE(mugen::test::ensureContentVfs());
    REQUIRE(mugen::conf::Config::instance().load("/mugen/config/config.bin"));
    for (int32_t role : {101, 102, 104})
    {
        mugen::FashionAppearance appearance;
        appearance.roleId                                      = role;
        appearance.equipFashion[mugen::FashionPosition::kHat]  = 6001;
        appearance.equipFashion[mugen::FashionPosition::kWing] = -123456;
        mugen::AvatarDesc desc;
        // When resolving a shared id and an absent reference together.
        REQUIRE(mugen::FashionResolver::resolve(appearance, desc));
        const auto* expected = mugen::conf::Config::instance().find<mugen::conf::ResFashionConfig>((role * 1000) + 121);
        REQUIRE(expected != nullptr);
        // Then the occupation-specific atlas survives the nullable miss.
        CHECK(std::find(desc.atlases.begin(), desc.atlases.end(), std::get<std::string>(expected->spine)) !=
              desc.atlases.end());
    }
}

TEST_CASE("FashionResolver uses occupation default weapon instead of role table artifact")
{
    REQUIRE(mugen::test::ensureContentVfs());
    REQUIRE(mugen::conf::Config::instance().load("/mugen/config/config.bin"));

    struct Expectation
    {
        int32_t roleId;
        int32_t weaponSpineId;
    };
    const Expectation expects[] = {
        {101, 14001},
        {102, 14101},
        {104, 14301},
    };
    for (const auto& it : expects)
    {
        mugen::FashionAppearance appearance;
        appearance.roleId = it.roleId;
        mugen::AvatarDesc desc;
        REQUIRE(mugen::FashionResolver::resolve(appearance, desc));
        CHECK(desc.accessory(mugen::AvatarAccessorySlot::kWeapon) == it.weaponSpineId);
    }
}

TEST_CASE("FashionResolver uses baseFashion weapon ResSpine as weapon accessory")
{
    REQUIRE(mugen::test::ensureContentVfs());
    REQUIRE(mugen::conf::Config::instance().load("/mugen/config/config.bin"));

    // 剑士蓝阶 1 武装（141001）的武器挂件 spine id。
    const auto* arm = mugen::conf::Config::instance().find<mugen::conf::ArmamentConfig>({141001, 1});
    REQUIRE(arm != nullptr);
    REQUIRE(arm->spineId > 0);

    mugen::FashionAppearance appearance;
    appearance.roleId = 101;
    appearance.baseFashion[mugen::FashionPosition::kWeapon] = arm->spineId;

    mugen::AvatarDesc desc;
    REQUIRE(mugen::FashionResolver::resolve(appearance, desc));
    CHECK(desc.accessory(mugen::AvatarAccessorySlot::kWeapon) == arm->spineId);
}

TEST_CASE("FashionResolver resolves phantom resources and animations without changing body or accessories")
{
    REQUIRE(mugen::test::ensureContentVfs());
    REQUIRE(mugen::conf::Config::instance().load("/mugen/config/config.bin"));

    // 职业动画与时装资源均为显式映射，测试不从编号或字符串推导。
    struct ClassExpectation
    {
        // 角色配置 id。
        int32_t roleId;
        // 幻影待机动画。
        const char* idle;
        // 幻影移动动画。
        const char* move;
        // 幻影消散动画。
        const char* fade;
    };
    const ClassExpectation classes[] = {
        {101, "shenyue_stand", "shenyue_run", "shenyue_fade"},
        {102, "ling_stand", "ling_run", "ling_fade"},
        {104, "lilimu_stand", "lilimu_run", "lilimu_fade"},
    };
    // 三款已导入时装，各自引用独立行为与 Spine 资源。
    struct FashionExpectation
    {
        // 时装 id。
        int32_t fashionId;
        // 行为表 id。
        int32_t behaviorId;
        // ResSpine 资源 id。
        int32_t resourceId;
    };
    const FashionExpectation fashions[] = {
        {7300, 73001, 17101},
        {7301, 73011, 17102},
        {7302, 73021, 17103},
    };
    for (const auto& cls : classes)
    {
        CAPTURE(cls.roleId);
        mugen::FashionAppearance appearance;
        appearance.roleId = cls.roleId;
        appearance.equipFashion[mugen::FashionPosition::kHalo] = 6161;
        appearance.baseFashion[mugen::FashionPosition::kPhantom] = 17101;
        mugen::AvatarDesc baseline;
        REQUIRE(mugen::FashionResolver::resolve(appearance, baseline));
        CHECK_FALSE(baseline.phantom.has_value());
        CHECK(baseline.accessory(mugen::AvatarAccessorySlot::kHaloFront) == 15015);
        CHECK(baseline.accessory(mugen::AvatarAccessorySlot::kHaloBack) == 15015);
        for (const auto& fashion : fashions)
        {
            CAPTURE(fashion.fashionId);
            const auto* behavior = mugen::conf::Config::instance().find<mugen::conf::FashionPhantomConfig>(
                fashion.behaviorId);
            REQUIRE(behavior != nullptr);
            CHECK(behavior->intervalMs == 500);
            CHECK(behavior->foreground);
            appearance.equipFashion[mugen::FashionPosition::kPhantom] = fashion.fashionId;
            mugen::AvatarDesc desc;
            REQUIRE(mugen::FashionResolver::resolve(appearance, desc));
            REQUIRE(desc.phantom.has_value());
            CHECK(desc.phantom->resourceId == fashion.resourceId);
            CHECK(desc.phantom->intervalMs == 500);
            CHECK(desc.phantom->foreground);
            CHECK(desc.phantom->idleAnimation == cls.idle);
            CHECK(desc.phantom->moveAnimation == cls.move);
            CHECK(desc.phantom->fadeAnimation == cls.fade);
            CHECK(desc.atlases == baseline.atlases);
            CHECK(desc.skeleton == baseline.skeleton);
            CHECK(desc.skin == baseline.skin);
            CHECK(desc.scale == baseline.scale);
            CHECK(desc.motionFile == baseline.motionFile);
            CHECK(desc.characterClass == baseline.characterClass);
            CHECK(desc.accessories == baseline.accessories);

            // 复用输出描述并卸下幻影时不得残留旧描述。
            appearance.equipFashion[mugen::FashionPosition::kPhantom] = 0;
            REQUIRE(mugen::FashionResolver::resolve(appearance, desc));
            CHECK_FALSE(desc.phantom.has_value());
            CHECK(desc.atlases == baseline.atlases);
            CHECK(desc.accessories == baseline.accessories);
        }
    }
}

TEST_CASE("FashionResolver rejects unknown or misplaced phantom fashion")
{
    REQUIRE(mugen::test::ensureContentVfs());
    REQUIRE(mugen::conf::Config::instance().load("/mugen/config/config.bin"));
    mugen::FashionAppearance appearance;
    appearance.roleId = 101;
    for (const int32_t id : {-123456, 7310, 7320, 6001})
    {
        CAPTURE(id);
        appearance.equipFashion[mugen::FashionPosition::kPhantom] = id;
        mugen::AvatarDesc desc;
        CHECK_FALSE(mugen::FashionResolver::resolve(appearance, desc));
        CHECK_FALSE(desc.phantom.has_value());
    }
    appearance.equipFashion.clear();
    appearance.equipFashion[mugen::FashionPosition::kHat] = 7300;
    mugen::AvatarDesc desc;
    CHECK_FALSE(mugen::FashionResolver::resolve(appearance, desc));
}

TEST_CASE("FashionResolver rejects invalid phantom behavior resource and animations")
{
    REQUIRE(mugen::test::ensureContentVfs());
    REQUIRE(mugen::conf::Config::instance().load("/mugen/config/config.bin"));
    const ScopedResolverConfig scopedConfig;
    auto archive = scopedConfig.archive();
    auto fashion = std::find_if(archive.fashion.begin(), archive.fashion.end(), [](const auto& row) {
        return row.id == 7300 && row.occupation == 1;
    });
    auto behavior = std::find_if(archive.fashion_phantom.begin(), archive.fashion_phantom.end(), [](const auto& row) {
        return row.id == 73001;
    });
    auto resource = std::find_if(archive.res_spine.begin(), archive.res_spine.end(), [](const auto& row) {
        return row.id == 17101;
    });
    auto avatarClass = std::find_if(archive.avatar_class.begin(), archive.avatar_class.end(), [](const auto& row) {
        return row.id == 1;
    });
    REQUIRE(fashion != archive.fashion.end());
    REQUIRE(behavior != archive.fashion_phantom.end());
    REQUIRE(resource != archive.res_spine.end());
    REQUIRE(avatarClass != archive.avatar_class.end());
    SUBCASE("unknown behavior") { fashion->phantomId = 2147483647; }
    SUBCASE("zero behavior id") { fashion->phantomId = 0; }
    SUBCASE("negative behavior id") { fashion->phantomId = -1; }
    SUBCASE("zero interval") { behavior->intervalMs = 0; }
    SUBCASE("negative interval") { behavior->intervalMs = -1; }
    SUBCASE("unknown resource") { fashion->spineUiId = 2147483647; }
    SUBCASE("zero resource id") { fashion->spineUiId = 0; }
    SUBCASE("negative resource id") { fashion->spineUiId = -1; }
    SUBCASE("empty resource path") { resource->fileName.clear(); }
    SUBCASE("missing idle animation") { avatarClass->phantomIdleAnimation.clear(); }
    SUBCASE("missing move animation") { avatarClass->phantomMoveAnimation.clear(); }
    SUBCASE("missing fade animation") { avatarClass->phantomFadeAnimation.clear(); }
    SUBCASE("missing avatar class") { archive.avatar_class.erase(avatarClass); }

    REQUIRE(scopedConfig.load(archive));
    mugen::FashionAppearance appearance;
    appearance.roleId = 101;
    appearance.equipFashion[mugen::FashionPosition::kPhantom] = 7300;
    mugen::AvatarDesc desc;
    CHECK_FALSE(mugen::FashionResolver::resolve(appearance, desc));
    CHECK_FALSE(desc.phantom.has_value());
}

TEST_CASE("FashionResolver prefers class phantom fashion and then uses common fashion")
{
    REQUIRE(mugen::test::ensureContentVfs());
    REQUIRE(mugen::conf::Config::instance().load("/mugen/config/config.bin"));
    const ScopedResolverConfig scopedConfig;
    auto archive = scopedConfig.archive();
    auto fashion = std::find_if(archive.fashion.begin(), archive.fashion.end(), [](const auto& row) {
        return row.id == 7300 && row.occupation == 1;
    });
    auto behavior = std::find_if(archive.fashion_phantom.begin(), archive.fashion_phantom.end(), [](const auto& row) {
        return row.id == 73001;
    });
    REQUIRE(fashion != archive.fashion.end());
    REQUIRE(behavior != archive.fashion_phantom.end());
    // 用同一时装编号的不同资源证明优先级，不从编号推导关联。
    auto common = *fashion;
    common.occupation = 0;
    common.spineUiId = 17103;
    fashion->spineUiId = 17102;
    behavior->intervalMs = 250;
    behavior->foreground = false;
    REQUIRE(std::none_of(archive.fashion.begin(), archive.fashion.end(), [](const auto& row) {
        return row.id == 7300 && row.occupation == 0;
    }));
    archive.fashion.push_back(common);
    std::sort(archive.fashion.begin(), archive.fashion.end(), [](const auto& lhs, const auto& rhs) {
        return mugen::conf::KeyByIdAndOccupation::get(lhs) < mugen::conf::KeyByIdAndOccupation::get(rhs);
    });
    REQUIRE(scopedConfig.load(archive));

    mugen::FashionAppearance appearance;
    appearance.roleId = 101;
    appearance.equipFashion[mugen::FashionPosition::kPhantom] = 7300;
    mugen::AvatarDesc desc;
    REQUIRE(mugen::FashionResolver::resolve(appearance, desc));
    REQUIRE(desc.phantom.has_value());
    CHECK(desc.phantom->resourceId == 17102);
    CHECK(desc.phantom->intervalMs == 250);
    CHECK_FALSE(desc.phantom->foreground);

    // 已找到但无效的职业行必须报错，不能改用公共行掩盖数据错误。
    auto specific = std::find_if(archive.fashion.begin(), archive.fashion.end(), [](const auto& row) {
        return row.id == 7300 && row.occupation == 1;
    });
    REQUIRE(specific != archive.fashion.end());
    specific->phantomId = 2147483647;
    REQUIRE(scopedConfig.load(archive));
    CHECK_FALSE(mugen::FashionResolver::resolve(appearance, desc));
    CHECK_FALSE(desc.phantom.has_value());

    std::erase_if(archive.fashion, [](const auto& row) { return row.id == 7300 && row.occupation == 1; });
    REQUIRE(scopedConfig.load(archive));
    REQUIRE(mugen::FashionResolver::resolve(appearance, desc));
    REQUIRE(desc.phantom.has_value());
    CHECK(desc.phantom->resourceId == 17103);
}

TEST_CASE("CharacterClassRules accepts enabled classes and rejects retired classes")
{
    REQUIRE(mugen::test::ensureContentVfs());
    REQUIRE(mugen::conf::Config::instance().load("/mugen/config/config.bin"));
    for (const int32_t id : {0, 3, 5, 6, 7, 999})
        CHECK_FALSE(mugen::character_class::fromId(id).has_value());
    for (const int32_t id : {1, 2, 4})
        CHECK(mugen::character_class::fromId(id).has_value());
    for (const auto characterClass : mugen::character_class::selectableClasses())
    {
        const auto roleId = mugen::character_class::defaultRoleId(characterClass);
        REQUIRE(roleId.has_value());
        CHECK(mugen::character_class::fromRoleId(*roleId) == characterClass);
    }
}
