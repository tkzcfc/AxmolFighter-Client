#include "doctest.h"

#if __has_include("ui/battle/ContentTextStore.h")
#    include "ui/battle/ContentTextStore.h"
#    define V1_HAS_CONTENT_TEXT_STORE 1
#else
#    define V1_HAS_CONTENT_TEXT_STORE 0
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
void requireContentStoreCapability()
{
    REQUIRE_MESSAGE(V1_HAS_CONTENT_TEXT_STORE == 1,
                    "ContentTextStore capability missing: real ui/battle/ContentTextStore.h is required");
}

#if V1_HAS_CONTENT_TEXT_STORE
using gameui::ContentTextStore;

constexpr std::string_view kContentSeed = R"({"7":"Previous content","8":"Previous other content"})";
constexpr std::string_view kContentRawJson =
    R"json(" \t{255,0,0}提示$@{1,2,3}<tag> 中文😀 \"%s\" %d %% \\n\\t\\r\\path\r\n尾\u0000\b\f\u001f ")json";

std::string contentDocument(std::string_view token, std::string_view key = "7")
{
    return "{\"" + std::string(key) + "\":" + std::string(token) + "}";
}

std::string contentRawText()
{
    std::string text = " \t{255,0,0}提示$@{1,2,3}<tag> 中文😀 \"%s\" %d %% \\n\\t\\r\\path\r\n尾";
    text.push_back('\0');
    text += "\b\f";
    text.push_back('\x1f');
    text += ' ';
    return text;
}

// 拒绝后不能返回旧内容或已暂存的新内容，错误由调用者处理。
void requireContentRejected(std::string_view json)
{
    ContentTextStore store;
    std::string error;
    REQUIRE(store.load(kContentSeed, error));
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

TEST_CASE("ContentTextStore: production header capability")
{
    requireContentStoreCapability();
#if V1_HAS_CONTENT_TEXT_STORE
    const ContentTextStore store;
    CHECK_FALSE(store.loaded());
    CHECK_FALSE(store.find(7).has_value());
#endif
}

TEST_CASE("ContentTextStore: unloaded and loaded empty remain distinct")
{
    requireContentStoreCapability();
#if V1_HAS_CONTENT_TEXT_STORE
    ContentTextStore store;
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

TEST_CASE("ContentTextStore: bare strings keep empty whitespace and domain-specific values")
{
    requireContentStoreCapability();
#if V1_HAS_CONTENT_TEXT_STORE
    ContentTextStore store;
    std::string error = "old";
    REQUIRE(store.load(R"({"10":"Content ten","7":"Content seven","2":"","3":" \t　 "})", error));
    CHECK(error.empty());
    REQUIRE(store.find(2).has_value());
    CHECK(store.find(2)->empty());
    REQUIRE(store.find(3).has_value());
    CHECK(*store.find(3) == " \t　 ");
    REQUIRE(store.find(7).has_value());
    CHECK(*store.find(7) == "Content seven");
    REQUIRE(store.find(10).has_value());
    CHECK(*store.find(10) == "Content ten");
    CHECK_FALSE(store.find(700001).has_value());
    CHECK_FALSE(store.find(0).has_value());
    CHECK_FALSE(store.find(-1).has_value());
#endif
}

TEST_CASE("ContentTextStore: owned strings outlive input mutation and const queries stay stable")
{
    requireContentStoreCapability();
#if V1_HAS_CONTENT_TEXT_STORE
    ContentTextStore store;
    std::string error;
    {
        std::string input = contentDocument(kContentRawJson);
        REQUIRE(store.load(std::string_view(input.data(), input.size()), error));
        std::fill(input.begin(), input.end(), '#');
        input.clear();
        input.shrink_to_fit();
    }
    const auto& stable = store;
    const auto text = stable.find(7);
    REQUIRE(text.has_value());
    const auto* bytes = text->data();
    const std::string expected = contentRawText();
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

TEST_CASE("ContentTextStore: keys require canonical positive int32 including decoded escapes")
{
    requireContentStoreCapability();
#if V1_HAS_CONTENT_TEXT_STORE
    for (const std::string_view key : {"", "0", "-1", "+1", "01", " 1", "1 ", "1.0", "1e1",
                                       "2147483648", "999999999999999999999999", "1\\u0000"})
    {
        CAPTURE(key);
        requireContentRejected(contentDocument(R"("value")", key));
    }
    ContentTextStore store;
    std::string error;
    REQUIRE(store.load(R"({"\u0031":"First content","2147483647":"Last content"})", error));
    REQUIRE(store.find(1).has_value());
    REQUIRE(store.find(std::numeric_limits<std::int32_t>::max()).has_value());
    CHECK(*store.find(1) == "First content");
    CHECK(*store.find(std::numeric_limits<std::int32_t>::max()) == "Last content");
#endif
}

TEST_CASE("ContentTextStore: duplicate ids escape aliases envelopes and nonstring values reject")
{
    requireContentStoreCapability();
#if V1_HAS_CONTENT_TEXT_STORE
    for (const std::string_view json : {
             R"({"7":"First","7":"Second"})", R"({"7":"Same","7":"Same"})",
             R"({"7":"First","\u0037":"Second"})", R"({"content_text":{"7":"Content"}})",
             R"({"7":"Valid","unknown":"No extra domain"})"})
        requireContentRejected(json);
    for (const std::string_view token : {"null", "true", "false", "1", "1.5", "[]", "{}",
                                         R"({"text":"No record envelope"})"})
        requireContentRejected(contentDocument(token));
#endif
}

TEST_CASE("ContentTextStore: decoded controls scalar unicode markup and literal escapes keep their lengths")
{
    requireContentStoreCapability();
#if V1_HAS_CONTENT_TEXT_STORE
    ContentTextStore store;
    std::string error;
    REQUIRE(store.load(contentDocument(kContentRawJson), error));
    const auto text = store.find(7);
    REQUIRE(text.has_value());
    const std::string expected = contentRawText();
    CHECK(text->size() == expected.size());
    CHECK(*text == std::string_view(expected.data(), expected.size()));
    REQUIRE(text->find('\0') != std::string_view::npos);
    CHECK(text->substr(text->find('\0') + 1) == std::string_view("\b\f\x1f ", 4));
    REQUIRE(store.load(contentDocument(R"("\u4e2d\u6587\ud83d\ude00")"), error));
    REQUIRE(store.find(7).has_value());
    CHECK(*store.find(7) == "中文😀");
#endif
}

TEST_CASE("ContentTextStore: malformed roots trailing data and raw NUL never load")
{
    requireContentStoreCapability();
#if V1_HAS_CONTENT_TEXT_STORE
    for (const std::string_view json : {"", " ", "{", "null", "false", "42", "\"text\"", "[]", "{} trailing",
                                       "{} {}", "/*comment*/{}", "{\"7\":\"Content\",}"})
        requireContentRejected(json);
    std::string trailing(kContentSeed);
    trailing.push_back('\0');
    trailing += "hidden bytes";
    requireContentRejected(std::string_view(trailing.data(), trailing.size()));
    requireContentRejected(contentDocument("\"raw\nnewline\""));
    std::string rawNul = "\"before";
    rawNul.push_back('\0');
    rawNul += "after\"";
    requireContentRejected(contentDocument(rawNul));
#endif
}

TEST_CASE("ContentTextStore: invalid raw UTF8 and lone surrogates reject values and keys")
{
    requireContentStoreCapability();
#if V1_HAS_CONTENT_TEXT_STORE
    const std::vector<std::string> invalid = {
        std::string("\xc0\xaf", 2), std::string("\xed\xa0\x80", 3), std::string("\xf4\x90\x80\x80", 4),
        std::string("\x80", 1), std::string("\xe4\xb8", 2), "\\uD800", "\\uDC00", "\\uD800x"};
    for (const auto& value : invalid)
    {
        requireContentRejected(contentDocument("\"" + value + "\""));
        requireContentRejected(contentDocument(R"("Content")", value));
    }
#endif
}

TEST_CASE("ContentTextStore: failed reload clears prior and partial rows and later recovery replaces them")
{
    requireContentStoreCapability();
#if V1_HAS_CONTENT_TEXT_STORE
    ContentTextStore store;
    std::string error;
    REQUIRE(store.load(kContentSeed, error));
    CHECK_FALSE(store.load(R"({"999":"Candidate","10":false})", error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(store.loaded());
    for (const auto id : {7, 8, 10, 999})
        CHECK_FALSE(store.find(id).has_value());
    REQUIRE(store.load(R"({"10":"Recovered content"})", error));
    CHECK(error.empty());
    CHECK(store.loaded());
    REQUIRE(store.find(10).has_value());
    CHECK(*store.find(10) == "Recovered content");
    CHECK_FALSE(store.find(7).has_value());
    CHECK_FALSE(store.find(999).has_value());
    REQUIRE(store.load("{}", error));
    CHECK(store.loaded());
    CHECK_FALSE(store.find(10).has_value());
#endif
}
