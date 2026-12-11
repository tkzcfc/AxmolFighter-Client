// [10.1] RoomDirectorSystem
// 读：`DeathEvent`、`RoomRequest`、`RoomState`、`CopyRunState`、`PlayerSlots`、玩家出生配置、角色身份与生死状态
// 写：`RoomState`、房间规则拥有的副本事实、`SlowMotion`(KO 慢放)、复活、怪物清场
// 消费：`RoomRequest`
// 产生：`RoomEvent`、`SpawnRequest`(波次)、`CueEvent`(FightTip)、`RoomEvent`(RoomEntered/PvpEnded)
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/role/RoleState.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/GameDef.h"
#include "mugen/conf/battle/BossWarningDef.h"
#include <algorithm>
#include <map>

namespace mugen::sim
{
namespace
{
// 读取配置数组中可省略的尾项。
int32_t at(const std::vector<int32_t>& values, size_t index, int32_t fallback)
{
    return index < values.size() ? values[index] : fallback;
}
// PvP 本地阵营仍由首个槽位决定；仅 PvP 结算依赖此入口。
Entity pvpLead(World& world)
{
    const auto& slots = world.ecs().singleton<PlayerSlots>().entities;
    return slots.empty() ? Entity{} : slots.begin()->second;
}
// 已完成死亡演出的队员可使用共用副本复活预算。
bool partyReviveReady(const World& world)
{
    for (const auto& [slot, entity] : world.ecs().singleton<PlayerSlots>().entities)
    {
        (void)slot;
        if (!room::rules::isPartyMember(world, entity))
            continue;
        const auto& state = world.ecs().get<RoleStateComponent>(entity);
        if (state.state == RoleStateId::Death && state.deathCompleted && !state.reviveRequested &&
            health::rules::isDead(world.ecs().get<HealthComponent>(entity)))
            return true;
    }
    return false;
}
// 自动拾取按槽位升序选择首个存活队员，与物品创建顺序共同保证确定性。
Entity livingPartyCollector(const World& world)
{
    for (const auto& [slot, entity] : world.ecs().singleton<PlayerSlots>().entities)
    {
        (void)slot;
        if (!room::rules::isPartyMember(world, entity) || world.ecs().has<InactiveComponent>(entity) ||
            world.ecs().has<DespawningComponent>(entity))
            continue;
        const auto& state = world.ecs().get<RoleStateComponent>(entity);
        const auto& health = world.ecs().get<HealthComponent>(entity);
        if (state.state != RoleStateId::Death && !state.deathRequested && !health::rules::isDead(health))
            return entity;
    }
    return {};
}
// PvE 敌对关系以任一队员的敌对阵营掩码为准。
bool isPartyEnemy(World& world, const IdentityComponent& identity)
{
    bool enemy = false;
    for (const auto& [slot, entity] : world.ecs().singleton<PlayerSlots>().entities)
    {
        (void)slot;
        if (room::rules::isPartyMember(world, entity) &&
            hasAny(world.ecs().get<IdentityComponent>(entity).hostileMask, identity.camp))
            enemy = true;
    }
    return enemy;
}
// 从本帧输入中取出由 InputSystem 标记的故事命令，故事标识不复制进 RoomRequest。
template <class Command>
const Command* storyCommand(const World& world, const RoomRequest& request, RoomRequestKind kind)
{
    if (request.kind != kind || request.param < 0)
        return nullptr;
    const size_t index = static_cast<size_t>(request.param);
    const auto& commands = world.input().systemCommands;
    if (index >= commands.size())
        return nullptr;
    return std::get_if<Command>(&commands[index]);
}
// 故事仅能在现有 Check -> pending 过渡前接管房间；这保留可恢复的原队列。
bool beginStory(World& world, RoomState& room, const std::vector<RoomRequest>& requests)
{
    if (world.setup().mode != WorldMode::Battle || world.setup().pvp || room.pvp ||
        room.state != mugen::RoomState::Check || room.pending.empty())
        return false;
    for (const RoomRequest& request : requests)
    {
        const auto* command = storyCommand<StoryBeginCommand>(world, request, RoomRequestKind::StoryBegin);
        if (!command || command->storyId <= 0)
            continue;
        room.state = mugen::RoomState::StoryDoing;
        world.ecs().singleton<EventQueue<RoomEvent>>().push(
            RoomEvent{RoomEventKind::StateChanged, static_cast<int32_t>(room.state), 0, {}});
        return true;
    }
    return false;
}
// 继续剧情只恢复 Check，pending 与 recorded 保持原样等待下一次状态切换。
bool resumeStory(World& world, RoomState& room, const std::vector<RoomRequest>& requests)
{
    if (world.setup().mode != WorldMode::Battle || world.setup().pvp || room.pvp ||
        room.state != mugen::RoomState::StoryDoing)
        return false;
    for (const RoomRequest& request : requests)
    {
        if (request.kind != RoomRequestKind::StoryResume)
            continue;
        room.state = mugen::RoomState::Check;
        world.ecs().singleton<EventQueue<RoomEvent>>().push(
            RoomEvent{RoomEventKind::StateChanged, static_cast<int32_t>(room.state), 0, {}});
        return true;
    }
    return false;
}
// PvE 敌人针对整个队伍判定，PvP 保留首槽位视角。
bool isEnemy(World& world, const IdentityComponent& identity)
{
    if (!world.ecs().singleton<RoomState>().pvp)
        return isPartyEnemy(world, identity);
    const Entity own = pvpLead(world);
    return own.value != 0 && hasAny(world.ecs().get<IdentityComponent>(own).hostileMask, identity.camp);
}
// 房间是否还有需要清场的敌人（怪物 / 精英 / Boss / 矿石，移植旧实现 checkWipeOutEnemys）。
bool enemiesAlive(World& world)
{
    bool alive = false;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
            return;
        const EntityRoleType type = identity.roleType;
        if (isEnemy(world, identity) &&
            ((type >= EntityRoleType::kMonster && type <= EntityRoleType::kBoss) ||
             (type >= EntityRoleType::kCopperOre && type <= EntityRoleType::kGoldOre)))
            alive = true;
    });
    return alive;
}
// 守护目标按己方阵营组和当前生死事实判定，不要求房间曾经存在目标。
bool alliedAthenaAlive(World& world)
{
    const auto& slots = world.ecs().singleton<PlayerSlots>().entities;
    if (std::none_of(slots.begin(), slots.end(), [&](const auto& slot) {
            return room::rules::isPartyMember(world, slot.second);
        }))
        return false;
    bool alive = false;
    world.ecs().each<IdentityComponent, RoleStateComponent, HealthComponent>(
        [&](Entity entity, const IdentityComponent& identity, const RoleStateComponent& state,
            const HealthComponent& health) {
            if (identity.roleType == EntityRoleType::kAthena &&
                hasAny(identity.camp, EntityCamp::Our | EntityCamp::OurFriend) &&
                !world.ecs().has<DespawningComponent>(entity) && !world.ecs().has<InactiveComponent>(entity) &&
                state.state != RoleStateId::Death && !state.deathRequested && !health.dead)
                alive = true;
        });
    return alive;
}
// FinalBoss 结算时按实体创建顺序自动准入可拾取物品，不执行物理奖励分支。
void autoPickGoods(World& world)
{
    const Entity collector = livingPartyCollector(world);
    if (collector.value == 0)
        return;
    world.ecs().each<IdentityComponent, GoodsStateComponent>(
        [&](Entity entity, const IdentityComponent& identity, GoodsStateComponent& state) {
            if (identity.kind != SpawnKind::Goods ||
                (state.phase != GoodsPhase::Idle && state.phase != GoodsPhase::Spurt) ||
                world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
                return;
            const auto& row = conf::Config::instance().get<conf::GoodsConfig>(state.configId);
            room::rules::acceptGoodsCollect(world, entity, collector, row, room::rules::GoodsCollectMode::Automatic);
        });
}
// 状态在排队时即被记录，胜负准入不能等待状态入口才生效。
bool recorded(const RoomState& room, mugen::RoomState state)
{
    return std::find(room.recorded.begin(), room.recorded.end(), state) != room.recorded.end();
}
// 去重地排队进入状态，每次切换等待 30 毫秒（移植旧实现 setExpectRoomState）。
void expectState(RoomState& room, mugen::RoomState state)
{
    if (std::find(room.recorded.begin(), room.recorded.end(), state) != room.recorded.end())
        return;
    room.recorded.push_back(state);
    room.pending.push_back(state);
    if (room.pending.size() == 1)
    {
        room.waitMs = Fixed::fromInt(30);
        room.state  = mugen::RoomState::Check;
    }
}

// 入口边界必须具有已验证的背景绑定与本房间 Boss 资源，不允许以默认动画放行。
bool startBossWarning(World& world, RoomState& room, int32_t bossSpineId)
{
    const auto& config = conf::Config::instance();
    const auto* binding = config.find<conf::battle::BossWarningDef>(conf::battle::kBossWarningId);
    const bool valid = binding && binding->resourceId > 0 && !binding->animation.empty() &&
                       binding->durationFrames > 0 && config.find<conf::ResSpineConfig>(binding->resourceId) &&
                       bossSpineId > 0 && config.find<conf::ResSpineConfig>(bossSpineId);
    if (!valid)
    {
        MG_LOG_E("Invalid boss warning binding for room {} and boss Spine {}", room.roomId, bossSpineId);
        MG_ASSERT(valid && "Boss warning requires a validated binding and boss Spine resource");
        return false;
    }
    room.warning.phase          = BossWarningPhase::BossBlocking;
    room.warning.startFrame     = world.frame();
    room.warning.durationFrames = static_cast<uint64_t>(binding->durationFrames);
    room.warning.resourceId     = binding->resourceId;
    room.warning.animation      = binding->animation;
    room.warning.bossSpineId     = bossSpineId;
    RoomEvent warning;
    warning.kind    = RoomEventKind::Warning;
    warning.payload = bossSpineId;
    warning.param   = 1;
    world.ecs().singleton<EventQueue<RoomEvent>>().push(warning);
    return true;
}

// 进入单个状态，只产生房间事实与本地副作用（移植旧实现 _enterState）。
void enterState(World& world, RoomState& room, mugen::RoomState state)
{
    auto& queue = world.ecs().singleton<EventQueue<RoomEvent>>();
    room.state = state;
    RoomEvent event;
    event.kind    = RoomEventKind::StateChanged;
    event.payload = static_cast<int32_t>(state);
    queue.push(event);
    switch (state)
    {
    case mugen::RoomState::Init:
        expectState(room, mugen::RoomState::Ready);
        break;
    case mugen::RoomState::Ready:
        expectState(room, mugen::RoomState::Enter);
        break;
    case mugen::RoomState::Enter:
        // 换房后遗留的移动动作在这里切回待机（对齐旧实现脑叶重入播放 stand 的时机）。
        for (const auto& [slot, entity] : world.ecs().singleton<PlayerSlots>().entities)
        {
            const auto* state = world.ecs().tryGet<RoleStateComponent>(entity);
            auto* motion      = world.ecs().tryGet<MotionStateComponent>(entity);
            if (state && motion && state->state == RoleStateId::Idle &&
                motion->motionName != role::motionName(RoleStateId::Idle))
            {
                motion->motionName     = role::motionName(RoleStateId::Idle);
                motion->timeMs         = {};
                motion->completedLoops = 0;
                motion->loop           = true;
            }
        }
        expectState(room, mugen::RoomState::ReadySpine);
        break;
    case mugen::RoomState::ReadySpine:
        if (at(room.config.isWarning, 0, 0) == 1)
        {
            RoomEvent warning;
            warning.kind    = RoomEventKind::Warning;
            warning.payload = 1;
            queue.push(warning);
        }
        if (const int32_t bossSpineId = at(room.config.isWarning, 1, 0); bossSpineId != 0)
            startBossWarning(world, room, bossSpineId);
        else
            expectState(room, mugen::RoomState::Tip);
        break;
    case mugen::RoomState::Tip:
        if (room.config.openTips != -1)
        {
            CueEvent tips;
            tips.kind = CueKind::FightTip;
            tips.id   = room.config.openTips;
            world.ecs().singleton<EventQueue<CueEvent>>().push(tips);
        }
        if (room.config.sceneName > 0)
        {
            RoomEvent entered;
            entered.kind    = RoomEventKind::RoomEntered;
            entered.payload = room.roomId;
            queue.push(entered);
        }
        expectState(room, mugen::RoomState::Process);
        break;
    case mugen::RoomState::Process:
        if (!room.pvp)
            room::rules::markRoomVisited(world, room.roomId);
        break;
    case mugen::RoomState::FightFailure:
        room.failure = true;
        {
            RoomEvent fail;
            fail.kind    = RoomEventKind::Failure;
            fail.payload = room.roomId;
            queue.push(fail);
        }
        expectState(room, mugen::RoomState::FightBalance);
        break;
    case mugen::RoomState::FightVictory:
        room.victory = true;
        if (room.roomType == mugen::EnumRoomType::FinalBoss && room.autoPickRemainingMs < Fixed{})
        {
            const auto delay = room::rules::autoPickDelay(world.setup());
            if (livingPartyCollector(world).value != 0 && delay)
                room.autoPickRemainingMs = *delay;
        }
        {
            RoomEvent win;
            win.kind    = RoomEventKind::Victory;
            win.payload = room.roomId;
            queue.push(win);
        }
        expectState(room, room.roomType == mugen::EnumRoomType::Normal ? mugen::RoomState::FightEnd
                                                                        : mugen::RoomState::FightBalance);
        break;
    case mugen::RoomState::FightBalance:
        if (room.victory || (room.pvp && room.failure))
            expectState(room, mugen::RoomState::FightFinish);
        break;
    case mugen::RoomState::FightFinish:
        expectState(room, mugen::RoomState::FightEnd);
        break;
    case mugen::RoomState::FightEnd:
        if (room.victory)
            room::rules::openPortals(world);
        expectState(room, mugen::RoomState::End);
        break;
    default:
        break;
    }
}
// 触发 KO：慢放、清场杂兵并关闭友方受击（移植旧实现 KO 分支）。
void triggerKo(World& world, RoomState& room)
{
    room.ko = true;
    world.ecs().singleton<SlowMotion>().ko.start();
    RoomEvent event;
    event.kind    = RoomEventKind::StateChanged;
    event.payload = static_cast<int32_t>(mugen::RoomState::FightKo);
    world.ecs().singleton<EventQueue<RoomEvent>>().push(event);
    world.ecs().each<IdentityComponent, HealthComponent, RoleStateComponent>(
        [&](Entity entity, const IdentityComponent& identity, HealthComponent& health, RoleStateComponent& state) {
            if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
                return;
            if (!isEnemy(world, identity))
                health.beHitEnabled = false;
            else if (identity.roleType == EntityRoleType::kMonster || identity.roleType == EntityRoleType::kElite ||
                     identity.roleType == EntityRoleType::kSummon)
            {
                health.hp   = {};
                health.dead = true;
                state.deathRequested = true;
            }
        });
}
// 推进 PVP 决斗：先判定 KO（一方阵营英雄被清空），再判定超时（按剩余生命比例）。
void updatePvp(World& world, RoomState& room)
{
    room.roleDeaths.clear();
    room.gameSeconds += world.ecs().singleton<WorldClock>().dtSec;
    if (room.failure || room.victory)
        return;
    if (room.ko)
    {
        if (!world.ecs().singleton<SlowMotion>().ko.active)
        {
            const int32_t localCamp = pvpLead(world).value != 0
                                          ? static_cast<int32_t>(world.ecs().get<IdentityComponent>(pvpLead(world)).camp)
                                          : 0;
            expectState(room, room.winnerCamp != 0 && room.winnerCamp == localCamp ? mugen::RoomState::FightVictory
                                                                                  : mugen::RoomState::FightFailure);
        }
        return;
    }
    std::map<int32_t, int32_t> living, present;
    std::map<int32_t, Fixed> hpSum, maxHpSum;
    world.ecs().each<IdentityComponent, RoleStateComponent, HealthComponent>(
        [&](Entity entity, const IdentityComponent& identity, const RoleStateComponent& state,
            const HealthComponent& health) {
            if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
                return;
            if (identity.roleType != EntityRoleType::kHero || !identity.playerSlot.has_value())
                return;
            const int32_t camp = static_cast<int32_t>(identity.camp);
            ++present[camp];
            if (state.state != RoleStateId::Death && !state.deathRequested && health.hp > Fixed{})
                ++living[camp];
            hpSum[camp] += health.hp;
            maxHpSum[camp] += health.maxHp;
        });
    std::map<int32_t, Fixed> ratios;
    for (const auto& [camp, hp] : hpSum)
        ratios[camp] = maxHpSum[camp] > Fixed{} ? hp / maxHpSum[camp] : Fixed{};
    int32_t winnerCamp   = 0;
    int32_t aliveCamps   = 0;
    bool anyEliminated   = false;
    for (const auto& [camp, count] : present)
    {
        if (living[camp] > 0)
        {
            ++aliveCamps;
            winnerCamp = camp;
        }
        else if (count > 0)
            anyEliminated = true;
    }
    if (anyEliminated && aliveCamps == 1)
    {
        room.ko         = true;
        room.winnerCamp = winnerCamp;
        world.ecs().singleton<SlowMotion>().ko.start();
        world.ecs().singleton<EventQueue<RoomEvent>>().push(
            RoomEvent{RoomEventKind::StateChanged, static_cast<int32_t>(mugen::RoomState::FightKo), 0, {}});
        world.ecs().each<IdentityComponent, HealthComponent>(
            [&](Entity entity, const IdentityComponent& identity, HealthComponent& health) {
                if (world.ecs().has<DespawningComponent>(entity))
                    return;
                if (identity.roleType == EntityRoleType::kHero)
                    health.beHitEnabled = false;
            });
        world.ecs().singleton<EventQueue<RoomEvent>>().push(
            RoomEvent{RoomEventKind::PvpEnded, winnerCamp, static_cast<int32_t>(PvpRoundEndReason::Ko), {}});
        return;
    }
    if (room.gameSeconds > room.pvpTimeLimit)
    {
        int32_t timeoutWinner = 0;
        Fixed bestRatio;
        for (const auto& [camp, ratio] : ratios)
        {
            if (present[camp] == 0)
                continue;
            if (ratio > bestRatio)
            {
                bestRatio     = ratio;
                timeoutWinner = camp;
            }
            else if (ratio == bestRatio)
                timeoutWinner = 0;
        }
        room.winnerCamp = timeoutWinner;
        world.ecs().singleton<EventQueue<RoomEvent>>().push(
            RoomEvent{RoomEventKind::PvpEnded, timeoutWinner, static_cast<int32_t>(PvpRoundEndReason::Timeout), {}});
        const int32_t localCamp = pvpLead(world).value != 0
                                      ? static_cast<int32_t>(world.ecs().get<IdentityComponent>(pvpLead(world)).camp)
                                      : 0;
        expectState(room, timeoutWinner != 0 && timeoutWinner == localCamp ? mugen::RoomState::FightVictory
                                                                          : mugen::RoomState::FightFailure);
    }
}
}  // namespace

// 系统 RoomDirectorSystem：10.1 行，见 DESIGN.md §3.2。推进房间状态机、KO、波次、复活与胜负结算。
void runRoomDirector(World& world)
{
    auto& room = world.ecs().singleton<RoomState>();
    if (!room.enabled || room.paused || room.returnToTown)
        return;
    auto& requests = world.ecs().singleton<EventQueue<RoomRequest>>().items;
    const bool storyStarted = beginStory(world, room, requests);
    const bool storyResumed = !storyStarted && resumeStory(world, room, requests);
    const bool queuedPostProcess = room.state == mugen::RoomState::Check && !room.pending.empty() &&
                                   room.pending.front() > mugen::RoomState::Process;
    const bool completionPhaseEligible =
        (room.state >= mugen::RoomState::Process || queuedPostProcess) && !room.reviving;

    if (room.state != mugen::RoomState::StoryDoing && room.autoPickRemainingMs >= Fixed{})
    {
        room.autoPickRemainingMs -= kLogicDtMs;
        if (room.autoPickRemainingMs <= Fixed{})
        {
            room.autoPickRemainingMs = Fixed::fromInt(-1);
            const auto& requests = world.ecs().singleton<EventQueue<RoomRequest>>().items;
            const bool returning = std::any_of(requests.begin(), requests.end(), [](const RoomRequest& request) {
                return request.kind == RoomRequestKind::ReturnToTown;
            });
            if (!returning)
                autoPickGoods(world);
        }
    }

    // 1. 状态切换队列（30ms 一次）。
    if (!storyStarted && !storyResumed && room.state != mugen::RoomState::StoryDoing && !room.pending.empty())
    {
        room.waitMs -= world.ecs().singleton<WorldClock>().dtMs;
        if (room.waitMs <= Fixed{})
        {
            const mugen::RoomState next = room.pending.front();
            room.pending.erase(room.pending.begin());
            enterState(world, room, next);
            room.waitMs = Fixed::fromInt(30);
        }
    }

    // 期限使用未缩放帧号；在队列处理之后排入 Tip，保持下一帧才消费的 30ms 延迟。
    auto& warning = room.warning;
    if (warning.phase == BossWarningPhase::BossBlocking && world.frame() > warning.startFrame &&
        world.frame() - warning.startFrame >= warning.durationFrames)
    {
        warning.phase = BossWarningPhase::Inactive;
        expectState(room, mugen::RoomState::Tip);
    }

    // 2. 逻辑死亡仍负责释放机械放置；房间消费者只缓存实际演出完成。
    for (const DeathEvent& event : world.ecs().singleton<EventQueue<DeathEvent>>().items)
    {
        const auto* placement = world.ecs().tryGet<RoomPlacementComponent>(event.entity);
        if (placement && placement->placement.kind == RoomPlacementKind::Machine)
            room::rules::recordPlacementReleased(world, event.entity);
    }
    for (const DeathCompletedEvent& event : world.ecs().singleton<EventQueue<DeathCompletedEvent>>().items)
    {
        // 非英雄可能已被销毁；完成事件的代际句柄仍是有效的完成标记，不再读取实体组件。
        if (std::find(room.roleDeaths.begin(), room.roleDeaths.end(), event.entity) == room.roleDeaths.end())
            room.roleDeaths.push_back(event.entity);
    }
    const bool consumeCompletions = completionPhaseEligible && !room.reviving;

    // 3. 复活 / 回城请求：胜利/失败后仍需处理回城。
    bool reviveRequested = false;
    for (const RoomRequest& request : requests)
    {
        if (request.kind == RoomRequestKind::ReturnToTown)
        {
            room.returnToTown = true;
        }
        else if (request.kind == RoomRequestKind::Revive)
            reviveRequested = true;
    }

    if (room.returnToTown)
    {
        room.autoPickRemainingMs = Fixed::fromInt(-1);
        return;
    }
    if (reviveRequested && room.state >= mugen::RoomState::Process && !room.pvp &&
        (room.reviving || partyReviveReady(world)) &&
        room::rules::canRevive(world))
    {
        room::rules::consumeRevive(world);
        room.reviving = false;
        room::rules::revivePlayers(world);
    }
    if (room.pvp)
    {
        if (room.state == mugen::RoomState::Process && !room.failure && !room.victory)
            updatePvp(world, room);
        return;
    }

    // 4. 已完成角色死亡在 Process 及结算后消费；英雄以当前受控死亡事实复核。
    if (consumeCompletions)
    {
        const bool completedRole = !room.roleDeaths.empty();
        bool partyHeroCompleted = false;
        bool partyHeroAlive = false;
        for (const auto& [slot, own] : world.ecs().singleton<PlayerSlots>().entities)
        {
            (void)slot;
            if (!room::rules::isPartyMember(world, own) || !world.ecs().alive(own))
                continue;
            const auto& state = world.ecs().get<RoleStateComponent>(own);
            const auto& health = world.ecs().get<HealthComponent>(own);
            const bool dead = state.state == RoleStateId::Death && health::rules::isDead(health);
            const bool completed = std::find(room.roleDeaths.begin(), room.roleDeaths.end(), own) != room.roleDeaths.end();
            partyHeroCompleted = partyHeroCompleted ||
                                 (dead && state.deathCompleted && !state.reviveRequested && completed);
            partyHeroAlive = partyHeroAlive ||
                             (state.state != RoleStateId::Death && !state.deathRequested && !health.dead);
        }
        if (room.battleRuleType == EnumBattleRule::Defense && completedRole && !alliedAthenaAlive(world))
            expectState(room, mugen::RoomState::FightFailure);
        room.roleDeaths.clear();
        if (partyHeroCompleted)
        {
            if (room::rules::canRevive(world))
            {
                // 部分减员仍继续战斗；仅团灭进入冻结等待。
                room.reviving = !partyHeroAlive;
                if (room.reviving)
                {
                    RoomEvent event;
                    event.kind    = RoomEventKind::StateChanged;
                    event.payload = static_cast<int32_t>(mugen::RoomState::FightRevive);
                    world.ecs().singleton<EventQueue<RoomEvent>>().push(event);
                }
            }
            else if (!partyHeroAlive)
                expectState(room, mugen::RoomState::FightFailure);
        }
    }

    // 5. 清怪限时属于整个副本；普通房间胜利后的停留仍可排入失败。
    const auto& run = world.ecs().singleton<CopyRunState>();
    if (room.battleRuleType == EnumBattleRule::Clear && room.limitSeconds > Fixed{} &&
        !recorded(room, mugen::RoomState::FightFailure) && run.elapsedSeconds > room.limitSeconds)
        expectState(room, mugen::RoomState::FightFailure);

    // 6. 复活等待冻结 KO、英雄死亡消费、刷怪与通关判定。
    if (room.state == mugen::RoomState::Process && !room.reviving &&
        !world.ecs().singleton<PlayerSlots>().entities.empty())
    {
        // Boss 清空触发 KO 慢放；触发帧仍执行末尾的副本计时。
        if (room.pendingKo)
        {
            room.pendingKo = false;
            triggerKo(world, room);
        }
        else
        {
            const auto battleRule = room.battleRuleType;
            if (!room.ko && room.haveBoss && room.roomType != mugen::EnumRoomType::Normal &&
                (battleRule == EnumBattleRule::None || battleRule == EnumBattleRule::Clear))
            {
                bool bossAlive = false;
                world.ecs().each<IdentityComponent, HealthComponent>(
                    [&](Entity entity, const IdentityComponent& identity, const HealthComponent& health) {
                        if (world.ecs().has<DespawningComponent>(entity))
                            return;
                        if (identity.roleType == EntityRoleType::kBoss && !health::rules::isDead(health))
                            bossAlive = true;
                    });
                if (!bossAlive)
                    room.pendingKo = true;
            }

            // 刚生成的波次要到下一同步点才实体化，本帧不能据此判定清场。
            bool waveSpawned = false;
            if (!room.reviving && room.waveReady)
            {
                room.waveReady = false;
                room.waveTimerMs = {};
                waveSpawned = true;
                const int32_t id = room.config.battleRuleParam.at(static_cast<size_t>(room.wave++));
                if (const auto* wave = conf::Config::instance().find<conf::RoomConfig>(id))
                {
                    for (size_t i = 0; i < wave->monsterIds.size(); ++i)
                        room::rules::spawnRoomMonster(world, room.config, *wave, i);
                }
                else
                {
                    MG_LOG_E("Wave room not found: {}", id);
                    expectState(room, mugen::RoomState::FightFailure);
                }
            }

            // 已记录的胜负优先于通关准入，包括本帧先行记录的限时失败。
            if (!room.reviving && !waveSpawned && !recorded(room, mugen::RoomState::FightVictory) &&
                !recorded(room, mugen::RoomState::FightFailure) && !world.ecs().singleton<SlowMotion>().ko.active)
            {
                bool pass = !enemiesAlive(world);
                const auto rule = room.battleRuleType;
                if (rule == mugen::EnumBattleRule::Defense && pass &&
                    room.wave < static_cast<int32_t>(room.config.battleRuleParam.size()))
                {
                    pass = false;
                    if (room.waveTimerMs == Fixed{})
                        room.waveTimerMs = Fixed::fromInt(2000);
                }
                if (rule == mugen::EnumBattleRule::Survive)
                    pass = pass || run.elapsedSeconds >= room.limitSeconds;
                if (pass)
                    expectState(room, mugen::RoomState::FightVictory);
            }
        }
    }

    // 7. 波次倒计时独立于 Process，但复活等待时暂停。
    if (!room.reviving && room.waveTimerMs > Fixed{})
    {
        room.waveTimerMs -= world.ecs().singleton<WorldClock>().dtMs;
        if (room.waveTimerMs <= Fixed{})
        {
            room.waveTimerMs = {};
            room.waveReady   = true;
        }
    }

    room::rules::advanceRunClock(world);
}
}  // namespace mugen::sim
