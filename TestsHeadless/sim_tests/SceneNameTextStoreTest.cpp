#include "doctest.h"

#if __has_include("ui/battle/SceneNameTextStore.h")
#    include "ui/battle/SceneNameTextStore.h"
#    define V1_HAS_SCENE_NAME_TEXT_STORE 1
#else
#    define V1_HAS_SCENE_NAME_TEXT_STORE 0
#endif

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace
{
void requireSceneNameStoreCapability()
{
    REQUIRE_MESSAGE(V1_HAS_SCENE_NAME_TEXT_STORE == 1,
                    "SceneNameTextStore capability missing: real ui/battle/SceneNameTextStore.h is required");
}

#if V1_HAS_SCENE_NAME_TEXT_STORE
using gameui::SceneNameTextStore;

constexpr std::string_view kSceneSeed = R"({"7":"Previous scene","8":"Previous other scene"})";
constexpr std::string_view kSceneRawJson =
    R"json(" \t{255,0,0}提示$@{1,2,3}<tag> 中文😀 \"%s\" %d %% \\n\\t\\r\\path\r\n尾\u0000\b\f\u001f ")json";

std::string sceneDocument(std::string_view token, std::string_view key = "7")
{
    return "{\"" + std::string(key) + "\":" + std::string(token) + "}";
}

std::string sceneRawText()
{
    std::string text = " \t{255,0,0}提示$@{1,2,3}<tag> 中文😀 \"%s\" %d %% \\n\\t\\r\\path\r\n尾";
    text.push_back('\0');
    text += "\b\f";
    text.push_back('\x1f');
    text += ' ';
    return text;
}

// 拒绝不能保留旧名称，也不能泄漏先于坏条目解析的候选名称。
void requireSceneRejected(std::string_view json)
{
    SceneNameTextStore store;
    std::string error;
    REQUIRE(store.load(kSceneSeed, error));
    CHECK_FALSE(store.load(json, error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(store.loaded());
    CHECK_FALSE(store.find(7).has_value());
    CHECK_FALSE(store.find(8).has_value());
    CHECK_FALSE(store.find(999).has_value());
    CHECK_FALSE(store.find(std::numeric_limits<std::int32_t>::max()).has_value());
}
#endif
}  // namespace

TEST_CASE("SceneNameTextStore: production header capability")
{
    requireSceneNameStoreCapability();
#if V1_HAS_SCENE_NAME_TEXT_STORE
    const SceneNameTextStore store;
    CHECK_FALSE(store.loaded());
    CHECK_FALSE(store.find(7).has_value());
#endif
}

TEST_CASE("SceneNameTextStore: unloaded and loaded empty remain distinct")
{
    requireSceneNameStoreCapability();
#if V1_HAS_SCENE_NAME_TEXT_STORE
    SceneNameTextStore store;
    CHECK_FALSE(store.loaded());
    for (const auto id : {std::numeric_limits<std::int32_t>::min(), -1, 0, 7,
                          std::numeric_limits<std::int32_t>::max()})
        CHECK_FALSE(store.find(id).has_value());
    std::string error = "stale error";
    REQUIRE(store.load(" \n{}\t ", error));
    CHECK(store.loaded());
    CHECK(error.empty());
    CHECK_FALSE(store.find(7).has_value());
    CHECK_FALSE(store.load("", error));
    CHECK_FALSE(store.loaded());
    CHECK_FALSE(error.empty());
    REQUIRE(store.load("{}", error));
    CHECK(store.loaded());
    CHECK(error.empty());
#endif
}

TEST_CASE("SceneNameTextStore: bare strings keep empty whitespace and domain-specific values")
{
    requireSceneNameStoreCapability();
#if V1_HAS_SCENE_NAME_TEXT_STORE
    SceneNameTextStore store;
    std::string error = "old";
    REQUIRE(store.load(R"({"10":"Scene ten","7":"Scene seven","2":"","3":" \t　 "})", error));
    CHECK(error.empty());
    REQUIRE(store.find(2).has_value());
    CHECK(store.find(2)->empty());
    REQUIRE(store.find(3).has_value());
    CHECK(*store.find(3) == " \t　 ");
    REQUIRE(store.find(7).has_value());
    CHECK(*store.find(7) == "Scene seven");
    REQUIRE(store.find(10).has_value());
    CHECK(*store.find(10) == "Scene ten");
    CHECK_FALSE(store.find(700001).has_value());
    CHECK_FALSE(store.find(0).has_value());
    CHECK_FALSE(store.find(-1).has_value());
#endif
}

TEST_CASE("SceneNameTextStore: owned strings outlive input mutation and const queries stay stable")
{
    requireSceneNameStoreCapability();
#if V1_HAS_SCENE_NAME_TEXT_STORE
    SceneNameTextStore store;
    std::string error;
    {
        std::string input = sceneDocument(kSceneRawJson);
        REQUIRE(store.load(std::string_view(input.data(), input.size()), error));
        std::fill(input.begin(), input.end(), '#');
        input.clear();
        input.shrink_to_fit();
    }
    const auto& stable = store;
    const auto text = stable.find(7);
    REQUIRE(text.has_value());
    const auto* bytes = text->data();
    const std::string expected = sceneRawText();
    for (int i = 0; i < 32; ++i)
    {
        CHECK(stable.loaded());
        const auto again = stable.find(7);
        REQUIRE(again.has_value());
        CHECK(again->data() == bytes);
        CHECK(again->size() == expected.size());
        CHECK(*again == std::string_view(expected.data(), expected.size()));
        CHECK(*text == *again);
        CHECK_FALSE(stable.find(8).has_value());
        CHECK_FALSE(stable.find(-1).has_value());
        CHECK_FALSE(stable.find(0).has_value());
    }
#endif
}

TEST_CASE("SceneNameTextStore: keys require canonical positive int32 including decoded escapes")
{
    requireSceneNameStoreCapability();
#if V1_HAS_SCENE_NAME_TEXT_STORE
    for (const std::string_view key : {"", "0", "-1", "+1", "01", " 1", "1 ", "1.0", "1e1",
                                       "2147483648", "999999999999999999999999", "1\\u0000"})
    {
        CAPTURE(key);
        requireSceneRejected(sceneDocument(R"("value")", key));
    }
    SceneNameTextStore store;
    std::string error;
    REQUIRE(store.load(R"({"\u0031":"First scene","2147483647":"Last scene"})", error));
    REQUIRE(store.find(1).has_value());
    REQUIRE(store.find(std::numeric_limits<std::int32_t>::max()).has_value());
    CHECK(*store.find(1) == "First scene");
    CHECK(*store.find(std::numeric_limits<std::int32_t>::max()) == "Last scene");
#endif
}

TEST_CASE("SceneNameTextStore: duplicate ids escape aliases envelopes and nonstring values reject")
{
    requireSceneNameStoreCapability();
#if V1_HAS_SCENE_NAME_TEXT_STORE
    for (const std::string_view json : {
             R"({"7":"First","7":"Second"})", R"({"7":"Same","7":"Same"})",
             R"({"7":"First","\u0037":"Second"})", R"({"scene_names":{"7":"Name"}})",
             R"({"7":"Valid","unknown":"No extra domain"})"})
        requireSceneRejected(json);
    for (const std::string_view token : {"null", "true", "false", "1", "1.5", "[]", "{}",
                                         R"({"text":"No record envelope"})"})
        requireSceneRejected(sceneDocument(token));
#endif
}

TEST_CASE("SceneNameTextStore: decoded controls scalar unicode markup and literal escapes keep their lengths")
{
    requireSceneNameStoreCapability();
#if V1_HAS_SCENE_NAME_TEXT_STORE
    SceneNameTextStore store;
    std::string error;
    REQUIRE(store.load(sceneDocument(kSceneRawJson), error));
    const auto text = store.find(7);
    REQUIRE(text.has_value());
    const std::string expected = sceneRawText();
    CHECK(text->size() == expected.size());
    CHECK(*text == std::string_view(expected.data(), expected.size()));
    REQUIRE(text->find('\0') != std::string_view::npos);
    CHECK(text->substr(text->find('\0') + 1) == std::string_view("\b\f\x1f ", 4));
    REQUIRE(store.load(sceneDocument(R"("\u4e2d\u6587\ud83d\ude00")"), error));
    REQUIRE(store.find(7).has_value());
    CHECK(*store.find(7) == "中文😀");
#endif
}

TEST_CASE("SceneNameTextStore: malformed roots trailing data and raw NUL never load")
{
    requireSceneNameStoreCapability();
#if V1_HAS_SCENE_NAME_TEXT_STORE
    for (const std::string_view json : {"", " ", "{", "null", "false", "42", "\"text\"", "[]", "{} trailing",
                                       "{} {}", "/*comment*/{}", "{\"7\":\"Name\",}"})
        requireSceneRejected(json);
    std::string trailing(kSceneSeed);
    trailing.push_back('\0');
    trailing += "hidden bytes";
    requireSceneRejected(std::string_view(trailing.data(), trailing.size()));
    requireSceneRejected(sceneDocument("\"raw\nnewline\""));
    std::string rawNul = "\"before";
    rawNul.push_back('\0');
    rawNul += "after\"";
    requireSceneRejected(sceneDocument(rawNul));
#endif
}

TEST_CASE("SceneNameTextStore: invalid raw UTF8 and lone surrogates reject values and keys")
{
    requireSceneNameStoreCapability();
#if V1_HAS_SCENE_NAME_TEXT_STORE
    const std::vector<std::string> invalid = {
        std::string("\xc0\xaf", 2), std::string("\xed\xa0\x80", 3), std::string("\xf4\x90\x80\x80", 4),
        std::string("\x80", 1), std::string("\xe4\xb8", 2), "\\uD800", "\\uDC00", "\\uD800x"};
    for (const auto& value : invalid)
    {
        requireSceneRejected(sceneDocument("\"" + value + "\""));
        requireSceneRejected(sceneDocument(R"("Name")", value));
    }
#endif
}

TEST_CASE("SceneNameTextStore: failed reload clears prior and partial rows and later recovery replaces them")
{
    requireSceneNameStoreCapability();
#if V1_HAS_SCENE_NAME_TEXT_STORE
    SceneNameTextStore store;
    std::string error;
    REQUIRE(store.load(kSceneSeed, error));
    CHECK_FALSE(store.load(R"({"999":"Candidate","10":false})", error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(store.loaded());
    for (const auto id : {7, 8, 10, 999})
        CHECK_FALSE(store.find(id).has_value());
    REQUIRE(store.load(R"({"10":"Recovered scene"})", error));
    CHECK(error.empty());
    CHECK(store.loaded());
    REQUIRE(store.find(10).has_value());
    CHECK(*store.find(10) == "Recovered scene");
    CHECK_FALSE(store.find(7).has_value());
    CHECK_FALSE(store.find(999).has_value());
    REQUIRE(store.load("{}", error));
    CHECK(store.loaded());
    CHECK_FALSE(store.find(10).has_value());
#endif
}
