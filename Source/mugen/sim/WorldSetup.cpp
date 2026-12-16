#include "mugen/sim/WorldSetup.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/sim/input/ArtifactLoadoutRules.h"
#include <algorithm>

namespace mugen::sim
{
namespace
{
// 非空槽必须能从武装和职业查到对应星级、技能及引用的 Buff。PvP 与城镇只允许空槽。
bool validateArtifactSlots(bool rejectOccupied, const PlayerSetup& player, std::string& error)
{
    const auto creationClass = character_class::fromRoleId(player.roleId).value_or(CharacterClass::kUnknown);
    if (!artifact::rules::validateSlots(creationClass, player.professionId, player.artifactSlots, error))
    {
        error = "Player slot " + std::to_string(player.slot) + ": " + error;
        return false;
    }
    if (rejectOccupied && std::any_of(player.artifactSlots.begin(), player.artifactSlots.end(),
                                    [](const ArtifactSlotSetup& slot) { return slot.armamentId != 0; }))
    {
        error = "Player slot " + std::to_string(player.slot) +
                 " cannot use artifact slots outside local PvE battle";
        return false;
    }
    return true;
}
}  // namespace

// 仅从所选副本沿 Copy → Stage → 初始 Room 校验，不由房间反查副本。
bool validateWorldSetup(const WorldSetup& setup, std::string& error)
{
    error.clear();
    if (setup.mode != WorldMode::Battle && setup.mode != WorldMode::Town)
    {
        error = "Invalid world mode";
        return false;
    }
    if (setup.roomId < 0 || setup.copyId < 0)
    {
        error = "World setup has a negative room or copy id";
        return false;
    }
    for (const auto& player : setup.players)
    {
        const auto clickRunMode = static_cast<uint8_t>(player.clickRunMode);
        if (clickRunMode != static_cast<uint8_t>(ClickRunMode::Run) &&
            clickRunMode != static_cast<uint8_t>(ClickRunMode::WalkThenRun))
        {
            error = "Invalid click run mode";
            return false;
        }
        if (!validateArtifactSlots(setup.pvp || setup.mode == WorldMode::Town, player, error))
            return false;
    }
    const auto& config = conf::Config::instance();
    if (setup.mode == WorldMode::Town)
    {
        if (setup.copyId != 0)
        {
            error = "Town world cannot select a PvE copy";
            return false;
        }
        if (setup.roomId > 0 && !config.find<conf::TownConfig>(setup.roomId))
        {
            error = "Town config not found: " + std::to_string(setup.roomId);
            return false;
        }
        return true;
    }
    if (setup.roomId > 0 && !config.find<conf::RoomConfig>(setup.roomId))
    {
        error = "Room config not found: " + std::to_string(setup.roomId);
        return false;
    }
    if (setup.copyId == 0)
        return true;
    const auto* copy = config.find<conf::CopyConfig>(setup.copyId);
    if (!copy)
    {
        error = "Copy config not found: " + std::to_string(setup.copyId);
        return false;
    }
    const auto* stage = config.find<conf::StageConfig>(copy->stageId);
    if (!stage)
    {
        error = "Copy " + std::to_string(setup.copyId) + " references an unknown stage";
        return false;
    }
    if (setup.roomId == 0 || stage->roomId != setup.roomId)
    {
        error = "Selected copy does not match the starting room";
        return false;
    }
    return true;
}

// 槽位号与出生顺序无关，不能用槽位号直接下标访问。
const PlayerSetup* findPlayerSetup(const WorldSetup& setup, uint32_t slot)
{
    for (const auto& player : setup.players)
    {
        if (player.slot == slot)
            return &player;
    }
    return nullptr;
}
}  // namespace mugen::sim
