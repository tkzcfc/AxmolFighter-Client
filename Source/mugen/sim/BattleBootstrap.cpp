#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/World.h"
#include "mugen/sim/role/RoleSpawn.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/GameDef.h"
#include "mugen/core/MacroDefinition.h"

namespace mugen::sim
{
// 按统一流程创建战斗世界；失败时恢复默认未初始化状态并返回空向量。
std::vector<Entity> bootstrapBattle(World& world, const WorldSetup& setup)
{
    const bool battleMode = setup.mode == WorldMode::Battle;
    if (!battleMode)
    {
        MG_LOG_E("Battle bootstrap requires Battle mode");
        world = World{};
        MG_ASSERT(battleMode && "Battle bootstrap requires Battle mode");
        return {};
    }
    const auto* room = conf::Config::instance().find<conf::RoomConfig>(setup.roomId);
    if (!room)
    {
        MG_LOG_E("Room config not found: {}", setup.roomId);
        world = World{};
        return {};
    }
    if (!world.init(setup))
    {
        world = World{};
        return {};
    }

    // 按配置顺序排入玩家，全部实体化后才能按玩家槽位查询入场位置。
    for (const auto& playerSetup : setup.players)
    {
        if (playerSetup.camp == static_cast<int32_t>(EntityCamp::Neutral))
        {
            MG_LOG_E("Player slot {} cannot use the neutral camp", playerSetup.slot);
            world = World{};
            MG_ASSERT(false && "Player camp must not be neutral");
            return {};
        }
        const auto* roleDef = conf::Config::instance().find<conf::battle::RoleDef>(playerSetup.roleId);
        if (!roleDef)
        {
            MG_LOG_E("Player slot {} uses unknown role {}", playerSetup.slot, playerSetup.roleId);
            world = World{};
            MG_ASSERT(roleDef != nullptr && "Player role config not found");
            return {};
        }
        if (const auto error = loadout::validate(playerSetup); error != loadout::LoadoutError::Ok)
        {
            MG_LOG_E("Player slot {} has an invalid loadout: {}", playerSetup.slot, loadout::toString(error));
            world = World{};
            MG_ASSERT(false && "Player loadout is invalid");
            return {};
        }
        if (static_cast<EntityRoleType>(roleDef->roleType) == EntityRoleType::kHero &&
            !role::rules::heroLevelSupported(*roleDef, playerSetup.level))
        {
            MG_LOG_E("Player slot {} level {} has no attribute row for role {}", playerSetup.slot, playerSetup.level,
                     playerSetup.roleId);
            world = World{};
            MG_ASSERT(false && "Player level has no attribute row");
            return {};
        }
        RoleSpawnParams params;
        params.roleId       = playerSetup.roleId;
        params.level        = playerSetup.level;
        params.aiDifficulty = playerSetup.aiDifficulty;
        params.playerSlot   = playerSetup.slot;
        params.isAi         = playerSetup.isAi;
        if (playerSetup.camp != 0)
            params.camp = playerSetup.camp;
        role::rules::spawnRole(world, params);
    }
    life::rules::spawnFlush(world, SpawnStage::Room);

    // 首次进入在修改房间状态前完成准入，随后直接提交同一份放置结果。
    std::vector<room::rules::PlayerRoomSpawn> spawns;
    if (!setup.pvp)
    {
        std::string error;
        if (!room::rules::queryPvePlayerSpawns(world, *room, spawns, error))
        {
            MG_LOG_E("Invalid player entry for room {}: {}", room->id, error);
            world = World{};
            return {};
        }
    }

    // PvP 只缩放基础生命，再计入扩展属性。出生时当前生命和变化前基准都取新上限。
    if (setup.pvp)
    {
        for (const auto& [slot, hero] : world.ecs().singleton<PlayerSlots>().entities)
        {
            (void)slot;
            auto& stats    = world.ecs().get<StatsComponent>(hero);
            stats.base[static_cast<size_t>(StatId::Hp)] *= setup.pvpHpScale;
            auto& health   = world.ecs().get<HealthComponent>(hero);
            health.maxHp   = stats.maxHp();
            health.hp      = health.maxHp;
            health.prevHp  = health.maxHp;
        }
    }

    room::rules::enter(world, *room, spawns);
    life::rules::spawnFlush(world, SpawnStage::Room);

    // PlayerSlots 按槽位号升序返回，可能与配置中的出生顺序不同。
    std::vector<Entity> heroes;
    for (const auto& [slot, entity] : world.ecs().singleton<PlayerSlots>().entities)
        heroes.push_back(entity);
    if (heroes.empty())
        world = World{};
    return heroes;
}
}  // namespace mugen::sim
