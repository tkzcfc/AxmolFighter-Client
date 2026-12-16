#include "doctest.h"
#include "ui/input/KeyBindingsData.h"

#include <array>
#include <string_view>

using namespace gameui;
using mugen::sim::DirectionKey;
using mugen::sim::InputKey;

namespace
{
// 比较生效字段，保证拒绝后返回整套默认值而非保留已解析的部分。
void checkBindings(const NamedKeyBindings& actual, const NamedKeyBindings& expected)
{
    REQUIRE(actual.size() == expected.size());
    for (const auto& [name, input] : expected)
    {
        const auto it = actual.find(name);
        REQUIRE(it != actual.end());
        CHECK(it->second.isDirection == input.isDirection);
        if (input.isDirection)
            CHECK(it->second.direction == input.direction);
        else
            CHECK(it->second.key == input.key);
    }
}
}  // namespace

TEST_CASE("KeyBindingsTest: defaults retain all movement, action and hotbar bindings")
{
    const auto defaults = defaultKeyBindings();
    std::string error;
    CHECK(validateKeyBindings(defaults, error));
    CHECK(error.empty());
    REQUIRE(defaults.size() == 28);
    CHECK(defaults.at("KEY_LEFT_ARROW").isDirection);
    CHECK(defaults.at("KEY_LEFT_ARROW").direction == DirectionKey::Left);
    CHECK(defaults.at("KEY_RIGHT_ARROW").direction == DirectionKey::Right);
    CHECK(defaults.at("KEY_UP_ARROW").direction == DirectionKey::Up);
    CHECK(defaults.at("KEY_DOWN_ARROW").direction == DirectionKey::Down);
    CHECK(defaults.at("KEY_X").key == InputKey::Attack);
    CHECK(defaults.at("KEY_C").key == InputKey::Jump);
    CHECK(defaults.at("KEY_SPACE").key == InputKey::Skill);
    CHECK(defaults.at("KEY_Z").key == InputKey::Dodge);
    CHECK(defaults.at("KEY_V").key == InputKey::Crazy);
    CHECK(defaults.at("KEY_B").key == InputKey::Awaken);
    constexpr std::array<std::string_view, mugen::sim::kHotbarKeyCount> hotbar = {
        "KEY_A", "KEY_S", "KEY_D", "KEY_F", "KEY_G", "KEY_H", "KEY_Q", "KEY_W",
        "KEY_E", "KEY_R", "KEY_T", "KEY_Y", "KEY_U", "KEY_I", "KEY_O", "KEY_P"};
    for (size_t index = 0; index < hotbar.size(); ++index)
    {
        const auto it = defaults.find(hotbar[index]);
        REQUIRE(it != defaults.end());
        CHECK_FALSE(it->second.isDirection);
        CHECK(it->second.key == mugen::sim::hotbarKey(index));
    }
    CHECK(defaults.at("KEY_N").key == InputKey::Artifact1);
    CHECK(defaults.at("KEY_M").key == InputKey::Artifact2);
}

TEST_CASE("KeyBindingsTest: named bindings round-trip without merging defaults")
{
    auto bindings = defaultKeyBindings();
    bindings.erase("KEY_X");
    bindings.emplace("KEY_F2", BoundInput{false, DirectionKey::Left, InputKey::Attack});
    std::string error;
    const auto text = serializeKeyBindings(bindings, error);
    REQUIRE(text.has_value());
    CHECK(error.empty());
    CHECK(text->find("KEY_F2=Attack\n") != std::string::npos);
    const auto loaded = parseKeyBindings(*text);
    CHECK(loaded.error.empty());
    checkBindings(loaded.bindings, bindings);
    CHECK(loaded.bindings.find("KEY_X") == loaded.bindings.end());
    CHECK(serializeKeyBindings(loaded.bindings, error) == text);
}

TEST_CASE("KeyBindingsTest: duplicate physical keys reject the whole set and reset to defaults")
{
    for (const auto text : {"KEY_F2=Jump\nKEY_X=Attack\nKEY_X=Dodge\n", "KEY_X=Attack\nKEY_X=Attack\n"})
    {
        const auto loaded = parseKeyBindings(text);
        CHECK(loaded.error == "Duplicate physical key: KEY_X");
        checkBindings(loaded.bindings, defaultKeyBindings());
        CHECK(loaded.bindings.find("KEY_F2") == loaded.bindings.end());
    }
}

TEST_CASE("KeyBindingsTest: unknown physical key names and numeric codes reject the whole set")
{
    for (const auto name : {"KEY_UNKNOWN", "KEY_NONE", "999999", "-1"})
    {
        const auto loaded = parseKeyBindings("KEY_F2=Jump\n" + std::string(name) + "=Attack\n");
        CHECK(loaded.error == "Unknown physical key: " + std::string(name));
        checkBindings(loaded.bindings, defaultKeyBindings());
    }
}

TEST_CASE("KeyBindingsTest: unknown logical inputs and invalid enum values are rejected")
{
    for (const auto name : {"Unknown", "None", "Any", "HotbarAll", "Attack|Jump", "4294967295"})
    {
        const auto loaded = parseKeyBindings("KEY_F2=Jump\nKEY_X=" + std::string(name) + "\n");
        CHECK(loaded.error == "Unknown logical input: " + std::string(name));
        checkBindings(loaded.bindings, defaultKeyBindings());
    }

    std::string error;
    auto invalid = defaultKeyBindings();
    invalid.at("KEY_X").key = static_cast<InputKey>(1u << 31);
    CHECK_FALSE(serializeKeyBindings(invalid, error).has_value());
    CHECK(error == "Unknown logical input for physical key: KEY_X");
    invalid = defaultKeyBindings();
    invalid.at("KEY_UP_ARROW").direction = static_cast<DirectionKey>(255);
    CHECK_FALSE(validateKeyBindings(invalid, error));
    CHECK(error == "Unknown logical input for physical key: KEY_UP_ARROW");
    invalid = defaultKeyBindings();
    invalid.emplace("KEY_UNKNOWN", BoundInput{false, DirectionKey::Left, InputKey::Attack});
    CHECK_FALSE(serializeKeyBindings(invalid, error).has_value());
    CHECK(error == "Unknown physical key: KEY_UNKNOWN");
}

TEST_CASE("KeyBindingsTest: every logical input is required in a saved full set")
{
    auto withoutAttack = defaultKeyBindings();
    withoutAttack.erase("KEY_X");
    std::string error;
    CHECK_FALSE(validateKeyBindings(withoutAttack, error));
    CHECK(error == "Missing required binding: Attack");

    auto withoutSkill = defaultKeyBindings();
    withoutSkill.erase("KEY_SPACE");
    CHECK_FALSE(validateKeyBindings(withoutSkill, error));
    CHECK(error == "Missing required binding: Skill");
    // 合法完整集逐项删除后，解析器必须拒绝并返回整套默认值。
    std::string serializeError;
    const auto text = serializeKeyBindings(defaultKeyBindings(), serializeError);
    REQUIRE(text.has_value());
    for (const auto& [physical, input] : defaultKeyBindings())
    {
        auto incomplete = *text;
        const auto begin = incomplete.find(physical + '=');
        REQUIRE(begin != std::string::npos);
        incomplete.erase(begin, incomplete.find('\n', begin) - begin + 1);
        const auto loaded = parseKeyBindings(incomplete);
        CHECK_FALSE(loaded.error.empty());
        checkBindings(loaded.bindings, defaultKeyBindings());
    }
    auto missingSkillText = *text;
    const auto skillBegin = missingSkillText.find("KEY_SPACE=");
    missingSkillText.erase(skillBegin, missingSkillText.find('\n', skillBegin) - skillBegin + 1);
    const auto missingSkill = parseKeyBindings(missingSkillText);
    CHECK(missingSkill.error == "Missing required binding: Skill");
    checkBindings(missingSkill.bindings, defaultKeyBindings());

    const auto partial = parseKeyBindings("KEY_F1=Attack");
    CHECK(partial.error.starts_with("Missing required binding: Left, Right, Up, Down, Jump, Skill"));
    checkBindings(partial.bindings, defaultKeyBindings());
}

TEST_CASE("KeyBindingsTest: twelve-slot saved sets are rejected and rebuilt without merging")
{
    std::string error;
    auto text = serializeKeyBindings(defaultKeyBindings(), error);
    REQUIRE(text.has_value());
    for (const auto* physical : {"KEY_U", "KEY_I", "KEY_O", "KEY_P"})
    {
        const auto begin = text->find(std::string(physical) + '=');
        REQUIRE(begin != std::string::npos);
        text->erase(begin, text->find('\n', begin) - begin + 1);
    }
    const auto loaded = parseKeyBindings(*text);
    CHECK(loaded.error == "Missing required binding: Hotbar13, Hotbar14, Hotbar15, Hotbar16");
    checkBindings(loaded.bindings, defaultKeyBindings());
}

TEST_CASE("KeyBindingsTest: empty and malformed stored data reset to the complete defaults")
{
    for (const auto text : {"", "KEY_F2=Jump\ninvalid", "\n", "KEY_X=Attack=Jump", "=Attack", "KEY_X="})
    {
        const auto loaded = parseKeyBindings(text);
        CHECK_FALSE(loaded.error.empty());
        checkBindings(loaded.bindings, defaultKeyBindings());
    }
    std::string error;
    const auto text = serializeKeyBindings(defaultKeyBindings(), error);
    REQUIRE(text.has_value());
    const auto loaded = parseKeyBindings(*text);
    CHECK(loaded.error.empty());
    checkBindings(loaded.bindings, defaultKeyBindings());
}
