#include "ui/input/ClickRunModeData.h"

namespace gameui
{
std::optional<std::string> clickRunModeStorageKey(int64_t characterId, std::string& error)
{
    if (characterId <= 0)
    {
        error = "Click run mode character ID must be positive";
        return std::nullopt;
    }
    error.clear();
    return "input.clickRunMode." + std::to_string(characterId);
}

std::optional<mugen::sim::ClickRunMode> decodeClickRunModeText(std::string_view text, std::string& error)
{
    if (text == "0" || text == "2")
    {
        error.clear();
        return mugen::sim::ClickRunMode::Run;
    }
    if (text == "1")
    {
        error.clear();
        return mugen::sim::ClickRunMode::WalkThenRun;
    }
    error = "Invalid click run mode storage text";
    return std::nullopt;
}

std::optional<std::string> encodeClickRunMode(mugen::sim::ClickRunMode mode, std::string& error)
{
    const auto code = static_cast<uint8_t>(mode);
    if (code == static_cast<uint8_t>(mugen::sim::ClickRunMode::Run))
    {
        error.clear();
        return std::string{"0"};
    }
    if (code == static_cast<uint8_t>(mugen::sim::ClickRunMode::WalkThenRun))
    {
        error.clear();
        return std::string{"1"};
    }
    error = "Invalid click run mode";
    return std::nullopt;
}
}  // namespace gameui
