#include "doctest.h"

#include "ui/dungeon/DungeonEntry.h"

#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/MapTables.h"
#include "mugen/core/serialize/BinaryArchive.h"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <limits>
#include <utility>
#include <vector>

using namespace mugen;
using gameui::DungeonEntryCategory;

namespace
{
// 读取 Content/mugen/config/config.bin 的原始字节。
std::vector<uint8_t> readConfigBytes()
{
    const std::string path = std::string(MUGEN_CONTENT_DIR) + "/mugen/config/config.bin";
    std::ifstream in(path, std::ios::binary);
    REQUIRE(in.good());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// 从已加载配置复制全部表，构造可追加行的测试归档。
conf::ConfigArchive archiveOf(const conf::Config& base)
{
    conf::ConfigArchive result;
#define MG_COPY_DUNGEON_TABLE(kind, Type, Key) result.kind = base.table<conf::Type>();
    MG_CONFIG_TABLES(MG_COPY_DUNGEON_TABLE)
#undef MG_COPY_DUNGEON_TABLE
    return result;
}

// 用与生产一致的文件头、模式哈希把归档加载进独立配置实例。
bool loadArchive(conf::Config& target, const conf::ConfigArchive& archive)
{
    ByteBuffer buffer;
    for (const auto value : conf::kConfigMagic)
        buffer.writeByte(value);
    buffer.writeUint32(conf::kConfigVersion);
    buffer.writeUint64(conf::configSchemaHash());
    BinaryWriter writer(buffer);
    if (!writer.write(archive))
        return false;
    writer.finish();
    return target.loadBytes(std::vector<uint8_t>(buffer.data(), buffer.data() + buffer.len()));
}

// 门的功能码提取方式与城镇一致：真实房间 id 优先，缺失时回退房间 id 列表首项。
std::optional<int32_t> townFunctionCode(const conf::Config& config, int32_t townId, int32_t portalId)
{
    const auto* town = config.find<conf::TownConfig>(townId);
    if (!town)
        return std::nullopt;
    const auto found = std::find(town->portalIds.begin(), town->portalIds.end(), portalId);
    if (found == town->portalIds.end())
        return std::nullopt;
    const auto index = static_cast<size_t>(found - town->portalIds.begin());
    if (index >= town->portalDestType.size() || town->portalDestType[index] != 1)
        return std::nullopt;
    if (index < town->portalDestRealRoomIds.size() && !town->portalDestRealRoomIds[index].empty() &&
        town->portalDestRealRoomIds[index].front() > 0)
        return town->portalDestRealRoomIds[index].front();
    if (index < town->portalDestRoomIds.size() && !town->portalDestRoomIds[index].empty())
        return town->portalDestRoomIds[index].front();
    return std::nullopt;
}

// 构造一行指定字段的副本/关卡/房间测试行；id 均取在现有表 id 之上，保持按键有序。
conf::CopyConfig syntheticCopy(int32_t id, int32_t stageId, int32_t recommendFighting)
{
    conf::CopyConfig copy;
    copy.id                = id;
    copy.stageId           = stageId;
    copy.recommendFighting = recommendFighting;
    return copy;
}

conf::StageConfig syntheticStage(int32_t id, int32_t roomId)
{
    conf::StageConfig stage;
    stage.id     = id;
    stage.roomId = roomId;
    return stage;
}

conf::RoomConfig syntheticRoom(int32_t id)
{
    conf::RoomConfig room;
    room.id     = id;
    room.mapKey = "synthetic_room";
    return room;
}

conf::ChapterConfig syntheticChapter(int32_t id, int32_t isHide, std::vector<int32_t> mainCopys)
{
    conf::ChapterConfig chapter;
    chapter.id        = id;
    chapter.isHide    = isHide;
    chapter.mainCopys = std::move(mainCopys);
    return chapter;
}
}  // namespace

TEST_CASE("DungeonEntry: function codes decode only 14 to Stage and 19 to Nest")
{
    CHECK(gameui::dungeonCategoryFromFunctionCode(14) == DungeonEntryCategory::Stage);
    CHECK(gameui::dungeonCategoryFromFunctionCode(19) == DungeonEntryCategory::Nest);
    for (const auto code : {0, 1, 5, 13, 15, 18, 20, 100, -14, -19, std::numeric_limits<int32_t>::min(),
                            std::numeric_limits<int32_t>::max()})
    {
        CAPTURE(code);
        CHECK_FALSE(gameui::dungeonCategoryFromFunctionCode(code).has_value());
    }
}

TEST_CASE("DungeonEntry: live stage catalog holds 640 runnable copies in authored order")
{
    conf::Config config;
    REQUIRE(config.loadBytes(readConfigBytes()));

    const auto nest = gameui::resolveDungeonCatalog(config, DungeonEntryCategory::Nest);
    CHECK(nest.entries.empty());

    const auto catalog = gameui::resolveDungeonCatalog(config, DungeonEntryCategory::Stage);
    REQUIRE(catalog.entries.size() == 640);

    // 章节升序、副本 id 不重复；条目顺序即目录顺序。
    bool chapterAscending = true;
    std::vector<int32_t> copyIds;
    copyIds.reserve(catalog.entries.size());
    for (size_t index = 0; index < catalog.entries.size(); ++index)
    {
        const auto& entry = catalog.entries[index];
        if (index > 0 && entry.chapterId < catalog.entries[index - 1].chapterId)
            chapterAscending = false;
        copyIds.push_back(entry.copyId);
    }
    CHECK(chapterAscending);
    const auto uniqueEnd = std::unique(copyIds.begin(), copyIds.end());
    CHECK(uniqueEnd == copyIds.end());

    // 每条目录事实都能复核回自身，推荐战力取自 copy 行原值。
    for (const auto& entry : catalog.entries)
    {
        CAPTURE(entry.copyId);
        const auto* copy = config.find<conf::CopyConfig>(entry.copyId);
        REQUIRE(copy != nullptr);
        CHECK(entry.recommendFighting == copy->recommendFighting);
        const auto recheck = gameui::findRunnableCopy(config, DungeonEntryCategory::Stage, entry.copyId);
        REQUIRE(recheck.has_value());
        CHECK(recheck->chapterId == entry.chapterId);
        CHECK(recheck->copyId == entry.copyId);
        CHECK(recheck->recommendFighting == entry.recommendFighting);
    }
}

TEST_CASE("DungeonEntry: live function gates decode Stage for 41#140 23#172 43#148 and Nest for 44#150")
{
    conf::Config config;
    REQUIRE(config.loadBytes(readConfigBytes()));

    const struct
    {
        int32_t townId;
        int32_t portalId;
        DungeonEntryCategory expected;
    } gates[] = {
        {41, 140, DungeonEntryCategory::Stage},
        {23, 172, DungeonEntryCategory::Stage},
        {43, 148, DungeonEntryCategory::Stage},
        {44, 150, DungeonEntryCategory::Nest},
    };
    for (const auto& gate : gates)
    {
        CAPTURE(gate.townId);
        CAPTURE(gate.portalId);
        const auto code = townFunctionCode(config, gate.townId, gate.portalId);
        REQUIRE(code.has_value());
        const auto category = gameui::dungeonCategoryFromFunctionCode(*code);
        REQUIRE(category.has_value());
        CHECK(*category == gate.expected);
    }
    // 城镇门不在功能类别码空间内，不能经解码入口得到类别。
    for (const auto& [townId, portalId] : std::initializer_list<std::pair<int32_t, int32_t>>{{41, 106}, {44, 101}})
    {
        CAPTURE(townId);
        CAPTURE(portalId);
        CHECK_FALSE(townFunctionCode(config, townId, portalId).has_value());
    }
}

TEST_CASE("DungeonEntry: Copy 106 stays outside the stage catalog despite a valid chain")
{
    conf::Config config;
    REQUIRE(config.loadBytes(readConfigBytes()));

    // Copy 106 的链路本身可走通：排除只能来自 mainCopys 归属，而不是链路损坏。
    const auto* copy = config.find<conf::CopyConfig>(106);
    REQUIRE(copy != nullptr);
    const auto* stage = config.find<conf::StageConfig>(copy->stageId);
    REQUIRE(stage != nullptr);
    CHECK(stage->roomId > 0);
    REQUIRE(config.find<conf::RoomConfig>(stage->roomId) != nullptr);

    const auto catalog = gameui::resolveDungeonCatalog(config, DungeonEntryCategory::Stage);
    CHECK(std::none_of(catalog.entries.begin(), catalog.entries.end(),
                       [](const gameui::DungeonCopyEntry& entry) { return entry.copyId == 106; }));
    CHECK_FALSE(gameui::findRunnableCopy(config, DungeonEntryCategory::Stage, 106).has_value());
}

TEST_CASE("DungeonEntry: findRunnableCopy accepts catalog members and rejects the others")
{
    conf::Config config;
    REQUIRE(config.loadBytes(readConfigBytes()));

    const auto catalog = gameui::resolveDungeonCatalog(config, DungeonEntryCategory::Stage);
    REQUIRE_FALSE(catalog.entries.empty());

    // 正例：目录首条副本可复核。
    const auto& first = catalog.entries.front();
    const auto entry  = gameui::findRunnableCopy(config, DungeonEntryCategory::Stage, first.copyId);
    REQUIRE(entry.has_value());
    CHECK(entry->chapterId == first.chapterId);
    CHECK(entry->copyId == first.copyId);
    CHECK(entry->recommendFighting == first.recommendFighting);

    // 负例：不存在的副本 id。
    CHECK_FALSE(gameui::findRunnableCopy(config, DungeonEntryCategory::Stage, 99999999).has_value());
    CHECK_FALSE(gameui::findRunnableCopy(config, DungeonEntryCategory::Stage, 0).has_value());
    CHECK_FALSE(gameui::findRunnableCopy(config, DungeonEntryCategory::Stage, -1).has_value());

    // 类别错配：可运行的 Stage 副本不属于空的 Nest 目录。
    CHECK_FALSE(gameui::findRunnableCopy(config, DungeonEntryCategory::Nest, first.copyId).has_value());
}

TEST_CASE("DungeonEntry: broken stage chains and hidden chapters stay out of the synthetic catalog")
{
    conf::Config base;
    REQUIRE(base.loadBytes(readConfigBytes()));
    auto archive = archiveOf(base);

    // 追加行 id 均大于现有表 id，保持各表按键有序。
    constexpr int32_t kChapter = 990001;
    constexpr int32_t kCopyNoRoomStage = 991001;   // 指向 roomId<=0 的关卡。
    constexpr int32_t kCopyMissingRoom = 991002;  // 指向存在但房间表缺失的房间。
    constexpr int32_t kCopyRunnable = 991003;     // 链路完整可走通。
    constexpr int32_t kCopyMissingStage = 991004; // 指向不存在的关卡行。
    constexpr int32_t kCopyHiddenChapter = 991005; // 只被隐藏章节引用的完整链路副本。

    archive.copy.push_back(syntheticCopy(kCopyNoRoomStage, 992001, 10));
    archive.copy.push_back(syntheticCopy(kCopyMissingRoom, 992002, 20));
    archive.copy.push_back(syntheticCopy(kCopyRunnable, 992003, 30));
    archive.copy.push_back(syntheticCopy(kCopyMissingStage, 992999, 40));
    archive.copy.push_back(syntheticCopy(kCopyHiddenChapter, 992004, 50));

    archive.stage.push_back(syntheticStage(992001, 0));
    archive.stage.push_back(syntheticStage(992002, 90000002));
    archive.stage.push_back(syntheticStage(992003, 90000003));
    archive.stage.push_back(syntheticStage(992004, 90000004));

    archive.room.push_back(syntheticRoom(90000003));
    archive.room.push_back(syntheticRoom(90000004));

    archive.chapter.push_back(syntheticChapter(kChapter, 0, {kCopyNoRoomStage, kCopyMissingRoom, kCopyRunnable,
                                                             kCopyMissingStage}));
    archive.chapter.push_back(syntheticChapter(990002, 1, {kCopyHiddenChapter}));

    conf::Config config;
    REQUIRE(loadArchive(config, archive));

    const auto catalog = gameui::resolveDungeonCatalog(config, DungeonEntryCategory::Stage);
    // 原有 640 条全部保留，新增章节只贡献链路完整的那一条。
    REQUIRE(catalog.entries.size() == 641);
    const auto synthetic = std::find_if(catalog.entries.begin(), catalog.entries.end(),
                                        [](const gameui::DungeonCopyEntry& entry) {
                                            return entry.copyId == kCopyRunnable;
                                        });
    REQUIRE(synthetic != catalog.entries.end());
    CHECK(synthetic->chapterId == kChapter);
    CHECK(synthetic->recommendFighting == 30);

    // roomId<=0、房间缺失、关卡行缺失、隐藏章节引用的副本都被目录拒绝。
    for (const auto copyId : {kCopyNoRoomStage, kCopyMissingRoom, kCopyMissingStage, kCopyHiddenChapter})
    {
        CAPTURE(copyId);
        CHECK(std::none_of(catalog.entries.begin(), catalog.entries.end(),
                           [copyId](const gameui::DungeonCopyEntry& entry) { return entry.copyId == copyId; }));
        CHECK_FALSE(gameui::findRunnableCopy(config, DungeonEntryCategory::Stage, copyId).has_value());
    }
    CHECK(gameui::findRunnableCopy(config, DungeonEntryCategory::Stage, kCopyRunnable).has_value());
    CHECK_FALSE(gameui::findRunnableCopy(config, DungeonEntryCategory::Nest, kCopyRunnable).has_value());
}
