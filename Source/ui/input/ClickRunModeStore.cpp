#include "ui/input/ClickRunModeStore.h"

#include "axmol.h"

namespace gameui
{
namespace
{
// 仅用于探测缺键；不是合法存储文本，读取路径不会写回。
constexpr std::string_view kAbsentSentinel = "\x1F" "clickRunMode.absent";
}  // namespace

std::optional<mugen::sim::ClickRunMode> loadClickRunModeForCharacter(int64_t characterId)
{
    std::string error;
    const auto key = clickRunModeStorageKey(characterId, error);
    if (!key)
    {
        AXLOGE("ClickRunModeStore: cannot load: {}", error);
        return std::nullopt;
    }
    auto* storage = ax::UserDefault::getInstance();
    const auto text = storage->getStringForKey(key->c_str(), kAbsentSentinel);
    if (text.data() == kAbsentSentinel.data())
        return mugen::sim::ClickRunMode::Run;
    const auto mode = decodeClickRunModeText(text, error);
    if (!mode)
        AXLOGE("ClickRunModeStore: rejected stored click run mode for {}: {}", characterId, error);
    return mode;
}

bool saveClickRunModeForCharacter(int64_t characterId, mugen::sim::ClickRunMode mode)
{
    std::string error;
    const auto key = clickRunModeStorageKey(characterId, error);
    if (!key)
    {
        AXLOGE("ClickRunModeStore: cannot save: {}", error);
        return false;
    }
    const auto text = encodeClickRunMode(mode, error);
    if (!text)
    {
        AXLOGE("ClickRunModeStore: cannot save click run mode: {}", error);
        return false;
    }
    auto* storage = ax::UserDefault::getInstance();
    storage->setStringForKey(key->c_str(), *text);
    storage->flush();
    return true;
}
}  // namespace gameui
