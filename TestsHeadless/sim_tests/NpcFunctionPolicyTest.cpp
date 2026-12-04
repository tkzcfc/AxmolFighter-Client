#include "doctest.h"
#include "ui/town/NpcInteractionData.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

using namespace gameui;

namespace
{
constexpr std::string_view kText = R"({
    "names":{"2":"机器人","7":"若樱","8":"　 \t　","9":"","10":"　云姬　","2147483647":"终端\ud83c\udf1f"},
    "speech":{"2":"头顶台词","100":"欢迎来到城镇","101":""},
    "chat":{"2":"闲聊内容","9001":"{225,235,235}第一句@第二句\n仍在同一条内容中","9002":"另一条独立闲聊","9003":""}
})";

constexpr std::string_view kFunctions = R"({"functions":{
    "1":{"name":"装备","openLevel":13,"subsystems":[0]},
    "2":{"name":"时装","openLevel":1,"subsystems":[0]},
    "3":{"name":"未开放功能","openLevel":0,"subsystems":[0]},
    "4":{"name":"其他功能","openLevel":55,"subsystems":[0]},
    "5":{"name":"称号","openLevel":1,"subsystems":[0]},
    "6":{"name":"背包","openLevel":1,"subsystems":[0]},
    "7":{"name":"宠物","openLevel":35,"subsystems":[23,24]},
    "21":{"name":"技能","openLevel":5,"subsystems":[32,33,34,85]},
    "23":{"name":"宠物强化","openLevel":35,"subsystems":[0]},
    "24":{"name":"宠物上阵","openLevel":35,"subsystems":[0]},
    "32":{"name":"技能主界面","openLevel":5,"subsystems":[0]},
    "33":{"name":"技能升级","openLevel":5,"subsystems":[0]},
    "34":{"name":"技能芯片","openLevel":5,"subsystems":[0]},
    "70":{"name":"商店","openLevel":8,"subsystems":[0]},
    "85":{"name":"转职","openLevel":1,"subsystems":[0]},
    "128":{"name":"武装","openLevel":2,"subsystems":[0]},
    "2147483647":{"name":"边界编号","openLevel":2147483647,"subsystems":[]}
}})";

NpcInteractionData loadData(std::string_view text = kText, std::string_view functions = kFunctions)
{
    NpcInteractionData data;
    std::string error;
    REQUIRE(data.load(text, functions, error));
    REQUIRE(error.empty());
    return data;
}

NpcFunctionResolution route(const NpcInteractionData& data, std::initializer_list<int32_t> ids,
                            int32_t roleLevel = 100)
{
    return data.resolve(std::span<const int32_t>(ids.begin(), ids.size()), roleLevel);
}

std::string textDocument(std::string_view names = "{}", std::string_view speech = "{}", std::string_view chat = "{}")
{
    return "{\"names\":" + std::string(names) + ",\"speech\":" + std::string(speech) +
           ",\"chat\":" + std::string(chat) + "}";
}

std::string functionDocument(std::string_view rows)
{
    return "{\"functions\":" + std::string(rows) + "}";
}

void checkUnloaded(const NpcInteractionData& data)
{
    CHECK_FALSE(data.loaded());
    CHECK_FALSE(data.name(2).has_value());
    CHECK_FALSE(data.name(7).has_value());
    CHECK_FALSE(data.speech(2).has_value());
    CHECK_FALSE(data.chat(2).has_value());
    CHECK(data.functionFacts(2) == nullptr);
    CHECK(data.functionFacts(128) == nullptr);
    CHECK(route(data, {2}).status == NpcFunctionStatus::DataUnavailable);
}

void checkRejected(std::string_view text, std::string_view functions)
{
    auto data = loadData();
    std::string error;
    CHECK_FALSE(data.load(text, functions, error));
    CHECK_FALSE(error.empty());
    CHECK(std::all_of(error.begin(), error.end(), [](unsigned char ch) { return ch < 0x80; }));
    checkUnloaded(data);
}

std::string readAsset(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary);
    REQUIRE(input.is_open());
    std::string text{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    REQUIRE_FALSE(input.bad());
    return text;
}
}  // namespace

TEST_CASE("NpcFunctionPolicy: FeatureId extraction preserves every ordinal without aliasing source codes")
{
    CHECK(static_cast<int>(FeatureId::Dress) == 0);
    CHECK(static_cast<int>(FeatureId::Weapon) == 1);
    CHECK(static_cast<int>(FeatureId::Equip) == 2);
    CHECK(static_cast<int>(FeatureId::Skill) == 3);
    CHECK(static_cast<int>(FeatureId::Pet) == 4);
    CHECK(static_cast<int>(FeatureId::Profession) == 5);
    const auto data = loadData();
    CHECK(route(data, {2}).feature == FeatureId::Dress);
    for (const int32_t code : {1, 3, 4, 5, 6})
    {
        CAPTURE(code);
        const auto result = route(data, {code});
        CHECK(result.status == NpcFunctionStatus::UnsupportedFunction);
        CHECK_FALSE(result.feature.has_value());
    }
}

TEST_CASE("NpcFunctionPolicy: complete documents preserve authored function facts")
{
    NpcInteractionData data;
    std::string error = "previous error";
    REQUIRE(data.load(kText, kFunctions, error));
    CHECK(data.loaded());
    CHECK(error.empty());
    const auto* facts = data.functionFacts(7);
    REQUIRE(facts != nullptr);
    CHECK(facts->sourceCode == 7);
    CHECK(facts->name == "宠物");
    CHECK(facts->openLevel == 35);
    CHECK((facts->subsystems == std::vector<int32_t>{23, 24}));
    REQUIRE(data.functionFacts(70) != nullptr);
    CHECK(data.functionFacts(70)->name == "商店");
    CHECK(data.functionFacts(999) == nullptr);
    CHECK(data.functionFacts(0) == nullptr);
}

TEST_CASE("NpcFunctionPolicy: supported leaves enforce their exact positive level gates")
{
    struct Expected
    {
        int32_t code;
        FeatureId feature;
        int32_t level;
        std::string_view label;
    };
    const std::array expected{
        Expected{2, FeatureId::Dress, 1, "时装"},
        Expected{23, FeatureId::Pet, 35, "宠物强化"},
        Expected{32, FeatureId::Skill, 5, "技能主界面"},
        Expected{33, FeatureId::Skill, 5, "技能升级"},
        Expected{85, FeatureId::Profession, 1, "转职"},
        Expected{128, FeatureId::Weapon, 2, "武装"},
    };
    const auto data = loadData();
    for (const auto& entry : expected)
    {
        CAPTURE(entry.code);
        const auto locked = route(data, {entry.code}, entry.level - 1);
        CHECK(locked.status == NpcFunctionStatus::Locked);
        CHECK(locked.feature == entry.feature);
        CHECK(locked.requiredLevel == entry.level);
        CHECK(locked.resolvedSourceCode == entry.code);
        CHECK(locked.label == entry.label);
        CHECK(route(data, {entry.code}, entry.level).status == NpcFunctionStatus::Ready);
        CHECK(route(data, {entry.code}, std::numeric_limits<int32_t>::max()).status == NpcFunctionStatus::Ready);
    }
}

TEST_CASE("NpcFunctionPolicy: authored pet and skill groups select their first leaf")
{
    const auto data = loadData();
    const auto pet = route(data, {7}, 34);
    CHECK(pet.status == NpcFunctionStatus::Locked);
    CHECK(pet.feature == FeatureId::Pet);
    CHECK(pet.resolvedSourceCode == 23);
    CHECK(pet.requiredLevel == 35);
    CHECK(pet.label == "宠物强化");
    CHECK(route(data, {7}, 35).status == NpcFunctionStatus::Ready);
    const auto skill = route(data, {21}, 4);
    CHECK(skill.status == NpcFunctionStatus::Locked);
    CHECK(skill.feature == FeatureId::Skill);
    CHECK(skill.resolvedSourceCode == 32);
    CHECK(skill.requiredLevel == 5);
    CHECK(route(data, {21}, 5).status == NpcFunctionStatus::Ready);
}

TEST_CASE("NpcFunctionPolicy: nested subgroup order precedes all group gates")
{
    const auto data = loadData(kText, functionDocument(R"({
        "7":{"name":"Outer","openLevel":999,"subsystems":[0,21,23]},
        "21":{"name":"Inner","openLevel":0,"subsystems":[0,33,32]},
        "33":{"name":"Leaf","openLevel":5,"subsystems":[0]}
    })"));
    const auto result = route(data, {7}, 5);
    CHECK(result.status == NpcFunctionStatus::Ready);
    CHECK(result.feature == FeatureId::Skill);
    CHECK(result.requiredLevel == 5);
    CHECK(result.resolvedSourceCode == 33);
    CHECK(result.label == "Leaf");
    CHECK(route(data, {7}, 4).status == NpcFunctionStatus::Locked);
}

TEST_CASE("NpcFunctionPolicy: zero open level disables the final leaf")
{
    const auto data = loadData(kText, functionDocument(R"({
        "7":{"name":"Group","openLevel":35,"subsystems":[23]},
        "23":{"name":"Disabled leaf","openLevel":0,"subsystems":[0]},
        "2":{"name":"Disabled dress","openLevel":0,"subsystems":[]}
    })"));
    for (const int32_t code : {2, 7, 23})
    {
        CAPTURE(code);
        const auto result = route(data, {code}, std::numeric_limits<int32_t>::max());
        CHECK(result.status == NpcFunctionStatus::Disabled);
        CHECK(result.requiredLevel == 0);
    }
    CHECK(route(data, {7}).resolvedSourceCode == 23);
}

TEST_CASE("NpcFunctionPolicy: missing rows never substitute a group or its later children")
{
    const auto data = loadData(kText, functionDocument(R"({
        "7":{"name":"Group","openLevel":35,"subsystems":[999,23]},
        "23":{"name":"Pet","openLevel":35,"subsystems":[0]}
    })"));
    for (const int32_t code : {7, 999})
    {
        const auto result = route(data, {code});
        CHECK(result.status == NpcFunctionStatus::UnknownFunction);
        CHECK(result.resolvedSourceCode == 999);
        CHECK_FALSE(result.feature.has_value());
        CHECK_FALSE(result.label.has_value());
    }
}

TEST_CASE("NpcFunctionPolicy: unsupported facts cannot open screens through related codes")
{
    const auto data = loadData(kText, functionDocument(R"({
        "70":{"name":"Shop","openLevel":8,"subsystems":[2]},
        "2":{"name":"Dress","openLevel":1,"subsystems":[0]},
        "7":{"name":"Group","openLevel":35,"subsystems":[24,23]},
        "24":{"name":"Other pet screen","openLevel":35,"subsystems":[0]},
        "23":{"name":"Pet","openLevel":35,"subsystems":[0]}
    })"));
    const auto shop = route(data, {70});
    CHECK(shop.status == NpcFunctionStatus::UnsupportedFunction);
    CHECK(shop.resolvedSourceCode == 70);
    CHECK(shop.label == "Shop");
    CHECK_FALSE(shop.feature.has_value());
    const auto pet = route(data, {7});
    CHECK(pet.status == NpcFunctionStatus::UnsupportedFunction);
    CHECK(pet.resolvedSourceCode == 24);
    CHECK_FALSE(pet.feature.has_value());
}

TEST_CASE("NpcFunctionPolicy: empty and zero routes are NoFunction even without loaded assets")
{
    const NpcInteractionData empty;
    const auto loaded = loadData();
    for (const auto* data : {&empty, &loaded})
    {
        for (const auto result : {route(*data, {}), route(*data, {0}), route(*data, {0}, -1)})
        {
            CHECK(result.status == NpcFunctionStatus::NoFunction);
            CHECK_FALSE(result.feature.has_value());
            CHECK_FALSE(result.label.has_value());
            CHECK(result.requiredLevel == 0);
        }
    }
    CHECK(route(empty, {2}).status == NpcFunctionStatus::DataUnavailable);
}

TEST_CASE("NpcFunctionPolicy: negative routes and negative authored subsystems are malformed")
{
    const auto data = loadData();
    CHECK(route(data, {-2}).status == NpcFunctionStatus::MalformedFunction);
    CHECK(route(data, {std::numeric_limits<int32_t>::min()}).status == NpcFunctionStatus::MalformedFunction);
    CHECK(route(data, {2}, -1).status == NpcFunctionStatus::MalformedFunction);
    for (const auto subsystems : {"[-1,23]", "[23,-1]", "[0,-2147483648]"})
    {
        CAPTURE(subsystems);
        const auto functions = functionDocument(
            "{\"7\":{\"name\":\"Bad group\",\"openLevel\":35,\"subsystems\":" +
            std::string(subsystems) + "},\"2\":{\"name\":\"Dress\",\"openLevel\":1,\"subsystems\":[0]}}");
        const auto malformed = loadData(kText, functions);
        REQUIRE(malformed.functionFacts(7) != nullptr);
        CHECK(malformed.functionFacts(7)->subsystems.size() == 2);
        CHECK(route(malformed, {7}).status == NpcFunctionStatus::MalformedFunction);
        CHECK_FALSE(route(malformed, {7}).feature.has_value());
        CHECK(route(malformed, {2}).status == NpcFunctionStatus::Ready);
    }
}

TEST_CASE("NpcFunctionPolicy: groups without a positive subsystem have no fabricated fallback")
{
    for (const auto subsystems : {"[]", "[0]", "[0,0]"})
    {
        const auto functions = functionDocument(
            "{\"7\":{\"name\":\"Group\",\"openLevel\":35,\"subsystems\":" + std::string(subsystems) + "}}");
        const auto data = loadData(kText, functions);
        CHECK(route(data, {7}).status == NpcFunctionStatus::MalformedFunction);
        CHECK_FALSE(route(data, {7}).feature.has_value());
    }
}

TEST_CASE("NpcFunctionPolicy: recursive groups and self routes detect cycles")
{
    const auto data = loadData(kText, functionDocument(R"({
        "7":{"name":"Pet group","openLevel":35,"subsystems":[21]},
        "21":{"name":"Skill group","openLevel":5,"subsystems":[7]},
        "2":{"name":"Dress","openLevel":1,"subsystems":[2]}
    })"));
    for (const int32_t code : {2, 7, 21})
    {
        const auto result = route(data, {code});
        CHECK(result.status == NpcFunctionStatus::MalformedFunction);
        CHECK_FALSE(result.feature.has_value());
    }
}

TEST_CASE("NpcFunctionPolicy: every trailing system value is an unsupported argument")
{
    const auto data = loadData();
    for (const auto ids : {std::vector<int32_t>{2, 0}, {2, 32}, {7, 23}, {21, 33}, {128, 2}, {0, 2}, {-2, 128}})
    {
        const auto result = data.resolve(ids, 100);
        CHECK(result.status == NpcFunctionStatus::UnsupportedArguments);
        CHECK(result.resolvedSourceCode == ids.front());
        CHECK_FALSE(result.feature.has_value());
    }
}

TEST_CASE("NpcFunctionPolicy: name speech and chat namespaces remain independent alternatives")
{
    const auto data = loadData();
    CHECK(data.name(2) == "机器人");
    CHECK(data.speech(2) == "头顶台词");
    CHECK(data.chat(2) == "闲聊内容");
    CHECK(data.chat(9001) == "{225,235,235}第一句@第二句\n仍在同一条内容中");
    CHECK(data.chat(9002) == "另一条独立闲聊");
    CHECK_FALSE(data.name(9001).has_value());
    CHECK_FALSE(data.speech(9001).has_value());
    CHECK_FALSE(data.chat(100).has_value());
    CHECK_FALSE(data.chat(7).has_value());
}

TEST_CASE("NpcFunctionPolicy: missing empty and Unicode whitespace labels remain unresolved")
{
    const auto data = loadData();
    for (const int32_t id : {0, -1, 8, 9, 999})
        CHECK_FALSE(data.name(id).has_value());
    CHECK_FALSE(data.speech(101).has_value());
    CHECK_FALSE(data.chat(9003).has_value());
    CHECK(data.name(10) == "　云姬　");
    CHECK(data.name(std::numeric_limits<int32_t>::max()) == "终端🌟");
    const auto blank = loadData(kText, functionDocument(R"({
        "2":{"name":"　 \t\n\u00a0\u2009","openLevel":1,"subsystems":[0]}
    })"));
    CHECK(route(blank, {2}).status == NpcFunctionStatus::Ready);
    CHECK_FALSE(route(blank, {2}).label.has_value());
    const auto empty = loadData(kText, functionDocument(R"({
        "2":{"name":"","openLevel":1,"subsystems":[0]}
    })"));
    CHECK_FALSE(route(empty, {2}).label.has_value());
}

TEST_CASE("NpcFunctionPolicy: malformed JSON rejects both documents without stale data")
{
    for (const auto malformed : {"", " ", "{", "null", "[]", "true", "{} trailing", "{} {}", "{\"names\":{},}"})
    {
        CAPTURE(malformed);
        checkRejected(malformed, kFunctions);
        checkRejected(kText, malformed);
    }
}

TEST_CASE("NpcFunctionPolicy: complete text schema and string values are required")
{
    for (const auto malformed : {
             R"({})", R"({"names":{},"speech":{}})",
             R"({"names":{},"speech":{},"chat":{},"other":{}})",
             R"({"names":[],"speech":{},"chat":{}})",
             R"({"names":{},"speech":null,"chat":{}})",
             R"({"names":{},"speech":{},"chat":"text"})"})
        checkRejected(malformed, kFunctions);
    for (const auto value : {"null", "false", "1", "[]", "{}"})
    {
        const auto table = "{\"2\":" + std::string(value) + "}";
        checkRejected(textDocument(table), kFunctions);
        checkRejected(textDocument("{}", table), kFunctions);
        checkRejected(textDocument("{}", "{}", table), kFunctions);
    }
}

TEST_CASE("NpcFunctionPolicy: all tables require canonical positive int32 decimal keys")
{
    for (const auto key : {"", "0", "-1", "+1", "01", " 1", "1 ", "1.0", "1e1", "2147483648", "99999999999999999999"})
    {
        CAPTURE(key);
        const auto textTable = "{\"" + std::string(key) + "\":\"text\"}";
        checkRejected(textDocument(textTable), kFunctions);
        checkRejected(textDocument("{}", textTable), kFunctions);
        checkRejected(textDocument("{}", "{}", textTable), kFunctions);
        const auto functionTable = "{\"" + std::string(key) +
                                   "\":{\"name\":\"Function\",\"openLevel\":1,\"subsystems\":[0]}}";
        checkRejected(kText, functionDocument(functionTable));
    }
    const auto data = loadData();
    REQUIRE(data.functionFacts(std::numeric_limits<int32_t>::max()) != nullptr);
    CHECK(data.functionFacts(std::numeric_limits<int32_t>::max())->openLevel == std::numeric_limits<int32_t>::max());
}

TEST_CASE("NpcFunctionPolicy: duplicate schema fields and duplicate ids reject whole documents")
{
    for (const auto malformed : {
             R"({"names":{},"names":{},"speech":{},"chat":{}})",
             R"({"names":{},"speech":{},"speech":{}})",
             R"({"names":{"2":"first","2":"second"},"speech":{},"chat":{}})",
             R"({"names":{},"speech":{"2":"first","2":"second"},"chat":{}})",
             R"({"names":{},"speech":{},"chat":{"2":"first","2":"second"}})"})
        checkRejected(malformed, kFunctions);
    for (const auto malformed : {
             R"({"functions":{},"functions":{}})",
             R"({"functions":{"2":{"name":"A","openLevel":1,"subsystems":[0]},"2":{"name":"B","openLevel":1,"subsystems":[0]}}})",
             R"({"functions":{"2":{"name":"A","name":"B","openLevel":1,"subsystems":[0]}}})",
             R"({"functions":{"2":{"name":"A","openLevel":1,"openLevel":2}}})"})
        checkRejected(kText, malformed);
}

TEST_CASE("NpcFunctionPolicy: function rows require materialized typed fields and int32 arrays")
{
    for (const auto malformed : {R"({})", R"({"functions":[]})", R"({"functions":{},"extra":{}})"})
        checkRejected(kText, malformed);
    for (const auto row : {
             "null", "[]", "{}", R"({"name":"A","openLevel":1})",
             R"({"name":"A","subsystems":[0]})", R"({"openLevel":1,"subsystems":[0]})",
             R"({"name":2,"openLevel":1,"subsystems":[0]})",
             R"({"name":"A","openLevel":true,"subsystems":[0]})",
             R"({"name":"A","openLevel":1.0,"subsystems":[0]})",
             R"({"name":"A","openLevel":-1,"subsystems":[0]})",
             R"({"name":"A","openLevel":2147483648,"subsystems":[0]})",
             R"({"name":"A","openLevel":1,"subsystems":0})",
             R"({"name":"A","openLevel":1,"subsystems":null})",
             R"({"name":"A","openLevel":1,"subsystems":["23"]})",
             R"({"name":"A","openLevel":1,"subsystems":[true]})",
             R"({"name":"A","openLevel":1,"subsystems":[23.0]})",
             R"({"name":"A","openLevel":1,"subsystems":[null]})",
             R"({"name":"A","openLevel":1,"subsystems":[[]]})",
             R"({"name":"A","openLevel":1,"subsystems":[2147483648]})",
             R"({"name":"A","openLevel":1,"subsystems":[-2147483649]})",
             R"({"name":"A","openLevel":1,"subsystems":[0],"extra":0})"})
    {
        CAPTURE(row);
        checkRejected(kText, functionDocument("{\"2\":" + std::string(row) + "}"));
    }
    const auto empty = loadData(textDocument(), functionDocument("{}"));
    CHECK(empty.loaded());
    CHECK(route(empty, {2}).status == NpcFunctionStatus::UnknownFunction);
}

TEST_CASE("NpcFunctionPolicy: invalid UTF-8 escapes and NUL characters never enter stored text")
{
    for (const auto invalid : {std::string("\xc0\xaf", 2), std::string("\xed\xa0\x80", 3),
                              std::string("\xf4\x90\x80\x80", 4), std::string("\x80", 1),
                              std::string("\xe4\xb8", 2), std::string("\\uD800"), std::string("\\uDC00"),
                              std::string("\\u0000")})
    {
        const auto table = "{\"2\":\"" + invalid + "\"}";
        checkRejected(textDocument(table), kFunctions);
        checkRejected(textDocument("{}", table), kFunctions);
        checkRejected(textDocument("{}", "{}", table), kFunctions);
        checkRejected(kText, functionDocument("{\"2\":{\"name\":\"" + invalid +
                                               "\",\"openLevel\":1,\"subsystems\":[0]}}"));
    }
    auto rawNul = std::string(kText);
    rawNul.push_back('\0');
    rawNul += "hidden bytes";
    checkRejected(rawNul, kFunctions);
    auto functionNul = std::string(kFunctions);
    functionNul.push_back('\0');
    checkRejected(kText, functionNul);
    checkRejected(textDocument("{\"\xc0\xaf\":\"text\"}"), kFunctions);
}

TEST_CASE("NpcFunctionPolicy: failed reload clears old and partially parsed new data and can recover")
{
    auto data = loadData();
    const auto newText = textDocument(R"({"999":"New name"})", R"({"999":"New speech"})", R"({"999":"New chat"})");
    const auto badFunctions = functionDocument(R"({
        "128":{"name":"New weapon","openLevel":2,"subsystems":[0]},
        "2":{"name":"Invalid dress","openLevel":1}
    })");
    std::string error;
    CHECK_FALSE(data.load(newText, badFunctions, error));
    checkUnloaded(data);
    CHECK_FALSE(data.name(999).has_value());
    CHECK_FALSE(data.speech(999).has_value());
    CHECK_FALSE(data.chat(999).has_value());
    REQUIRE(data.load(kText, kFunctions, error));
    CHECK(error.empty());
    CHECK(data.loaded());
    CHECK(data.name(2) == "机器人");
    CHECK(route(data, {128}, 2).status == NpcFunctionStatus::Ready);
}

TEST_CASE("NpcFunctionPolicy: repeated const queries preserve facts text views and route results")
{
    const auto data = loadData();
    const auto* facts = data.functionFacts(7);
    REQUIRE(facts != nullptr);
    const auto original = *facts;
    const auto name = data.name(2);
    REQUIRE(name.has_value());
    const auto* nameBytes = name->data();
    const auto expected = route(data, {7}, 35);
    for (int iteration = 0; iteration < 32; ++iteration)
    {
        const auto result = route(data, {7}, 35);
        CHECK(result.status == expected.status);
        CHECK(result.feature == expected.feature);
        CHECK(result.requiredLevel == expected.requiredLevel);
        CHECK(result.resolvedSourceCode == expected.resolvedSourceCode);
        CHECK(result.label == expected.label);
        CHECK(route(data, {999}).status == NpcFunctionStatus::UnknownFunction);
        CHECK(route(data, {1}).status == NpcFunctionStatus::UnsupportedFunction);
        CHECK_FALSE(data.chat(999).has_value());
        CHECK(data.functionFacts(7) == facts);
        CHECK(data.name(2)->data() == nameBytes);
    }
    CHECK(facts->sourceCode == original.sourceCode);
    CHECK(facts->name == original.name);
    CHECK(facts->openLevel == original.openLevel);
    CHECK(facts->subsystems == original.subsystems);
    CHECK(data.loaded());
}

TEST_CASE("NpcFunctionPolicy: generated assets load through the same engine independent boundary")
{
#ifdef MUGEN_CONTENT_DIR
    const auto content = std::filesystem::path(MUGEN_CONTENT_DIR);
#else
    const auto content = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / "Content";
#endif
    const auto textPath = content / "UI" / "npc_text.json";
    const auto functionsPath = content / "UI" / "npc_functions.json";
    if (!std::filesystem::exists(textPath) && !std::filesystem::exists(functionsPath))
    {
        MESSAGE("Generated NPC assets are unavailable; JSON fixture cases still cover the policy.");
        return;
    }
    const auto data = loadData(readAsset(textPath), readAsset(functionsPath));
    CHECK(data.name(2) == "滚筒机器人");
    CHECK_FALSE(data.name(8).has_value());
    CHECK(data.speech(18239) == "每天记得来看我一眼，我会准备不一样的惊喜等你。");
    CHECK(data.chat(7000) == "想要解锁技能吗？");
    CHECK_FALSE(data.name(7000).has_value());
    CHECK_FALSE(data.name(312).has_value());
    CHECK_FALSE(data.chat(18239).has_value());
    struct Expected
    {
        int32_t code;
        FeatureId feature;
        int32_t leaf;
        int32_t level;
    };
    for (const auto entry : {Expected{2, FeatureId::Dress, 2, 1}, Expected{7, FeatureId::Pet, 23, 35},
                             Expected{21, FeatureId::Skill, 32, 5}, Expected{85, FeatureId::Profession, 85, 1},
                             Expected{128, FeatureId::Weapon, 128, 2}})
    {
        CAPTURE(entry.code);
        CHECK(route(data, {entry.code}, entry.level - 1).status == NpcFunctionStatus::Locked);
        const auto result = route(data, {entry.code}, entry.level);
        CHECK(result.status == NpcFunctionStatus::Ready);
        CHECK(result.feature == entry.feature);
        CHECK(result.resolvedSourceCode == entry.leaf);
        CHECK(result.requiredLevel == entry.level);
    }
    REQUIRE(data.functionFacts(1) != nullptr);
    REQUIRE(data.functionFacts(70) != nullptr);
    CHECK(route(data, {1}).status == NpcFunctionStatus::UnsupportedFunction);
    CHECK(route(data, {70}).status == NpcFunctionStatus::UnsupportedFunction);
    REQUIRE(data.functionFacts(85) != nullptr);
    CHECK(data.functionFacts(85)->name == "技能觉醒");
    for (const int32_t code : {211, 212, 213, 229, 280, 281, 282, 283, 284, 285, 286, 287, 288})
    {
        CAPTURE(code);
        const auto* facts = data.functionFacts(code);
        REQUIRE(facts != nullptr);
        CHECK(facts->name.empty());
        const auto result = route(data, {code});
        CHECK(result.status == NpcFunctionStatus::UnsupportedFunction);
        CHECK_FALSE(result.label.has_value());
    }
}
