#include "ui/input/ArtifactLoadoutData.h"

namespace gameui
{
namespace
{
// 与 validateWorldSetup 相同的神器槽形状边界；此处按冻结契约本地复刻，
// 不包含 WorldSetup.cpp，配置行存在性仍归 validateWorldSetup。
inline constexpr size_t kMaxArtifactSlots = 2;
inline constexpr int64_t kOccupationMin = 1;
inline constexpr int64_t kOccupationMax = 4;
inline constexpr int64_t kStarMin = 1;
inline constexpr int64_t kStarMax = 25;
// 武装标识受 int32 字段宽度约束，超出即形状非法。
inline constexpr int64_t kArmamentIdMax = 2147483647;
// 十进制解析的饱和上限；溢出值必然落在任何合法区间之外，由形状校验拒绝。
inline constexpr int64_t kFieldSaturation = 4000000000LL;

// 槽位形状：空槽三元组全 0；占用槽武装为正、职业 1..4、星级 1..25。
bool slotShapeValid(int64_t armamentId, int64_t occupation, int64_t star)
{
    if (armamentId == 0)
        return occupation == 0 && star == 0;
    return armamentId > 0 && armamentId <= kArmamentIdMax && occupation >= kOccupationMin &&
           occupation <= kOccupationMax && star >= kStarMin && star <= kStarMax;
}

// 解析单个十进制字段：任何符号前缀（含 "-0"）都是非法规范文本——所有字段均不为负，
// 空槽即 0:0:0；其余要求纯数字、无前导零（单独 "0" 合法）。
// 溢出时饱和到 kFieldSaturation，由形状校验统一拒绝。
std::optional<int64_t> parseDecimalField(std::string_view field)
{
    if (field.empty())
        return std::nullopt;
    if (field[0] == '-' || field[0] == '+')
        return std::nullopt;
    // "0" 合法，"00"/"01" 等前导零非法。
    if (field[0] == '0' && field.size() > 1)
        return std::nullopt;
    int64_t value = 0;
    for (size_t cursor = 0; cursor < field.size(); ++cursor)
    {
        const char digit = field[cursor];
        if (digit < '0' || digit > '9')
            return std::nullopt;
        if (value < kFieldSaturation)
            value = value * 10 + (digit - '0');
    }
    return value;
}

// 解析单个槽位文本：恰为冒号分隔的三个字段，形状必须合法。
std::optional<mugen::sim::ArtifactSlotSetup> parseSlotText(std::string_view slotText)
{
    const size_t firstColon = slotText.find(':');
    if (firstColon == std::string_view::npos)
        return std::nullopt;
    const size_t secondColon = slotText.find(':', firstColon + 1);
    if (secondColon == std::string_view::npos)
        return std::nullopt;
    if (slotText.find(':', secondColon + 1) != std::string_view::npos)
        return std::nullopt;
    const auto armamentId = parseDecimalField(slotText.substr(0, firstColon));
    const auto occupation = parseDecimalField(slotText.substr(firstColon + 1, secondColon - firstColon - 1));
    const auto star = parseDecimalField(slotText.substr(secondColon + 1));
    if (!armamentId || !occupation || !star)
        return std::nullopt;
    if (!slotShapeValid(*armamentId, *occupation, *star))
        return std::nullopt;
    mugen::sim::ArtifactSlotSetup slot;
    slot.armamentId = static_cast<int32_t>(*armamentId);
    slot.occupation = static_cast<int32_t>(*occupation);
    slot.star = static_cast<int32_t>(*star);
    return slot;
}
}  // namespace

std::optional<std::string> artifactSlotsStorageKey(int64_t characterId, std::string& error)
{
    if (characterId <= 0)
    {
        error = "Artifact slots character ID must be positive";
        return std::nullopt;
    }
    error.clear();
    return "input.artifactSlots." + std::to_string(characterId);
}

std::optional<std::vector<mugen::sim::ArtifactSlotSetup>> decodeArtifactSlotsText(std::string_view text,
                                                                                 std::string& error)
{
    error.clear();
    if (text.empty())
        return std::vector<mugen::sim::ArtifactSlotSetup>{};
    // 逗号分隔槽位；任何空片段（尾逗号、连续逗号）都按非法文本拒绝。
    std::vector<std::string_view> slotTexts;
    size_t begin = 0;
    for (size_t i = 0; i <= text.size(); ++i)
    {
        if (i == text.size() || text[i] == ',')
        {
            slotTexts.push_back(text.substr(begin, i - begin));
            begin = i + 1;
        }
    }
    // 先逐槽解析，空片段或形状非法立即按非法文本拒绝；
    // 仅当所有槽位本身合法而数量超过两个时才报数量错误。
    std::vector<mugen::sim::ArtifactSlotSetup> slots;
    for (const auto slotText : slotTexts)
    {
        const auto slot = parseSlotText(slotText);
        if (!slot)
        {
            error = "Invalid artifact slots storage text";
            return std::nullopt;
        }
        slots.push_back(*slot);
    }
    if (slots.size() > kMaxArtifactSlots)
    {
        error = "Artifact slots text has more than two slots";
        return std::nullopt;
    }
    // 两个占用槽不得重复职业。
    if (slots.size() == kMaxArtifactSlots)
    {
        const auto& first = slots[0];
        const auto& second = slots[1];
        if (first.armamentId != 0 && second.armamentId != 0 && first.occupation == second.occupation)
        {
            error = "Artifact slots equip two slots of the same occupation";
            return std::nullopt;
        }
    }
    return slots;
}

std::optional<std::string> encodeArtifactSlots(const std::vector<mugen::sim::ArtifactSlotSetup>& slots,
                                               std::string& error)
{
    error.clear();
    if (slots.size() > kMaxArtifactSlots)
    {
        error = "Invalid artifact slots";
        return std::nullopt;
    }
    bool occupied[kMaxArtifactSlots] = {};
    int64_t occupations[kMaxArtifactSlots] = {};
    std::string text;
    for (size_t i = 0; i < slots.size(); ++i)
    {
        const auto& slot = slots[i];
        if (!slotShapeValid(slot.armamentId, slot.occupation, slot.star))
        {
            error = "Invalid artifact slots";
            return std::nullopt;
        }
        occupied[i] = slot.armamentId != 0;
        occupations[i] = slot.occupation;
        if (i > 0)
            text += ',';
        text += std::to_string(slot.armamentId);
        text += ':';
        text += std::to_string(slot.occupation);
        text += ':';
        text += std::to_string(slot.star);
    }
    // 两个占用槽不得重复职业。
    if (occupied[0] && occupied[1] && occupations[0] == occupations[1])
    {
        error = "Invalid artifact slots";
        return std::nullopt;
    }
    return text;
}
}  // namespace gameui
