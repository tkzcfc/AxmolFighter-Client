#include "mugen/sim/WorldSetup.h"
#include "mugen/conf/ReflectedConfig.h"

namespace mugen::sim
{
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
}  // namespace mugen::sim
