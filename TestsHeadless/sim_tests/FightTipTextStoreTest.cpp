#include "doctest.h"

#if __has_include("ui/battle/FightTipTextStore.h")
#    include "ui/battle/FightTipTextStore.h"
#    define V1_HAS_FIGHT_TIP_TEXT_STORE 1
#else
#    define V1_HAS_FIGHT_TIP_TEXT_STORE 0
#endif

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace
{
void requireFightTipStoreCapability()
{
    REQUIRE_MESSAGE(V1_HAS_FIGHT_TIP_TEXT_STORE == 1,
                    "FightTipTextStore capability missing: real ui/battle/FightTipTextStore.h is required");
}

#if V1_HAS_FIGHT_TIP_TEXT_STORE
using gameui::FightTipTextStore;

// 夹具只拼接明确的 JSON token，不解析或模拟生产查询。
std::string fightRow(std::string_view changedField = {}, std::string_view token = {},
                     std::string_view omittedField = {})
{
    const std::array<std::pair<std::string_view, std::string_view>, 7> fields = {{
        {"textContentId", "700001"}, {"text", R"("Fixture text")"}, {"type", "1"},
        {"priority", "2"}, {"time", "8"}, {"nextTips", "0"}, {"image", "0"}}};
    std::string result = "{";
    bool first = true;
    for (const auto& [name, original] : fields)
    {
        if (name == omittedField)
            continue;
        if (!first)
            result += ',';
        first = false;
        result += '"';
        result += name;
        result += "\":";
        result += name == changedField ? token : original;
    }
    result += '}';
    return result;
}

std::string fightDocument(std::string_view row, std::string_view key = "7")
{
    return "{\"" + std::string(key) + "\":" + std::string(row) + "}";
}

std::string fightSeed()
{
    return "{\"7\":" + fightRow() + ",\"8\":" + fightRow() + "}";
}

// 每次拒绝均从真实已载入的存储出发，检查旧数据与候选数据都不可查询。
void requireFightRejected(std::string_view json)
{
    FightTipTextStore store;
    std::string error;
    REQUIRE(store.load(fightSeed(), error));
    CHECK_FALSE(store.load(json, error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(store.loaded());
    CHECK(store.find(7) == nullptr);
    CHECK(store.find(8) == nullptr);
    CHECK(store.find(999) == nullptr);
    CHECK(store.find(std::numeric_limits<std::int32_t>::max()) == nullptr);
}

constexpr std::string_view kFightRawJson =
    R"json(" \t{255,0,0}提示$@{1,2,3}<tag> 中文😀 \"%s\" %d %% \\n\\t\\r\\path\r\n尾\u0000\b\f\u001f ")json";

std::string fightRawText()
{
    std::string text = " \t{255,0,0}提示$@{1,2,3}<tag> 中文😀 \"%s\" %d %% \\n\\t\\r\\path\r\n尾";
    text.push_back('\0');
    text += "\b\f";
    text.push_back('\x1f');
    text += ' ';
    return text;
}

void requireTimeBits(std::string_view token, double expected)
{
    CAPTURE(token);
    FightTipTextStore store;
    std::string error = "previous error";
    REQUIRE(store.load(fightDocument(fightRow("time", token)), error));
    REQUIRE(store.loaded());
    CHECK(error.empty());
    const auto* record = store.find(7);
    REQUIRE(record != nullptr);
    CHECK(std::isfinite(record->time));
    CHECK(std::bit_cast<std::uint64_t>(record->time) == std::bit_cast<std::uint64_t>(expected));
    if (expected == 0.0)
        CHECK(std::signbit(record->time) == std::signbit(expected));
}
#endif
}  // namespace

TEST_CASE("FightTipTextStore: production header capability")
{
    requireFightTipStoreCapability();
#if V1_HAS_FIGHT_TIP_TEXT_STORE
    const FightTipTextStore store;
    CHECK_FALSE(store.loaded());
    CHECK(store.find(7) == nullptr);
#endif
}

TEST_CASE("FightTipTextStore: unloaded and loaded empty remain distinct")
{
    requireFightTipStoreCapability();
#if V1_HAS_FIGHT_TIP_TEXT_STORE
    FightTipTextStore store;
    CHECK_FALSE(store.loaded());
    for (const auto id : {std::numeric_limits<std::int32_t>::min(), -1, 0, 7,
                          std::numeric_limits<std::int32_t>::max()})
        CHECK(store.find(id) == nullptr);
    std::string error = "stale error";
    REQUIRE(store.load(" \n{}\t ", error));
    CHECK(store.loaded());
    CHECK(error.empty());
    CHECK(store.find(7) == nullptr);
    CHECK_FALSE(store.load("", error));
    CHECK_FALSE(store.loaded());
    CHECK_FALSE(error.empty());
    REQUIRE(store.load("{}", error));
    CHECK(store.loaded());
    CHECK(error.empty());
#endif
}

TEST_CASE("FightTipTextStore: records preserve metadata text provenance and image alternatives")
{
    requireFightTipStoreCapability();
#if V1_HAS_FIGHT_TIP_TEXT_STORE
    const std::string json = R"({
        "10":{"image":"","nextTips":-19,"time":-1.25,"priority":-4,"type":4,"text":"","textContentId":2147483647},
        "2":{"textContentId":700001,"text":" \t　 ","type":3,"priority":0,"time":0.0,"nextTips":0,"image":0}
    })";
    FightTipTextStore store;
    std::string error = "old";
    REQUIRE(store.load(json, error));
    CHECK(error.empty());
    const auto* ten = store.find(10);
    const auto* two = store.find(2);
    REQUIRE(ten != nullptr);
    REQUIRE(two != nullptr);
    CHECK(ten->textContentId == std::numeric_limits<std::int32_t>::max());
    CHECK(ten->text.empty());
    CHECK(ten->type == 4);
    CHECK(ten->priority == -4);
    CHECK(ten->nextTips == -19);
    CHECK(std::bit_cast<std::uint64_t>(ten->time) == std::bit_cast<std::uint64_t>(-1.25));
    REQUIRE(std::holds_alternative<std::string>(ten->image));
    CHECK(std::get<std::string>(ten->image).empty());
    CHECK(two->textContentId == 700001);
    CHECK(two->text == " \t　 ");
    CHECK(two->type == 3);
    CHECK(two->priority == 0);
    CHECK(two->nextTips == 0);
    REQUIRE(std::holds_alternative<std::int32_t>(two->image));
    CHECK(std::get<std::int32_t>(two->image) == 0);
    CHECK(store.find(700001) == nullptr);
    CHECK(store.find(2147483647) == nullptr);
#endif
}

TEST_CASE("FightTipTextStore: owned records outlive input mutation and const queries stay stable")
{
    requireFightTipStoreCapability();
#if V1_HAS_FIGHT_TIP_TEXT_STORE
    FightTipTextStore store;
    std::string error;
    const std::string expected = fightRawText();
    {
        const std::string row = "{\"textContentId\":123456,\"text\":" + std::string(kFightRawJson) +
                                ",\"type\":3,\"priority\":-2,\"time\":1.5,\"nextTips\":0,\"image\":" +
                                std::string(kFightRawJson) + "}";
        std::string input = fightDocument(row);
        REQUIRE(store.load(std::string_view(input.data(), input.size()), error));
        std::fill(input.begin(), input.end(), '#');
        input.clear();
        input.shrink_to_fit();
    }
    const auto& stable = store;
    const auto* record = stable.find(7);
    REQUIRE(record != nullptr);
    REQUIRE(std::holds_alternative<std::string>(record->image));
    const auto* textBytes = record->text.data();
    const auto* imageBytes = std::get<std::string>(record->image).data();
    for (int i = 0; i < 32; ++i)
    {
        CHECK(stable.loaded());
        REQUIRE(stable.find(7) == record);
        CHECK(record->text.size() == expected.size());
        CHECK(record->text == expected);
        CHECK(std::get<std::string>(record->image) == expected);
        CHECK(record->text.data() == textBytes);
        CHECK(std::get<std::string>(record->image).data() == imageBytes);
        CHECK(record->textContentId == 123456);
        CHECK(record->type == 3);
        CHECK(record->priority == -2);
        CHECK(record->nextTips == 0);
        CHECK(std::bit_cast<std::uint64_t>(record->time) == std::bit_cast<std::uint64_t>(1.5));
        CHECK(stable.find(-1) == nullptr);
        CHECK(stable.find(0) == nullptr);
        CHECK(stable.find(8) == nullptr);
    }
#endif
}

TEST_CASE("FightTipTextStore: root and text reference ids require positive int32 values")
{
    requireFightTipStoreCapability();
#if V1_HAS_FIGHT_TIP_TEXT_STORE
    for (const std::string_view key : {"", "0", "-1", "+1", "01", " 1", "1 ", "1.0", "1e1",
                                       "2147483648", "999999999999999999999999", "1\\u0000"})
    {
        CAPTURE(key);
        requireFightRejected(fightDocument(fightRow(), key));
    }
    for (const std::string_view value : {"0", "-1", "2147483648", "-2147483649", "1.0", "1e0", "\"1\"",
                                         "true", "null", "{}", "[]"})
    {
        CAPTURE(value);
        requireFightRejected(fightDocument(fightRow("textContentId", value)));
    }
    FightTipTextStore store;
    std::string error;
    const std::string json = "{\"\\u0031\":" + fightRow("textContentId", "1") +
                             ",\"2147483647\":" + fightRow("textContentId", "2147483647") + "}";
    REQUIRE(store.load(json, error));
    REQUIRE(store.find(1) != nullptr);
    REQUIRE(store.find(std::numeric_limits<std::int32_t>::max()) != nullptr);
    CHECK(store.find(1)->textContentId == 1);
    CHECK(store.find(std::numeric_limits<std::int32_t>::max())->textContentId ==
          std::numeric_limits<std::int32_t>::max());
#endif
}

TEST_CASE("FightTipTextStore: each of seven fields is required exactly once")
{
    requireFightTipStoreCapability();
#if V1_HAS_FIGHT_TIP_TEXT_STORE
    for (const std::string_view field : {"textContentId", "text", "type", "priority", "time", "nextTips", "image"})
    {
        CAPTURE(field);
        requireFightRejected(fightDocument(fightRow({}, {}, field)));
    }
    std::string extra = fightRow();
    extra.pop_back();
    extra += ",\"other\":0}";
    requireFightRejected(fightDocument(extra));
    std::string alias = fightRow({}, {}, "nextTips");
    alias.pop_back();
    alias += ",\"next_tips\":0}";
    requireFightRejected(fightDocument(alias));
    for (const std::string_view value : {"null", "false", "1", "\"text\"", "[]", "{}"})
        requireFightRejected(fightDocument(value));
    for (const std::string_view value : {"null", "false", "1", "[]", "{}"})
        requireFightRejected(fightDocument(fightRow("text", value)));
#endif
}

TEST_CASE("FightTipTextStore: duplicate ids and decoded field aliases reject whole input")
{
    requireFightTipStoreCapability();
#if V1_HAS_FIGHT_TIP_TEXT_STORE
    const std::string row = fightRow();
    requireFightRejected("{\"7\":" + row + ",\"7\":" + row + "}");
    requireFightRejected("{\"7\":" + row + ",\"\\u0037\":" + row + "}");
    for (const auto& [field, token] : std::array<std::pair<std::string_view, std::string_view>, 7>{{
             {"textContentId", "1"}, {"text", R"("other")"}, {"type", "4"}, {"priority", "-1"},
             {"time", "1.0"}, {"nextTips", "0"}, {"image", R"("")"}}})
    {
        CAPTURE(field);
        std::string duplicated = row;
        duplicated.pop_back();
        duplicated += ",\"" + std::string(field) + "\":" + std::string(token) + "}";
        requireFightRejected(fightDocument(duplicated));
    }
    std::string escaped = row;
    escaped.pop_back();
    escaped += R"(,"\u0074ime":8})";
    requireFightRejected(fightDocument(escaped));
    std::string nulField = row;
    nulField.pop_back();
    nulField += R"(,"time\u0000":8})";
    requireFightRejected(fightDocument(nulField));
    requireFightRejected("{\"fight_tips\":{\"7\":" + row + "}}");
#endif
}

TEST_CASE("FightTipTextStore: signed metadata preserves endpoints and rejects noninteger syntax")
{
    requireFightTipStoreCapability();
#if V1_HAS_FIGHT_TIP_TEXT_STORE
    for (const std::string_view field : {"type", "priority", "nextTips"})
    {
        CAPTURE(field);
        for (const auto& [token, expected] : std::array<std::pair<std::string_view, std::int32_t>, 5>{{
                 {"-2147483648", std::numeric_limits<std::int32_t>::min()}, {"-1", -1}, {"0", 0},
                 {"3", 3}, {"2147483647", std::numeric_limits<std::int32_t>::max()}}})
        {
            CAPTURE(token);
            FightTipTextStore store;
            std::string error;
            std::string json = "{\"7\":" + fightRow(field, token);
            if (field == "nextTips" && expected > 0)
                json += ",\"" + std::to_string(expected) + "\":" + fightRow();
            json += '}';
            REQUIRE(store.load(json, error));
            const auto* record = store.find(7);
            REQUIRE(record != nullptr);
            if (field == "type")
                CHECK(record->type == expected);
            else if (field == "priority")
                CHECK(record->priority == expected);
            else
                CHECK(record->nextTips == expected);
        }
        for (const std::string_view token : {"2147483648", "-2147483649", "1.0", "0.0", "1e0", "1.5",
                                             "\"1\"", "true", "false", "null", "[]", "{}"})
            requireFightRejected(fightDocument(fightRow(field, token)));
    }
#endif
}

TEST_CASE("FightTipTextStore: next edges preserve cycles and missing targets without rejecting parents")
{
    requireFightTipStoreCapability();
#if V1_HAS_FIGHT_TIP_TEXT_STORE
    FightTipTextStore store;
    std::string error;
    const std::string graph = "{\"7\":" + fightRow("nextTips", "7") +
                              ",\"10\":" + fightRow("nextTips", "11") +
                              ",\"11\":" + fightRow("nextTips", "10") +
                              ",\"12\":" + fightRow("nextTips", "11") +
                              ",\"13\":" + fightRow("nextTips", "-2147483648") +
                              ",\"14\":" + fightRow("nextTips", "0") + "}";
    REQUIRE(store.load(graph, error));
    for (const auto& [id, next] : std::array<std::pair<std::int32_t, std::int32_t>, 6>{{
             {7, 7}, {10, 11}, {11, 10}, {12, 11}, {13, std::numeric_limits<std::int32_t>::min()}, {14, 0}}})
    {
        const auto* record = store.find(id);
        REQUIRE(record != nullptr);
        CHECK(record->nextTips == next);
        CHECK(record->textContentId == 700001);
    }
    CHECK(store.find(700001) == nullptr);
    for (const auto missing : {999, 1000})
    {
        CAPTURE(missing);
        std::string json = "{\"7\":" + fightRow("nextTips", std::to_string(missing));
        if (missing == 1000)
            json += ",\"999\":" + fightRow();
        json += '}';
        REQUIRE(store.load(json, error));
        CHECK(store.loaded());
        CHECK(error.empty());
        const auto* parent = store.find(7);
        REQUIRE(parent != nullptr);
        CHECK(parent->nextTips == missing);
        CHECK(parent->textContentId == 700001);
        CHECK(parent->text == "Fixture text");
        CHECK(store.find(missing) == nullptr);
        if (missing == 1000)
            CHECK(store.find(999) != nullptr);
    }
#endif
}

TEST_CASE("FightTipTextStore: image accepts only integer zero or unmodified strings")
{
    requireFightTipStoreCapability();
#if V1_HAS_FIGHT_TIP_TEXT_STORE
    for (const std::string_view token : {"1", "-1", "2147483648", "0.0", "0e0", "true", "false", "null", "[]", "{}"})
        requireFightRejected(fightDocument(fightRow("image", token)));
    for (const std::string_view token : std::array<std::string_view, 4>{
             R"("")", R"(" \t　 ")", R"("ui://图/%s")", kFightRawJson})
    {
        CAPTURE(token);
        FightTipTextStore store;
        std::string error;
        REQUIRE(store.load(fightDocument(fightRow("image", token)), error));
        const auto* record = store.find(7);
        REQUIRE(record != nullptr);
        REQUIRE(std::holds_alternative<std::string>(record->image));
        if (token == R"("")")
            CHECK(std::get<std::string>(record->image).empty());
        else if (token == R"(" \t　 ")")
            CHECK(std::get<std::string>(record->image) == " \t　 ");
        else if (token == R"("ui://图/%s")")
            CHECK(std::get<std::string>(record->image) == "ui://图/%s");
        else
            CHECK(std::get<std::string>(record->image) == fightRawText());
    }
#endif
}

TEST_CASE("FightTipTextStore: decoded controls scalar unicode markup and literal escapes keep their lengths")
{
    requireFightTipStoreCapability();
#if V1_HAS_FIGHT_TIP_TEXT_STORE
    FightTipTextStore store;
    std::string error;
    REQUIRE(store.load(fightDocument(fightRow("text", kFightRawJson)), error));
    const auto* record = store.find(7);
    REQUIRE(record != nullptr);
    const std::string expected = fightRawText();
    CHECK(record->text.size() == expected.size());
    CHECK(record->text == expected);
    REQUIRE(record->text.find('\0') != std::string::npos);
    CHECK(record->text.substr(record->text.find('\0') + 1) == std::string("\b\f\x1f ", 4));
    REQUIRE(store.load(fightDocument(fightRow("text", R"("\u4e2d\u6587\ud83d\ude00")")), error));
    REQUIRE(store.find(7) != nullptr);
    CHECK(store.find(7)->text == "中文😀");
#endif
}

TEST_CASE("FightTipTextStore: malformed roots trailing data and raw NUL never load")
{
    requireFightTipStoreCapability();
#if V1_HAS_FIGHT_TIP_TEXT_STORE
    for (const std::string_view malformed : {"", " ", "{", "null", "false", "42", "\"text\"", "[]",
                                             "{} trailing", "{} {}", "/*comment*/{}", "{\"7\":{},}"})
        requireFightRejected(malformed);
    std::string trailing = fightSeed();
    trailing.push_back('\0');
    trailing += "ignored";
    requireFightRejected(std::string_view(trailing.data(), trailing.size()));
    std::string rawControl = "{\"7\":" + fightRow("text", "\"raw\nnewline\"") + "}";
    requireFightRejected(rawControl);
    std::string rawNul = "\"before";
    rawNul.push_back('\0');
    rawNul += "after\"";
    requireFightRejected(fightDocument(fightRow("text", rawNul)));
#endif
}

TEST_CASE("FightTipTextStore: invalid raw UTF8 and lone surrogates reject text image and keys")
{
    requireFightTipStoreCapability();
#if V1_HAS_FIGHT_TIP_TEXT_STORE
    const std::vector<std::string> invalid = {
        std::string("\xc0\xaf", 2), std::string("\xed\xa0\x80", 3), std::string("\xf4\x90\x80\x80", 4),
        std::string("\x80", 1), std::string("\xe4\xb8", 2), "\\uD800", "\\uDC00", "\\uD800x"};
    for (const auto& value : invalid)
    {
        const std::string token = "\"" + value + "\"";
        requireFightRejected(fightDocument(fightRow("text", token)));
        requireFightRejected(fightDocument(fightRow("image", token)));
        requireFightRejected(fightDocument(fightRow(), value));
    }
#endif
}

TEST_CASE("FightTipTextStore: failed reload clears prior and partial rows and later recovery replaces them")
{
    requireFightTipStoreCapability();
#if V1_HAS_FIGHT_TIP_TEXT_STORE
    FightTipTextStore store;
    std::string error;
    REQUIRE(store.load(fightSeed(), error));
    const std::string broken = "{\"999\":" + fightRow() + ",\"10\":" + fightRow("nextTips", "123.0") + "}";
    CHECK_FALSE(store.load(broken, error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(store.loaded());
    for (const auto id : {7, 8, 10, 123, 999})
        CHECK(store.find(id) == nullptr);
    REQUIRE(store.load(fightDocument(fightRow("text", R"("recovered")"), "10"), error));
    CHECK(error.empty());
    CHECK(store.loaded());
    CHECK(store.find(7) == nullptr);
    CHECK(store.find(999) == nullptr);
    REQUIRE(store.find(10) != nullptr);
    CHECK(store.find(10)->text == "recovered");
    REQUIRE(store.load("{}", error));
    CHECK(store.loaded());
    CHECK(store.find(10) == nullptr);
#endif
}

TEST_CASE("FightTipTextStore: floating time preserves signed zero subnormals fractions and finite extrema bit exactly")
{
    requireFightTipStoreCapability();
#if V1_HAS_FIGHT_TIP_TEXT_STORE
    static_assert(std::numeric_limits<double>::is_iec559 && std::numeric_limits<double>::digits == 53);
    struct TimeExample
    {
        std::string_view token;
        double expected;
    };
    const TimeExample examples[] = {
        {"0.0", 0.0}, {"-0.0", -0.0}, {"0", 0.0}, {"1e0", 1.0}, {"-1.25", -1.25},
        {"0.1", 0x1.999999999999ap-4}, {"1.0000000000000002", 0x1.0000000000001p0},
        {"4.9406564584124654e-324", std::numeric_limits<double>::denorm_min()},
        {"-4.9406564584124654e-324", -std::numeric_limits<double>::denorm_min()},
        {"2.2250738585072014e-308", std::numeric_limits<double>::min()},
        {"-2.2250738585072014e-308", -std::numeric_limits<double>::min()},
        {"1.7976931348623157e308", std::numeric_limits<double>::max()},
        {"-1.7976931348623157e308", -std::numeric_limits<double>::max()},
        {"9007199254740993.0", 0x1p53}, {"9007199254740993e0", 0x1p53},
        {"18446744073709551617.0", 0x1p64}};
    for (const auto& example : examples)
        requireTimeBits(example.token, example.expected);
#endif
}

TEST_CASE("FightTipTextStore: exact integer time accepts signed unsigned and beyond64 powers without a 2pow53 cap")
{
    requireFightTipStoreCapability();
#if V1_HAS_FIGHT_TIP_TEXT_STORE
    struct TimeExample
    {
        std::string_view token;
        double expected;
    };
    const TimeExample examples[] = {
        {"9007199254740991", 0x1.fffffffffffffp52}, {"-9007199254740991", -0x1.fffffffffffffp52},
        {"9007199254740992", 0x1p53}, {"-9007199254740992", -0x1p53},
        {"9007199254740994", 0x1.0000000000001p53}, {"-9007199254740994", -0x1.0000000000001p53},
        {"1152921504606846976", 0x1p60}, {"-1152921504606846976", -0x1p60},
        {"-9223372036854775808", -0x1p63}, {"9223372036854775808", 0x1p63},
        {"18446744073709549568", 0x1.fffffffffffffp63},
        {"18446744073709551616", 0x1p64}, {"-18446744073709551616", -0x1p64},
        {"1267650600228229401496703205376", 0x1p100}};
    for (const auto& example : examples)
        requireTimeBits(example.token, example.expected);
#endif
}

TEST_CASE("FightTipTextStore: inexact integer time rejects original digits even when rounded doubles coincide")
{
    requireFightTipStoreCapability();
#if V1_HAS_FIGHT_TIP_TEXT_STORE
    for (const std::string_view token : {"9007199254740993", "-9007199254740993", "9223372036854775807",
                                         "-9223372036854775807", "9223372036854775809", "-9223372036854775809",
                                         "18446744073709551615", "18446744073709551617",
                                         "-18446744073709551617", "1267650600228229401496703205377"})
    {
        CAPTURE(token);
        requireFightRejected(fightDocument(fightRow("time", token)));
    }
    // 浮点 token 可承载已舍入的 binary64；相邻整数 token 不能借此丢失原始位数。
    requireTimeBits("18446744073709551616", 0x1p64);
    requireTimeBits("18446744073709551617.0", 0x1p64);
    requireFightRejected(fightDocument(fightRow("time", "18446744073709551617")));
#endif
}

TEST_CASE("FightTipTextStore: nonnumeric nonfinite and overflow time rejects without retained state")
{
    requireFightTipStoreCapability();
#if V1_HAS_FIGHT_TIP_TEXT_STORE
    for (const std::string_view token : {"\"8\"", "true", "false", "null", "[]", "{}", "NaN", "Infinity",
                                         "-Infinity", "+Infinity", "1e309", "-1e309",
                                         "1.7976931348623159e308", "-1.7976931348623159e308"})
    {
        CAPTURE(token);
        requireFightRejected(fightDocument(fightRow("time", token)));
    }
#endif
}
