#include "mugen/sim/WorldSetup.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/BuffDef.h"

namespace mugen::sim
{
namespace
{
// 神器活动槽的固定上限（槽位 1、2）。
inline constexpr size_t kMaxArtifactSlots = 2;
// 神器职业槽位与星级的合法区间。
inline constexpr int32_t kArtifactOccupationMin = 1;
inline constexpr int32_t kArtifactOccupationMax = 4;
inline constexpr int32_t kArtifactStarMin = 1;
inline constexpr int32_t kArtifactStarMax = 25;

// 校验单个玩家的神器槽位：形状、作者星级行、技能元数据与作者 buff 引用。
// rejectOccupied 表示该模式只允许空槽（PVP 与城镇不开放神器）。
bool validateArtifactSlots(bool rejectOccupied, const PlayerSetup& player, std::string& error)
{
    if (player.artifactSlots.size() > kMaxArtifactSlots)
    {
        error = "Player slot " + std::to_string(player.slot) + " has more than two artifact slots";
        return false;
    }
    bool occupied[kMaxArtifactSlots] = {};
    int32_t occupations[kMaxArtifactSlots] = {};
    const auto& config = conf::Config::instance();
    for (size_t i = 0; i < player.artifactSlots.size(); ++i)
    {
        const auto& slot = player.artifactSlots[i];
        const std::string where = "Player slot " + std::to_string(player.slot) + " artifact slot " +
                                  std::to_string(i + 1);
        if (slot.armamentId == 0)
        {
            if (slot.occupation != 0 || slot.star != 0)
            {
                error = where + " is empty but has a nonzero occupation or star";
                return false;
            }
            continue;
        }
        if (slot.occupation < kArtifactOccupationMin || slot.occupation > kArtifactOccupationMax)
        {
            error = where + " has an invalid occupation";
            return false;
        }
        if (slot.star < kArtifactStarMin || slot.star > kArtifactStarMax)
        {
            error = where + " has an invalid star";
            return false;
        }
        if (!config.find<conf::ArmamentConfig>({slot.armamentId, slot.occupation}))
        {
            error = where + " references an unknown armament occupation row";
            return false;
        }
        // 星级行按（武装、职业、星级）联合查找；找不到即配置缺失。
        const conf::ArtifactConfig* starRow = nullptr;
        for (const auto& candidate : config.table<conf::ArtifactConfig>())
        {
            if (candidate.armamentId == slot.armamentId && candidate.occupation == slot.occupation &&
                candidate.star == slot.star)
            {
                starRow = &candidate;
                break;
            }
        }
        if (!starRow)
        {
            error = where + " has no authored artifact star row";
            return false;
        }
        if (!starRow->skillIdPresent || starRow->skillId <= 0)
        {
            error = where + " has no positive item-artifact-skill id";
            return false;
        }
        if (!starRow->skill.metadataFound)
        {
            error = where + " skill metadata row is missing";
            return false;
        }
        for (const int64_t buffId : starRow->skill.buffIds)
        {
            if (buffId > 0 && !config.find<conf::battle::BuffDef>(static_cast<int32_t>(buffId)))
            {
                error = where + " references an unknown artifact buff " + std::to_string(buffId);
                return false;
            }
        }
        occupied[i]    = true;
        occupations[i] = slot.occupation;
    }
    // 两个占用槽不得重复职业。
    if (occupied[0] && occupied[1] && occupations[0] == occupations[1])
    {
        error = "Player slot " + std::to_string(player.slot) + " equips two artifact slots of the same occupation";
        return false;
    }
    if (rejectOccupied && (occupied[0] || occupied[1]))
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

// 按槽位线性查找；无匹配返回空，不回退默认走跑。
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
