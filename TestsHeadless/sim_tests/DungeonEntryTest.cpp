#include "doctest.h"

#include "ui/dungeon/DungeonEntry.h"
#include "mugen/core/serialize/BinaryArchive.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <utility>

using namespace mugen;
using namespace gameui;

namespace
{
std::string readContent(const char* relative)
{
    std::ifstream input(std::string(MUGEN_CONTENT_DIR) + relative, std::ios::binary);
    REQUIRE(input.good());
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

bool loadArchive(conf::Config& config, const conf::ConfigArchive& archive)
{
    ByteBuffer bytes;
    for (auto value : conf::kConfigMagic)
        bytes.writeByte(value);
    bytes.writeUint32(conf::kConfigVersion);
    bytes.writeUint64(conf::configSchemaHash());
    BinaryWriter writer(bytes);
    if (!writer.write(archive))
        return false;
    writer.finish();
    return config.loadBytes(std::vector<uint8_t>(bytes.data(), bytes.data() + bytes.len()));
}

conf::ConfigArchive archiveOf(const conf::Config& config)
{
    conf::ConfigArchive archive;
#define MG_COPY_DUNGEON_TABLE(kind, Type, Key) archive.kind = config.table<conf::Type>();
    MG_CONFIG_TABLES(MG_COPY_DUNGEON_TABLE)
#undef MG_COPY_DUNGEON_TABLE
    return archive;
}

std::string fixtureEntry(std::string_view identity,
                         std::string_view kind,
                         std::string_view category,
                         int level   = 1,
                         int chapter = 0,
                         int copy    = 0,
                         int stage   = 0,
                         int room    = 0)
{
    return "{\"entryId\":\"" + std::string(identity) +
           "\",\"name\":\"Source name\",\"groupName\":\"Source group\",\"source\":\"source[1]\","
           "\"category\":\"" +
           std::string(category) + "\",\"kind\":\"" + std::string(kind) +
           "\",\"reason\":\"Local room practice without mode, progress or rewards\",\"systemId\":19,\"openLevel\":" +
           std::to_string(level) + ",\"chapterId\":" + std::to_string(chapter) + ",\"copyId\":" + std::to_string(copy) +
           ",\"stageId\":" + std::to_string(stage) + ",\"roomId\":" + std::to_string(room) +
           ",\"recommendFighting\":0}";
}

DungeonEntryStore loadStore(const std::string& entries)
{
    DungeonEntryStore store;
    std::string error;
    REQUIRE(store.load("catalog", "{\"version\":1,\"entries\":[" + entries + "]}", error));
    CHECK(error.empty());
    return store;
}

const DungeonCopyEntry& entryById(const DungeonCatalog& catalog, const std::string& identity)
{
    const auto found = std::find_if(catalog.entries.begin(), catalog.entries.end(),
                                    [&](const auto& entry) { return entry.entryId == identity; });
    REQUIRE(found != catalog.entries.end());
    return *found;
}

void loadLiveConfig(conf::Config& config)
{
    const auto bytes = readContent("/mugen/config/config.bin");
    REQUIRE(config.loadBytes(std::vector<uint8_t>(bytes.begin(), bytes.end())));
}
}  // namespace

TEST_CASE("DungeonEntry: explicit function categories reject unknown codes")
{
    CHECK(dungeonCategoryFromFunctionCode(14) == DungeonEntryCategory::Stage);
    CHECK(dungeonCategoryFromFunctionCode(19) == DungeonEntryCategory::Nest);
    CHECK(dungeonCategoryFromFunctionCode(152) == DungeonEntryCategory::Explore);
    CHECK(dungeonCategoryFromFunctionCode(52) == DungeonEntryCategory::Explore);
    for (const int code : {15, 16, 124, 182, 184, 82, 83, 84, 170})
        CHECK(dungeonCategoryFromFunctionCode(code) == DungeonEntryCategory::Challenge);
    for (const int code : {228, 237, 239})
        CHECK(dungeonCategoryFromFunctionCode(code) == DungeonEntryCategory::Activity);
    for (const int code : {0, -14, 1, 13, 18, 20, 999})
        CHECK_FALSE(dungeonCategoryFromFunctionCode(code));
}

TEST_CASE("DungeonEntry: live mainline preserves membership and special practice never claims Copy")
{
    conf::Config config;
    loadLiveConfig(config);
    DungeonEntryStore store;
    std::string error;
    REQUIRE(store.load("/UI/dungeon_entries.json", readContent("/UI/dungeon_entries.json"), error));
    const auto mainline = resolveDungeonCatalog(config, store, DungeonEntryCategory::Stage, 99);
    REQUIRE(mainline.entries.size() == 640);
    CHECK(mainline.entries.front().copyId == 101);
    CHECK(mainline.entries.front().groupName == "初次登场");
    CHECK(std::none_of(mainline.entries.begin(), mainline.entries.end(),
                       [](const auto& entry) { return entry.copyId == 106; }));
    for (const auto& entry : mainline.entries)
    {
        CHECK(entry.kind == DungeonEntryKind::Copy);
        REQUIRE(entry.status == DungeonEntryStatus::Ready);
        CHECK(findRunnableEntry(config, store, DungeonEntryCategory::Stage, entry.entryId, 99));
        const auto* chapter = config.find<conf::ChapterConfig>(entry.chapterId);
        REQUIRE(chapter);
        CHECK(std::find(chapter->mainCopys.begin(), chapter->mainCopys.end(), entry.copyId) !=
              chapter->mainCopys.end());
    }
    const auto nest      = resolveDungeonCatalog(config, store, DungeonEntryCategory::Nest, 50);
    const auto& practice = entryById(nest, "Nest:19:other_nest:0:slot:1:practice");
    CHECK(practice.kind == DungeonEntryKind::PracticeRoom);
    CHECK_FALSE(practice.groupName.empty());
    CHECK(practice.status == DungeonEntryStatus::Ready);
    CHECK(practice.stageId == 3011);
    CHECK(practice.roomId == 48001);
    CHECK(practice.copyId == 0);
    CHECK_FALSE(findRunnableEntry(config, store, DungeonEntryCategory::Nest, "Nest:19:other_nest:0:formal", 99));
    CHECK_FALSE(findRunnableEntry(config, store, DungeonEntryCategory::Stage, practice.entryId, 99));
    CHECK_FALSE(findRunnableEntry(config, store, DungeonEntryCategory::Nest, practice.entryId, 49));
    CHECK(entryById(resolveDungeonCatalog(config, store, DungeonEntryCategory::Nest, 49), practice.entryId).status ==
          DungeonEntryStatus::LevelLocked);
    for (auto category : {DungeonEntryCategory::Explore, DungeonEntryCategory::Challenge, DungeonEntryCategory::Nest,
                          DungeonEntryCategory::Activity})
    {
        for (const auto& entry : resolveDungeonCatalog(config, store, category, 999).entries)
        {
            CHECK(entry.copyId == 0);
            if (entry.openLevel == 0)
                CHECK(entry.status == DungeonEntryStatus::Disabled);
            if (entry.kind == DungeonEntryKind::Unavailable)
                CHECK_FALSE(findRunnableEntry(config, store, category, entry.entryId, 999));
        }
    }
}

TEST_CASE("DungeonEntry: launch rechecks current chapter Copy Stage Room and map chain")
{
    conf::Config live;
    loadLiveConfig(live);
    const auto* copy = live.find<conf::CopyConfig>(101);
    REQUIRE(copy);
    const auto* stage = live.find<conf::StageConfig>(copy->stageId);
    REQUIRE(stage);
    const auto store = loadStore(fixtureEntry("copy", "Copy", "Stage", 1, 1, 101, stage->id, stage->roomId) + "," +
                                 fixtureEntry("practice", "PracticeRoom", "Nest", 50, 0, 0, stage->id, stage->roomId));
    REQUIRE(findRunnableEntry(live, store, DungeonEntryCategory::Stage, "copy", 99));
    REQUIRE(findRunnableEntry(live, store, DungeonEntryCategory::Nest, "practice", 99));
    auto archive                 = archiveOf(live);
    bool practiceResourceChanged = false;
    SUBCASE("hidden chapter")
    {
        archive.chapter.front().isHide = 1;
    }
    SUBCASE("removed mainCopys membership")
    {
        archive.chapter.front().mainCopys.clear();
    }
    SUBCASE("Copy points to another Stage")
    {
        const auto found =
            std::find_if(archive.copy.begin(), archive.copy.end(), [](const auto& row) { return row.id == 101; });
        REQUIRE(found != archive.copy.end());
        found->stageId = 0;
    }
    SUBCASE("Room map no longer available")
    {
        const auto found = std::find_if(archive.room.begin(), archive.room.end(),
                                        [&](const auto& row) { return row.id == stage->roomId; });
        REQUIRE(found != archive.room.end());
        found->mapKey.clear();
        practiceResourceChanged = true;
    }
    SUBCASE("Stage room chain changed")
    {
        const auto found = std::find_if(archive.stage.begin(), archive.stage.end(),
                                        [&](const auto& row) { return row.id == stage->id; });
        REQUIRE(found != archive.stage.end());
        found->roomId           = 0;
        practiceResourceChanged = true;
    }
    conf::Config changed;
    REQUIRE(loadArchive(changed, archive));
    CHECK_FALSE(findRunnableEntry(changed, store, DungeonEntryCategory::Stage, "copy", 99));
    CHECK(entryById(resolveDungeonCatalog(changed, store, DungeonEntryCategory::Stage, 99), "copy").status ==
          DungeonEntryStatus::MissingResource);
    CHECK(findRunnableEntry(changed, store, DungeonEntryCategory::Nest, "practice", 99).has_value() ==
          !practiceResourceChanged);
}

TEST_CASE("DungeonEntry: closed and unsupported entries remain closed at any level")
{
    conf::Config config;
    const auto store   = loadStore(fixtureEntry("closed", "PracticeRoom", "Nest", 0, 0, 0, 0, 20) + "," +
                                   fixtureEntry("formal", "Unavailable", "Nest", 1) + "," +
                                   fixtureEntry("missing", "PracticeRoom", "Nest", 1, 0, 0, 10, 20));
    const auto catalog = resolveDungeonCatalog(config, store, DungeonEntryCategory::Nest, 999);
    CHECK(entryById(catalog, "closed").status == DungeonEntryStatus::Disabled);
    CHECK(entryById(catalog, "formal").status == DungeonEntryStatus::Unsupported);
    CHECK(entryById(catalog, "missing").status == DungeonEntryStatus::MissingResource);
    for (const auto* id : {"closed", "formal", "missing", "absent"})
        CHECK_FALSE(findRunnableEntry(config, store, DungeonEntryCategory::Nest, id, 999));
}

TEST_CASE("DungeonEntry: malformed catalog fails closed and clears previous publication")
{
    const auto valid = fixtureEntry("practice", "PracticeRoom", "Nest", 50, 0, 0, 0, 20);
    auto store       = loadStore(valid);
    std::string error;
    for (const auto& invalid :
         {std::string("{}"), std::string("{\"version\":2,\"entries\":[]}"),
          std::string("{\"version\":1,\"entries\":[") + valid + "," + valid + "]}",
          std::string("{\"version\":1,\"entries\":[") + fixtureEntry("bad", "PracticeRoom", "Unknown", 1, 0, 0, 0, 20) +
              "]}",
          std::string("{\"version\":1,\"entries\":[") + fixtureEntry("bad", "PracticeRoom", "Nest", 1, 0, 123, 0, 20) +
              "]}",
          std::string("{\"version\":1,\"entries\":[") + fixtureEntry("bad", "Copy", "Nest", 1, 1, 123, 20, 30) + "]}"})
    {
        CHECK_FALSE(store.load("bad-catalog", invalid, error));
        CHECK_FALSE(error.empty());
        CHECK_FALSE(store.loaded());
        CHECK(store.entries().empty());
        conf::Config config;
        CHECK(resolveDungeonCatalog(config, store, DungeonEntryCategory::Nest, 99).entries.empty());
        CHECK_FALSE(findRunnableEntry(config, store, DungeonEntryCategory::Nest, "practice", 99));
    }
}

TEST_CASE("DungeonEntry: catalog rejects duplicate fields invalid Unicode and invalid scalar values")
{
    const auto valid = fixtureEntry("practice", "PracticeRoom", "Nest", 50, 0, 0, 0, 20);
    for (const auto& mutation : {std::pair<std::string, std::string>{"\"openLevel\":50", "\"openLevel\":-1"},
                                 {"\"openLevel\":50", "\"openLevel\":50.0"},
                                 {"\"roomId\":20", "\"roomId\":0"},
                                 {"\"kind\":\"PracticeRoom\"", "\"kind\":\"FormalMode\""},
                                 {"\"entryId\":\"practice\"", "\"entryId\":\"\\ud800\""},
                                 {"\"entryId\":\"practice\"", "\"entryId\":\"a\\u0000b\""},
                                 {"\"groupName\":\"Source group\"", "\"groupName\":\"\""},
                                 {"\"groupName\":\"Source group\"", "\"group\":\"Source group\""},
                                 {"\"groupName\":\"Source group\"", "\"groupName\":\"\\ud800\""},
                                 {"\"source\":\"source[1]\"", "\"name\":\"duplicate\""}})
    {
        auto entry          = valid;
        const auto position = entry.find(mutation.first);
        REQUIRE(position != std::string::npos);
        entry.replace(position, mutation.first.size(), mutation.second);
        DungeonEntryStore store;
        std::string error;
        CHECK_FALSE(store.load("invalid", "{\"version\":1,\"entries\":[" + entry + "]}", error));
        CHECK_FALSE(store.loaded());
    }
}
