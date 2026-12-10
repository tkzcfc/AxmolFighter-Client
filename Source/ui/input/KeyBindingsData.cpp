#include "ui/input/KeyBindingsData.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace gameui
{
namespace
{
using mugen::sim::DirectionKey;
using mugen::sim::InputKey;

// 与引擎适配层共用规范名列表，避免读取与运行时接受的物理键不一致。
constexpr std::string_view kPhysicalKeyNames[] = {
#define KEY_NAME(name) #name,
#include "ui/input/KeyNames.inc"
#undef KEY_NAME
};

// 只允许方向或单个逻辑键，不接受 None、Any 等组合位集。
const std::pair<std::string_view, BoundInput> kInputNames[] = {
    {"Left", {true, DirectionKey::Left, InputKey::None}},
    {"Right", {true, DirectionKey::Right, InputKey::None}},
    {"Up", {true, DirectionKey::Up, InputKey::None}},
    {"Down", {true, DirectionKey::Down, InputKey::None}},
    {"Attack", {false, DirectionKey::Left, InputKey::Attack}},
    {"Jump", {false, DirectionKey::Left, InputKey::Jump}},
    {"Skill", {false, DirectionKey::Left, InputKey::Skill}},
    {"Dodge", {false, DirectionKey::Left, InputKey::Dodge}},
    {"Crazy", {false, DirectionKey::Left, InputKey::Crazy}},
    {"Awaken", {false, DirectionKey::Left, InputKey::Awaken}},
    {"Hotbar1", {false, DirectionKey::Left, InputKey::Hotbar1}},
    {"Hotbar2", {false, DirectionKey::Left, InputKey::Hotbar2}},
    {"Hotbar3", {false, DirectionKey::Left, InputKey::Hotbar3}},
    {"Hotbar4", {false, DirectionKey::Left, InputKey::Hotbar4}},
    {"Hotbar5", {false, DirectionKey::Left, InputKey::Hotbar5}},
    {"Hotbar6", {false, DirectionKey::Left, InputKey::Hotbar6}},
    {"Hotbar7", {false, DirectionKey::Left, InputKey::Hotbar7}},
    {"Hotbar8", {false, DirectionKey::Left, InputKey::Hotbar8}},
    {"Hotbar9", {false, DirectionKey::Left, InputKey::Hotbar9}},
    {"Hotbar10", {false, DirectionKey::Left, InputKey::Hotbar10}},
    {"Hotbar11", {false, DirectionKey::Left, InputKey::Hotbar11}},
    {"Hotbar12", {false, DirectionKey::Left, InputKey::Hotbar12}},
    {"Artifact1", {false, DirectionKey::Left, InputKey::Artifact1}},
    {"Artifact2", {false, DirectionKey::Left, InputKey::Artifact2}},
};

// 只比较当前生效的分支，未使用字段不影响键位含义。
std::string_view inputName(const BoundInput& input)
{
    for (const auto& [name, candidate] : kInputNames)
        if (input.isDirection == candidate.isDirection &&
            (input.isDirection ? input.direction == candidate.direction : input.key == candidate.key))
            return name;
    return {};
}
}  // namespace

NamedKeyBindings defaultKeyBindings()
{
    return {
        {"KEY_LEFT_ARROW", {true, DirectionKey::Left, InputKey::None}},
        {"KEY_RIGHT_ARROW", {true, DirectionKey::Right, InputKey::None}},
        {"KEY_UP_ARROW", {true, DirectionKey::Up, InputKey::None}},
        {"KEY_DOWN_ARROW", {true, DirectionKey::Down, InputKey::None}},
        {"KEY_X", {false, DirectionKey::Left, InputKey::Attack}},
        {"KEY_C", {false, DirectionKey::Left, InputKey::Jump}},
        {"KEY_SPACE", {false, DirectionKey::Left, InputKey::Skill}},
        {"KEY_Z", {false, DirectionKey::Left, InputKey::Dodge}},
        {"KEY_V", {false, DirectionKey::Left, InputKey::Crazy}},
        {"KEY_B", {false, DirectionKey::Left, InputKey::Awaken}},
        {"KEY_A", {false, DirectionKey::Left, InputKey::Hotbar1}},
        {"KEY_S", {false, DirectionKey::Left, InputKey::Hotbar2}},
        {"KEY_D", {false, DirectionKey::Left, InputKey::Hotbar3}},
        {"KEY_F", {false, DirectionKey::Left, InputKey::Hotbar4}},
        {"KEY_G", {false, DirectionKey::Left, InputKey::Hotbar5}},
        {"KEY_H", {false, DirectionKey::Left, InputKey::Hotbar6}},
        {"KEY_Q", {false, DirectionKey::Left, InputKey::Hotbar7}},
        {"KEY_W", {false, DirectionKey::Left, InputKey::Hotbar8}},
        {"KEY_E", {false, DirectionKey::Left, InputKey::Hotbar9}},
        {"KEY_R", {false, DirectionKey::Left, InputKey::Hotbar10}},
        {"KEY_T", {false, DirectionKey::Left, InputKey::Hotbar11}},
        {"KEY_Y", {false, DirectionKey::Left, InputKey::Hotbar12}},
        {"KEY_N", {false, DirectionKey::Left, InputKey::Artifact1}},
        {"KEY_M", {false, DirectionKey::Left, InputKey::Artifact2}},
    };
}

bool validateKeyBindings(const NamedKeyBindings& bindings, std::string& error)
{
    error.clear();
    if (bindings.empty())
    {
        error = "Binding set is empty";
        return false;
    }
    bool hasLeft   = false;
    bool hasRight  = false;
    bool hasUp     = false;
    bool hasDown   = false;
    bool hasAttack = false;
    bool hasSkill  = false;
    for (const auto& [name, input] : bindings)
    {
        if (std::find(std::begin(kPhysicalKeyNames), std::end(kPhysicalKeyNames), name) == std::end(kPhysicalKeyNames))
        {
            error = "Unknown physical key: " + name;
            return false;
        }
        if (inputName(input).empty())
        {
            error = "Unknown logical input for physical key: " + name;
            return false;
        }
        if (input.isDirection)
        {
            switch (input.direction)
            {
            case DirectionKey::Left:
                hasLeft = true;
                break;
            case DirectionKey::Right:
                hasRight = true;
                break;
            case DirectionKey::Up:
                hasUp = true;
                break;
            case DirectionKey::Down:
                hasDown = true;
                break;
            }
        }
        else if (input.key == InputKey::Attack)
            hasAttack = true;
        else if (input.key == InputKey::Skill)
            hasSkill = true;
    }
    std::string missing;
    const auto appendMissing = [&](const char* name, bool present) {
        if (present)
            return;
        if (!missing.empty())
            missing += ", ";
        missing += name;
    };
    appendMissing("Left", hasLeft);
    appendMissing("Right", hasRight);
    appendMissing("Up", hasUp);
    appendMissing("Down", hasDown);
    appendMissing("Attack", hasAttack);
    appendMissing("Skill", hasSkill);
    if (!missing.empty())
    {
        error = "Missing required binding: " + missing;
        return false;
    }
    return true;
}

std::optional<std::string> serializeKeyBindings(const NamedKeyBindings& bindings, std::string& error)
{
    if (!validateKeyBindings(bindings, error))
        return std::nullopt;
    std::string text;
    for (const auto& [name, input] : bindings)
    {
        text += name;
        text += '=';
        text += inputName(input);
        text += '\n';
    }
    return text;
}

KeyBindingsLoadResult parseKeyBindings(std::string_view text)
{
    NamedKeyBindings bindings;
    // 显式重置整套数据，绝不保留错误行之前已读入的部分。
    const auto reject = [](std::string error) { return KeyBindingsLoadResult{defaultKeyBindings(), std::move(error)}; };
    while (!text.empty())
    {
        const auto end   = text.find('\n');
        const auto line  = text.substr(0, end);
        const auto equal = line.find('=');
        if (equal == std::string_view::npos)
            return reject("Invalid binding entry: expected KEY_NAME=InputName");
        const auto name  = line.substr(0, equal);
        const auto value = line.substr(equal + 1);
        const auto input = std::find_if(std::begin(kInputNames), std::end(kInputNames),
                                       [value](const auto& entry) { return entry.first == value; });
        if (input == std::end(kInputNames))
            return reject("Unknown logical input: " + std::string(value));
        if (!bindings.emplace(std::string(name), input->second).second)
            return reject("Duplicate physical key: " + std::string(name));
        if (end == std::string_view::npos)
            break;
        text.remove_prefix(end + 1);
    }
    std::string error;
    if (!validateKeyBindings(bindings, error))
        return reject(std::move(error));
    return {std::move(bindings), {}};
}
}  // namespace gameui
