#include "ui/input/ArtifactLoadoutStore.h"

#include "axmol.h"

namespace gameui
{
namespace
{
// 仅用于探测缺键；不是合法存储文本，读取路径不会写回。
constexpr std::string_view kAbsentSentinel = "\x1F" "artifactSlots.absent";
}  // namespace

std::optional<std::vector<mugen::sim::ArtifactSlotSetup>> loadArtifactSlotsForCharacter(int64_t characterId)
{
    std::string error;
    const auto key = artifactSlotsStorageKey(characterId, error);
    if (!key)
    {
        AXLOGE("ArtifactLoadoutStore: cannot load: {}", error);
        return std::nullopt;
    }
    auto* storage = ax::UserDefault::getInstance();
    const auto text = storage->getStringForKey(key->c_str(), kAbsentSentinel);
    if (text.data() == kAbsentSentinel.data())
        return std::vector<mugen::sim::ArtifactSlotSetup>{};
    const auto slots = decodeArtifactSlotsText(text, error);
    if (!slots)
        AXLOGE("ArtifactLoadoutStore: rejected stored artifact slots for {}: {}", characterId, error);
    return slots;
}

bool saveArtifactSlotsForCharacter(int64_t characterId, const std::vector<mugen::sim::ArtifactSlotSetup>& slots)
{
    std::string error;
    const auto key = artifactSlotsStorageKey(characterId, error);
    if (!key)
    {
        AXLOGE("ArtifactLoadoutStore: cannot save: {}", error);
        return false;
    }
    const auto text = encodeArtifactSlots(slots, error);
    if (!text)
    {
        AXLOGE("ArtifactLoadoutStore: cannot save artifact slots: {}", error);
        return false;
    }
    auto* storage = ax::UserDefault::getInstance();
    storage->setStringForKey(key->c_str(), *text);
    storage->flush();
    return true;
}
}  // namespace gameui
