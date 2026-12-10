#include "doctest.h"

#include "ui/dungeon/DungeonText.h"

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

using gameui::DungeonTextStore;

namespace
{
constexpr std::string_view kDungeonTextPath = "/UI/dungeon_text.json";

constexpr std::string_view kValidFixture = R"json({"chapters":[{"id":1,"name":"初次登场"},{"id":53,"name":"最终章"}],
"copies":[{"id":101,"chapterId":1,"name":"1-1"},{"id":300001,"chapterId":53,"name":"远征"}],
"stages":[{"id":40101,"copyId":101,"name":"黄昏遭遇战"}]})json";

constexpr std::string_view kEmptyDomains = R"({"chapters":[],"copies":[],"stages":[]})";

// 拒绝时必须清空旧数据：不得保留先于坏条目解析的任何域。
void requireDungeonTextRejected(DungeonTextStore& store, std::string_view json)
{
    std::string error;
    CHECK_FALSE(store.load(kDungeonTextPath, json, error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(store.loaded());
    CHECK_FALSE(store.findChapter(1).has_value());
    CHECK_FALSE(store.findChapter(53).has_value());
    CHECK_FALSE(store.findCopy(101).has_value());
    CHECK_FALSE(store.findCopy(300001).has_value());
    CHECK_FALSE(store.findStage(40101).has_value());
    CHECK_FALSE(store.findStage(0).has_value());
}
}  // namespace

TEST_CASE("DungeonText: valid fixture loads and each domain finds by id")
{
    DungeonTextStore store;
    CHECK_FALSE(store.loaded());

    std::string error = "stale";
    REQUIRE(store.load(kDungeonTextPath, kValidFixture, error));
    CHECK(error.empty());
    CHECK(store.loaded());

    REQUIRE(store.findChapter(1).has_value());
    CHECK(*store.findChapter(1) == "初次登场");
    REQUIRE(store.findChapter(53).has_value());
    CHECK(*store.findChapter(53) == "最终章");
    REQUIRE(store.findCopy(101).has_value());
    CHECK(*store.findCopy(101) == "1-1");
    REQUIRE(store.findCopy(300001).has_value());
    CHECK(*store.findCopy(300001) == "远征");
    REQUIRE(store.findStage(40101).has_value());
    CHECK(*store.findStage(40101) == "黄昏遭遇战");

    // 缺失 id 与非正 id 一律未命中；查找不做任何数字顶替。
    for (const auto id : {0, -1, 2, 102, 40102, std::numeric_limits<std::int32_t>::min(),
                          std::numeric_limits<std::int32_t>::max()})
    {
        CAPTURE(id);
        CHECK_FALSE(store.findChapter(id).has_value());
        CHECK_FALSE(store.findCopy(id).has_value());
        CHECK_FALSE(store.findStage(id).has_value());
    }
}

TEST_CASE("DungeonText: empty domains load successfully and stay distinct from unloaded")
{
    DungeonTextStore store;
    std::string error;
    REQUIRE(store.load(kDungeonTextPath, kEmptyDomains, error));
    CHECK(error.empty());
    CHECK(store.loaded());
    CHECK_FALSE(store.findChapter(1).has_value());
    CHECK_FALSE(store.findCopy(101).has_value());
    CHECK_FALSE(store.findStage(40101).has_value());

    // 失败重载后回到未载入状态，与成功的空表区分。
    CHECK_FALSE(store.load(kDungeonTextPath, "", error));
    CHECK_FALSE(store.loaded());
    REQUIRE(store.load(kDungeonTextPath, kEmptyDomains, error));
    CHECK(store.loaded());
}

TEST_CASE("DungeonText: any invalid entry rejects the whole file and clears prior data")
{
    DungeonTextStore store;
    std::string error;
    REQUIRE(store.load(kDungeonTextPath, kValidFixture, error));
    CHECK(store.loaded());

    for (const std::string_view json : {
             // 根部形状。
             "", " ", "{", "null", "42", "\"text\"", "[]", "{} trailing", "{\"chapters\":[],\"copies\":[],\"stages\":[]},",
             // 缺域 / 重域 / 未知域。
             R"({"copies":[],"stages":[]})",
             R"({"chapters":[],"stages":[]})",
             R"({"chapters":[],"copies":[]})",
             R"({"chapters":[],"chapters":[],"copies":[],"stages":[]})",
             R"({"chapters":[],"copies":[],"stages":[],"desc":[]})",
             // 域不是数组。
             R"({"chapters":{},"copies":[],"stages":[]})",
             R"({"chapters":[],"copies":null,"stages":[]})",
             R"({"chapters":[],"copies":[],"stages":{"1":"x"}})",
             // 条目形状。
             R"({"chapters":[1],"copies":[],"stages":[]})",
             R"({"chapters":[["id"]],"copies":[],"stages":[]})",
             R"({"chapters":[{"id":1}],"copies":[],"stages":[]})",
             R"({"chapters":[{"id":1,"name":"a","extra":2}],"copies":[],"stages":[]})",
             R"({"chapters":[{"name":"a"}],"copies":[],"stages":[]})",
             // 字段类型。
             R"({"chapters":[{"id":"1","name":"a"}],"copies":[],"stages":[]})",
             R"({"chapters":[{"id":1.5,"name":"a"}],"copies":[],"stages":[]})",
             R"({"chapters":[{"id":2147483648,"name":"a"}],"copies":[],"stages":[]})",
             R"({"chapters":[{"id":1,"name":5}],"copies":[],"stages":[]})",
             R"({"chapters":[{"id":null,"name":"a"}],"copies":[],"stages":[]})",
             R"({"chapters":[],"copies":[{"id":101,"name":"a"}],"stages":[]})",
             R"({"chapters":[],"copies":[{"id":101,"chapterId":"1","name":"a"}],"stages":[]})",
             R"({"chapters":[],"copies":[],"stages":[{"id":40101,"name":"a"}]})",
             R"({"chapters":[],"copies":[],"stages":[{"id":40101,"copyId":1.5,"name":"a"}]})",
             // 域内 id 重复。
             R"({"chapters":[{"id":1,"name":"a"},{"id":1,"name":"b"}],"copies":[],"stages":[]})",
             R"({"chapters":[],"copies":[{"id":101,"chapterId":1,"name":"a"},{"id":101,"chapterId":2,"name":"b"}],"stages":[]})",
             R"({"chapters":[],"copies":[],"stages":[{"id":9,"copyId":1,"name":"a"},{"id":9,"copyId":2,"name":"b"}]})",
             // 名称不是合法 Unicode 标量。
             "{\"chapters\":[{\"id\":1,\"name\":\"\xed\xa0\x80\"}],\"copies\":[],\"stages\":[]}",
             R"({"chapters":[],"copies":[],"stages":[])"})
        requireDungeonTextRejected(store, json);

    // 恢复：再次载入有效文件后所有域重建。
    REQUIRE(store.load(kDungeonTextPath, kValidFixture, error));
    CHECK(error.empty());
    REQUIRE(store.findChapter(1).has_value());
    CHECK(*store.findChapter(1) == "初次登场");
    REQUIRE(store.findCopy(300001).has_value());
    CHECK(*store.findCopy(300001) == "远征");
    REQUIRE(store.findStage(40101).has_value());
    CHECK(*store.findStage(40101) == "黄昏遭遇战");
}

TEST_CASE("DungeonText: embedded control bytes and raw NUL handling")
{
    DungeonTextStore store;
    std::string error;

    // 解码后的控制字节属于原始名称，允许保留。
    REQUIRE(store.load(kDungeonTextPath,
                       R"({"chapters":[{"id":1,"name":"a\tb"}],"copies":[],"stages":[]})", error));
    REQUIRE(store.findChapter(1).has_value());
    CHECK(*store.findChapter(1) == "a\tb");

    // 源字节里的裸 NUL 整文件拒绝。
    std::string withNul = R"({"chapters":[{"id":1,"name":")";
    withNul.push_back('\0');
    withNul += R"("}],"copies":[],"stages":[]})";
    requireDungeonTextRejected(store, std::string_view(withNul.data(), withNul.size()));

    // 重载成功替换各域，旧 id 不再命中。
    REQUIRE(store.load(kDungeonTextPath, kValidFixture, error));
    CHECK(store.loaded());
    REQUIRE(store.findChapter(1).has_value());
    CHECK(*store.findChapter(1) == "初次登场");
    CHECK_FALSE(store.findCopy(1).has_value());
}
