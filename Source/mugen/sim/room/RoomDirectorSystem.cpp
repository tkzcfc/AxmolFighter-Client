// [10.1] RoomDirectorSystem
// 读：房间与副本进度、逻辑时钟、玩家槽位、角色生死、机械放置、物品与传送门
// 写：房间状态、跨房进度、KO 慢放、受击与死亡、复活与技能、物品收集和传送门阶段
// 消费：RoomRequest、DeathEvent、DeathCompletedEvent（只读）
// 产生：RoomEvent、SpawnRequest（波次）、CueEvent（提示与拾取音效），复活时同步授予保护
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/view/WorldFacts.h"
#include "mugen/sim/role/RoleState.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/room/RoomSpawnRules.h"
#include "mugen/sim/room/GoodsRules.h"
#include "mugen/sim/room/CampHealthSummary.h"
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
// PvP 以首个玩家槽位的阵营判定本地胜负。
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
    const auto& commands = view::readTickInput(world).systemCommands;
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
// 怪物和矿石在退场前仍阻止清场，即使生命已耗尽。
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
// 首个待切换状态将房间置为 Check，后续状态按入队顺序等待。
void expectState(RoomState& room, mugen::RoomState state)
{
    if (recorded(room, state))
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

// 进入房间时只纠正已待机角色残留的移动动作。
void restoreIdleMotions(World& world)
{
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
}

// 普通警告先发出。配置了 Boss 时，只有警告到期才排入 Tip，绑定错误也不跳过警告。
void enterWarnings(World& world, RoomState& room, EventQueue<RoomEvent>& queue)
{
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
}

// 先发出开场提示与场景名称，再等待战斗开始。
void enterTip(World& world, RoomState& room, EventQueue<RoomEvent>& queue)
{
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
}

// 最终 Boss 胜利时只为可拾取的队伍启动一次倒计时。普通房间跳过结算阶段。
void enterVictory(World& world, RoomState& room, EventQueue<RoomEvent>& queue)
{
    room.victory = true;
    if (room.roomType == mugen::EnumRoomType::FinalBoss && room.autoPickRemainingMs < Fixed{})
    {
        const auto delay = room::rules::autoPickDelay(world.setup());
        if (livingPartyCollector(world).value != 0 && delay)
            room.autoPickRemainingMs = *delay;
    }
    RoomEvent win;
    win.kind    = RoomEventKind::Victory;
    win.payload = room.roomId;
    queue.push(win);
    expectState(room, room.roomType == mugen::EnumRoomType::Normal ? mugen::RoomState::FightEnd
                                                                    : mugen::RoomState::FightBalance);
}

// 状态变化事实先于该状态的提示、胜负和开门操作。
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
        restoreIdleMotions(world);
        expectState(room, mugen::RoomState::ReadySpine);
        break;
    case mugen::RoomState::ReadySpine:
        enterWarnings(world, room, queue);
        break;
    case mugen::RoomState::Tip:
        enterTip(world, room, queue);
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
        enterVictory(world, room, queue);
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
    case mugen::RoomState::Check:
    case mugen::RoomState::StoryDoing:
    case mugen::RoomState::None:
    case mugen::RoomState::FightRevive:
    case mugen::RoomState::FightKo:
    case mugen::RoomState::FightFinalBalance:
    case mugen::RoomState::End:
        break;
    }
}

// PvE 击倒启动慢放，友方免受攻击，敌方杂兵和召唤物进入死亡流程。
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

// 平局或无本地阵营均按失败处理。
void queuePvpResult(World& world, RoomState& room, int32_t winnerCamp)
{
    const int32_t localCamp = pvpLead(world).value != 0
                                  ? static_cast<int32_t>(world.ecs().get<IdentityComponent>(pvpLead(world)).camp)
                                  : 0;
    expectState(room, winnerCamp != 0 && winnerCamp == localCamp ? mugen::RoomState::FightVictory
                                                                 : mugen::RoomState::FightFailure);
}

// 击倒当帧公布胜方并关闭英雄受击，慢放结束后才排入胜负状态。
void startPvpKo(World& world, RoomState& room, int32_t winnerCamp)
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
}

// 超时比较在场阵营的总生命比例，最高比例并列时没有胜方。
void settlePvpTimeout(World& world, RoomState& room, const room::CampHealthSummary& healthSummary,
                      std::map<int32_t, int32_t>& present)
{
    int32_t timeoutWinner = 0;
    Fixed bestRatio;
    for (const auto& [camp, ratio] : healthSummary.ratios)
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
    queuePvpResult(world, room, timeoutWinner);
}

// 先判淘汰，再判严格超时。存活人数与生命汇总分别计算，死亡英雄仍计入生命上限。
void updatePvp(World& world, RoomState& room)
{
    room.roleDeaths.clear();
    room.gameSeconds += world.ecs().singleton<WorldClock>().dtSec;
    if (room.failure || room.victory)
        return;
    if (room.ko)
    {
        if (!world.ecs().singleton<SlowMotion>().ko.active)
            queuePvpResult(world, room, room.winnerCamp);
        return;
    }
    std::map<int32_t, int32_t> living, present;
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
        });
    const auto healthSummary = room::queryCampHealthSummary(world);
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
        startPvpKo(world, room, winnerCamp);
        return;
    }
    if (room.gameSeconds > room.pvpTimeLimit)
        settlePvpTimeout(world, room, healthSummary, present);
}

// 只在本次推进中借用世界和房间，跨帧进度仍由房间和副本单例保存。
class RoomDirector
{
public:
    // 房间入口已排除禁用、暂停和已回城的情况。
    RoomDirector(World& world, RoomState& room) : m_world(world), m_room(room) {}

    // 先锁定死亡完成的消费资格，再推进房间。回城和 PvP 都不走副本计时。
    void advance()
    {
        auto& requests = m_world.ecs().singleton<EventQueue<RoomRequest>>().items;
        const bool storyStarted = beginStory(m_world, m_room, requests);
        const bool storyResumed = !storyStarted && resumeStory(m_world, m_room, requests);
        const bool completionPhaseEligible = eligibleForCompletions();

        advanceAutoPick();
        if (!storyStarted && !storyResumed)
            advanceStateQueue();
        expireWarning();
        collectDeathFacts();
        const bool consumeCompletions = completionPhaseEligible && !m_room.reviving;

        if (!handlePartyRequests(requests))
            return;
        if (m_room.pvp)
        {
            if (m_room.state == mugen::RoomState::Process && !m_room.failure && !m_room.victory)
                updatePvp(m_world, m_room);
            return;
        }

        if (consumeCompletions)
            consumeDeathCompletions();
        const auto& run = m_world.ecs().singleton<CopyRunState>();
        checkClearTimeout(run);
        if (m_room.state == mugen::RoomState::Process && !m_room.reviving &&
            !m_world.ecs().singleton<PlayerSlots>().entities.empty())
            advanceBattle(run);
        advanceWaveTimer();
        room::rules::advanceRunClock(m_world);
    }

private:
    // Check 队首恰为 Process 时本帧只缓存完成事实，即使稍后进入战斗。
    bool eligibleForCompletions() const
    {
        const bool queuedPostProcess = m_room.state == mugen::RoomState::Check && !m_room.pending.empty() &&
                                       m_room.pending.front() > mugen::RoomState::Process;
        return (m_room.state >= mugen::RoomState::Process || queuedPostProcess) && !m_room.reviving;
    }

    // 拾取按未缩放毫秒倒计时。到期先停表，同帧回城则跳过收集。
    void advanceAutoPick()
    {
        if (m_room.state == mugen::RoomState::StoryDoing || m_room.autoPickRemainingMs < Fixed{})
            return;
        m_room.autoPickRemainingMs -= kLogicDtMs;
        if (m_room.autoPickRemainingMs > Fixed{})
            return;
        m_room.autoPickRemainingMs = Fixed::fromInt(-1);
        const auto& requests = m_world.ecs().singleton<EventQueue<RoomRequest>>().items;
        const bool returning = std::any_of(requests.begin(), requests.end(), [](const RoomRequest& request) {
            return request.kind == RoomRequestKind::ReturnToTown;
        });
        if (!returning)
            autoPickGoods(m_world);
    }

    // 等待使用缩放后的毫秒。每帧最多进入一个状态，超出的时间不结转。
    void advanceStateQueue()
    {
        if (m_room.state == mugen::RoomState::StoryDoing || m_room.pending.empty())
            return;
        m_room.waitMs -= m_world.ecs().singleton<WorldClock>().dtMs;
        if (m_room.waitMs <= Fixed{})
        {
            const mugen::RoomState next = m_room.pending.front();
            m_room.pending.erase(m_room.pending.begin());
            enterState(m_world, m_room, next);
            m_room.waitMs = Fixed::fromInt(30);
        }
    }

    // 最后一个阻塞帧结束时才排入 Tip，本帧不扣它的等待时间。
    void expireWarning()
    {
        auto& warning = m_room.warning;
        if (warning.phase == BossWarningPhase::BossBlocking && m_world.frame() > warning.startFrame &&
            m_world.frame() - warning.startFrame >= warning.durationFrames)
        {
            warning.phase = BossWarningPhase::Inactive;
            expectState(m_room, mugen::RoomState::Tip);
        }
    }

    // 机械占位在宣告死亡时释放，推进房间则等死亡演出完成。
    void collectDeathFacts()
    {
        for (const DeathEvent& event : m_world.ecs().singleton<EventQueue<DeathEvent>>().items)
        {
            const auto* placement = m_world.ecs().tryGet<RoomPlacementComponent>(event.entity);
            if (placement && placement->placement.kind == RoomPlacementKind::Machine)
                room::rules::recordPlacementReleased(m_world, event.entity);
        }
        for (const DeathCompletedEvent& event : m_world.ecs().singleton<EventQueue<DeathCompletedEvent>>().items)
        {
            // 非英雄可能已被销毁；完成事件的代际句柄仍是有效的完成标记，不再读取实体组件。
            if (std::find(m_room.roleDeaths.begin(), m_room.roleDeaths.end(), event.entity) == m_room.roleDeaths.end())
                m_room.roleDeaths.push_back(event.entity);
        }
    }

    // 回城时停止推进。否则一次复活消耗一份预算，覆盖所有死亡队员。
    bool handlePartyRequests(const std::vector<RoomRequest>& requests)
    {
        bool reviveRequested = false;
        for (const RoomRequest& request : requests)
        {
            if (request.kind == RoomRequestKind::ReturnToTown)
            {
                m_room.returnToTown = true;
            }
            else if (request.kind == RoomRequestKind::Revive)
                reviveRequested = true;
        }

        if (m_room.returnToTown)
        {
            m_room.autoPickRemainingMs = Fixed::fromInt(-1);
            return false;
        }
        if (reviveRequested && m_room.state >= mugen::RoomState::Process && !m_room.pvp &&
            (m_room.reviving || partyReviveReady(m_world)) &&
            room::rules::canRevive(m_world))
        {
            room::rules::consumeRevive(m_world);
            m_room.reviving = false;
            room::rules::revivePlayers(m_world);
        }
        return true;
    }

    // 按当前受控英雄复核缓存，已请求复活的英雄不再触发团灭。守护目标先于队伍结算。
    void consumeDeathCompletions()
    {
        const bool completedRole = !m_room.roleDeaths.empty();
        bool partyHeroCompleted = false;
        bool partyHeroAlive = false;
        for (const auto& [slot, own] : m_world.ecs().singleton<PlayerSlots>().entities)
        {
            (void)slot;
            if (!room::rules::isPartyMember(m_world, own) || !m_world.ecs().alive(own))
                continue;
            const auto& state = m_world.ecs().get<RoleStateComponent>(own);
            const auto& health = m_world.ecs().get<HealthComponent>(own);
            const bool dead = state.state == RoleStateId::Death && health::rules::isDead(health);
            const bool completed =
                std::find(m_room.roleDeaths.begin(), m_room.roleDeaths.end(), own) != m_room.roleDeaths.end();
            partyHeroCompleted = partyHeroCompleted ||
                                 (dead && state.deathCompleted && !state.reviveRequested && completed);
            partyHeroAlive = partyHeroAlive ||
                             (state.state != RoleStateId::Death && !state.deathRequested && !health.dead);
        }
        if (m_room.battleRuleType == EnumBattleRule::Defense && completedRole && !alliedAthenaAlive(m_world))
            expectState(m_room, mugen::RoomState::FightFailure);
        m_room.roleDeaths.clear();
        if (partyHeroCompleted)
        {
            if (room::rules::canRevive(m_world))
            {
                // 部分减员仍继续战斗；仅团灭进入冻结等待。
                m_room.reviving = !partyHeroAlive;
                if (m_room.reviving)
                {
                    RoomEvent event;
                    event.kind    = RoomEventKind::StateChanged;
                    event.payload = static_cast<int32_t>(mugen::RoomState::FightRevive);
                    m_world.ecs().singleton<EventQueue<RoomEvent>>().push(event);
                }
            }
            else if (!partyHeroAlive)
                expectState(m_room, mugen::RoomState::FightFailure);
        }
    }

    // 清怪限时在严格超时后生效，普通房间胜利后停留也可能失败。
    void checkClearTimeout(const CopyRunState& run)
    {
        if (m_room.battleRuleType == EnumBattleRule::Clear && m_room.limitSeconds > Fixed{} &&
            !recorded(m_room, mugen::RoomState::FightFailure) && run.elapsedSeconds > m_room.limitSeconds)
            expectState(m_room, mugen::RoomState::FightFailure);
    }

    // 此前登记的 KO 独占本次战斗推进，外层仍会更新波次和副本计时。
    void advanceBattle(const CopyRunState& run)
    {
        if (m_room.pendingKo)
        {
            m_room.pendingKo = false;
            triggerKo(m_world, m_room);
            return;
        }
        queueBossKo();
        const bool waveSpawned = spawnReadyWave();
        // 新波次尚在生成队列中，本帧查询不到敌人也不能判胜。
        if (!m_room.reviving && !waveSpawned && !recorded(m_room, mugen::RoomState::FightVictory) &&
            !recorded(m_room, mugen::RoomState::FightFailure) && !m_world.ecs().singleton<SlowMotion>().ko.active)
            checkVictory(run);
    }

    // 仅登记 Boss 清空，下一次战斗推进才开始慢放。
    void queueBossKo()
    {
        const auto battleRule = m_room.battleRuleType;
        if (!m_room.ko && m_room.haveBoss && m_room.roomType != mugen::EnumRoomType::Normal &&
            (battleRule == EnumBattleRule::None || battleRule == EnumBattleRule::Clear))
        {
            bool bossAlive = false;
            m_world.ecs().each<IdentityComponent, HealthComponent>(
                [&](Entity entity, const IdentityComponent& identity, const HealthComponent& health) {
                    if (m_world.ecs().has<DespawningComponent>(entity))
                        return;
                    if (identity.roleType == EntityRoleType::kBoss && !health::rules::isDead(health))
                        bossAlive = true;
                });
            if (!bossAlive)
                m_room.pendingKo = true;
        }
    }

    // 只要取走就绪波次就跳过本帧清场，包括模板缺失并已排入失败的情况。
    bool spawnReadyWave()
    {
        if (m_room.reviving || !m_room.waveReady)
            return false;
        m_room.waveReady = false;
        m_room.waveTimerMs = {};
        const int32_t id = m_room.config.battleRuleParam.at(static_cast<size_t>(m_room.wave++));
        if (const auto* wave = conf::Config::instance().find<conf::RoomConfig>(id))
        {
            for (size_t i = 0; i < wave->monsterIds.size(); ++i)
                room::rules::spawnRoomMonster(m_world, m_room.config, *wave, i);
        }
        else
        {
            MG_LOG_E("Wave room not found: {}", id);
            expectState(m_room, mugen::RoomState::FightFailure);
        }
        return true;
    }

    // 防守清场后等待下一波，生存模式清场或计时恰好到限均可获胜。
    void checkVictory(const CopyRunState& run)
    {
        bool pass = !enemiesAlive(m_world);
        const auto rule = m_room.battleRuleType;
        if (rule == mugen::EnumBattleRule::Defense && pass &&
            m_room.wave < static_cast<int32_t>(m_room.config.battleRuleParam.size()))
        {
            pass = false;
            if (m_room.waveTimerMs == Fixed{})
                m_room.waveTimerMs = Fixed::fromInt(2000);
        }
        if (rule == mugen::EnumBattleRule::Survive)
            pass = pass || run.elapsedSeconds >= m_room.limitSeconds;
        if (pass)
            expectState(m_room, mugen::RoomState::FightVictory);
    }

    // 新设的波次等待当帧就扣时，复活等待时暂停，到期后留给下一次战斗推进。
    void advanceWaveTimer()
    {
        if (!m_room.reviving && m_room.waveTimerMs > Fixed{})
        {
            m_room.waveTimerMs -= m_world.ecs().singleton<WorldClock>().dtMs;
            if (m_room.waveTimerMs <= Fixed{})
            {
                m_room.waveTimerMs = {};
                m_room.waveReady   = true;
            }
        }
    }

    // 本帧的事件、时钟和角色数据来源。
    World& m_world;
    // 本次推进直接更新的房间状态。
    RoomState& m_room;
};
}  // namespace

// 已回城的房间不再推进，包括尚未消费的死亡完成事实。
void runRoomDirector(World& world)
{
    auto& room = world.ecs().singleton<RoomState>();
    if (!room.enabled || room.paused || room.returnToTown)
        return;
    RoomDirector(world, room).advance();
}
}  // namespace mugen::sim
