// [4.2] RoleFsmSystem
// 读：帧时长、Boss 警告与非 PvP 剧情阻塞、角色身份、顿帧、召唤寿命、移动意图、施法、受击、生命、属性、动作与位移完成标记
// 写：角色状态和请求、受击、动作、位移、挤开朝向与方向、复活生命，经技能规则更新施法与时间轴
// 消费：无队列，按优先级处理组件中的请求
// 产生：StateEvent，经位移与技能规则产生 DisplacementEvent、CastEvent、DespawnRequest，同步触发状态与保护 Buff
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/role/HitStateRules.h"
#include "mugen/sim/role/RoleFsmRules.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/motion/DisplacementRules.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/conf/BattleConst.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/HitDef.h"
#include "mugen/conf/battle/RoleDef.h"

namespace mugen::sim
{
namespace
{
using hitstate::rules::motionCompleted;
using hitstate::rules::rigidityExhausted;
using role::rules::playIdle;

// 非正标识没有可用的追击配置。
const conf::battle::HitDef* hitDef(int32_t id)
{
    return id > 0 ? conf::Config::instance().find<conf::battle::HitDef>(id) : nullptr;
}

// 只有水平初速非零的挤开才会翻转朝向与移动方向。
bool hasHorizontalVelocity(const conf::DisplacementConfig& data)
{
    return !data.velocity.empty() && data.velocity.front() != Fixed{};
}

// 受击动作单次播放，重播时不能沿用上一次的完成标记。
void playHitMotion(MotionStateComponent& motion, RoleStateId state)
{
    motion.motionName         = role::motionName(state);
    motion.timeMs             = {};
    motion.completedLoops     = 0;
    motion.completedThisFrame = false;
    motion.entryId.clear();
    motion.loop               = false;
    motion.rate               = state == RoleStateId::HitUp      ? conf::kHitUpScaleTime
                                  : state == RoleStateId::HitDown  ? conf::kHitDownScaleTime
                                  : state == RoleStateId::HitFloor ? conf::kHitFloorScaleTime
                                  : state == RoleStateId::GetUp    ? conf::kGetUpScaleTime
                                                                    : conf::kHitScaleTime;
    motion.playing            = true;
}

// 仅推进一个角色的一帧。状态、技能和保护回调可能使组件池扩容，回调后按句柄重取。
class RoleStateMachine
{
public:
    // 七个必需组件由系统遍历筛选。
    RoleStateMachine(World& world, Entity entity) : m_world(world), m_entity(entity) {}

    // 前态供移动阶段识别过渡帧。顿帧仍允许死亡和首次受击抢占当前状态。
    void advance(Fixed dtMs)
    {
        auto& state = roleState();
        state.prev = state.state;
        const auto* pause = m_world.ecs().tryGet<PauseComponent>(m_entity);
        const bool paused = pause && pause->paused;
        const bool expired = health::rules::isExpiredTimedSummon(m_world, m_entity);
        if (expired || state.deathRequested || state.state == RoleStateId::Death)
            cancelJostle();

        if (expired && handleExpiry(paused))
            return;
        if (paused)
        {
            handlePause();
            return;
        }
        if (hitState().enterPending)
        {
            finishPendingEntry();
            return;
        }
        if (handleDeath(dtMs))
            return;
        if (handlePuppet(dtMs))
            return;
        if (role::isHitState(roleState().state))
        {
            advanceHitFamily(dtMs);
            return;
        }
        if (hitState().pendingHitDefId != 0)
        {
            cancelJostle();
            transition(RoleStateId::Hit);
            enterHit(true);
            return;
        }
        if (hitstate::rules::protectionForcesFall(identity().roleType, hitState(), roleState().state))
        {
            cancelJostle();
            skill::rules::forceInterrupt(m_world, m_entity);
            hitState().hitCounts = 1;
            enterHitAir(RoleStateId::HitDown);
            return;
        }
        if (handleAttack(dtMs))
            return;
        advanceMovement(dtMs);
    }

private:
    // 本次推进所属的战斗世界。
    World& m_world;
    // 当前角色的带世代句柄。
    Entity m_entity;

    RoleStateComponent& roleState() { return m_world.ecs().get<RoleStateComponent>(m_entity); }
    HitStateComponent& hitState() { return m_world.ecs().get<HitStateComponent>(m_entity); }
    MotionStateComponent& motion() { return m_world.ecs().get<MotionStateComponent>(m_entity); }
    DisplacementComponent& displacementState() { return m_world.ecs().get<DisplacementComponent>(m_entity); }
    const IdentityComponent& identity() const { return m_world.ecs().get<IdentityComponent>(m_entity); }

    // 角色配置可能缺失，死亡位移和浮空保护各自处理缺行。
    const conf::battle::RoleDef* roleDef() const
    {
        return conf::Config::instance().find<conf::battle::RoleDef>(identity().configId);
    }

    // 转换同步执行退出和进入回调，调用方在返回后再启动动作。
    void transition(RoleStateId next)
    {
        role::rules::transition(m_world, m_entity, roleState(), next);
    }

    // 到期覆盖待受击和延迟进入。已进入死亡且无需补动作时仍可继续死亡维护。
    bool handleExpiry(bool paused)
    {
        hitState().pendingHitDefId = 0;
        if (roleState().state != RoleStateId::Death)
        {
            transition(RoleStateId::Death);
            hitState().enterPending = true;
        }
        if (paused)
            return true;
        if (!hitState().enterPending)
            return false;
        hitState().enterPending = false;
        enterDeath(-1);
        return true;
    }

    // 顿帧只提交状态，死亡优先于首次受击。受击族保留自己的死亡出口。
    void handlePause()
    {
        const auto& state = roleState();
        if (state.deathRequested && !role::isHitState(state.state))
        {
            transition(RoleStateId::Death);
            hitState().enterPending = true;
            return;
        }
        if (hitState().pendingHitDefId != 0 && !role::isHitState(state.state))
        {
            cancelJostle();
            transition(RoleStateId::Hit);
            hitState().enterPending = true;
        }
    }

    // 解冻首帧只补动作，不再推进计时或处理复活。
    void finishPendingEntry()
    {
        hitState().enterPending = false;
        if (roleState().state == RoleStateId::Death)
        {
            const auto* role = roleDef();
            enterDeath(role ? role->deathDisplacementId : -1);
            return;
        }
        cancelJostle();
        enterHit(true);
    }

    // 已死亡时复活优先于完成判定。受击族以外的死亡请求立即生效。
    bool handleDeath(Fixed dtMs)
    {
        const auto& state = roleState();
        if (state.state == RoleStateId::Death)
        {
            if (state.reviveRequested)
                revive();
            else
                updateDeath(dtMs);
            return true;
        }
        if (!state.deathRequested || role::isHitState(state.state))
            return false;
        startDeath(roleDef());
        return true;
    }

    // 普通死亡使用角色位移，倒地和受击恢复结束时则不追加位移。
    void startDeath(const conf::battle::RoleDef* role)
    {
        transition(RoleStateId::Death);
        enterDeath(role ? role->deathDisplacementId : -1);
    }

    // 先中断施法，再清除旧的受击和位移完成标记。缺失曲线时不等待落地。
    void enterDeath(int32_t deathDisplacementId)
    {
        skill::rules::forceInterrupt(m_world, m_entity);
        auto& action = motion();
        action.motionName         = role::motionName(RoleStateId::Death);
        action.timeMs             = {};
        action.loop               = false;
        action.completedLoops     = 0;
        action.completedThisFrame = false;
        action.entryId.clear();
        action.rate               = Fixed::fromInt(1);
        action.playing            = true;
        auto& hit = hitState();
        hit.animationEnd    = false;
        hit.displacementEnd = false;
        hit.pendingHitDefId = 0;
        hit.displacementId  = deathDisplacementId;
        auto& disp = displacementState();
        disp.brake = false;
        disp.lie   = false;
        roleState().stateMs = {};
        if (!displacement::rules::set(m_world, m_entity, deathDisplacementId))
            hit.displacementId = -1;
    }

    // 即使错过落地标记，有死亡位移的角色贴地且不再上升时也算位移完成。
    void updateDeath(Fixed dtMs)
    {
        roleState().stateMs += dtMs;
        auto& hit = hitState();
        const auto& disp = displacementState();
        if (motionCompleted(motion()))
            hit.animationEnd = true;
        if (disp.brake || disp.lie)
            hit.displacementEnd = true;
        if (hit.displacementEnd || hit.displacementId == -1)
            return;
        const auto& transform = m_world.ecs().get<TransformComponent>(m_entity);
        if (transform.position.y <= Fixed{} && disp.velocity.y <= Fixed{})
            hit.displacementEnd = true;
    }

    // 复活直接回满生命，待机的进入回调应看到已清除的死亡记录。
    void revive()
    {
        roleState().reviveRequested = false;
        transition(RoleStateId::Revive);
        auto& health = m_world.ecs().get<HealthComponent>(m_entity);
        health.hp   = health.maxHp;
        health.dead = false;
        auto& state = roleState();
        state.deathRequested = false;
        state.deathAnnounced = false;
        state.deathCompleted = false;
        state.deathKiller    = {};
        transition(RoleStateId::Idle);
        playIdle(motion());
    }

    // 城镇远端木偶在两次同步之间只累计状态时间，保持现有动作。
    bool handlePuppet(Fixed dtMs)
    {
        auto& state = roleState();
        if (state.puppetRequested)
        {
            const RoleStateId puppet = state.puppetState;
            state.puppetRequested = false;
            cancelJostle();
            transition(puppet);
            return true;
        }
        if (m_world.setup().mode != WorldMode::Town || identity().playerSlot.has_value())
            return false;
        state.stateMs += dtMs;
        return true;
    }

    // 挣脱最先处理。地面受击和倒地先计时，未转移时才接追击，其余状态最后自然推进。
    void advanceHitFamily(Fixed dtMs)
    {
        if (tryBreakHit())
            return;
        const RoleStateId current = roleState().state;
        if (current == RoleStateId::Hit && updateHit(dtMs))
            return;
        if (current == RoleStateId::HitFloor && updateHitFloor(dtMs))
            return;
        if (hitState().pendingHitDefId != 0)
        {
            handleChase();
            return;
        }
        switch (current)
        {
        case RoleStateId::HitSwitch:
            updateHitSwitch(dtMs);
            return;
        case RoleStateId::HitUp:
            updateHitUp(dtMs);
            return;
        case RoleStateId::HitDown:
            if (hitstate::rules::advanceHitDown(roleState(), hitState(), motion(), displacementState(), dtMs))
                enterHitAir(RoleStateId::HitFloor);
            return;
        case RoleStateId::GetUp:
            updateGetUp(dtMs);
            return;
        case RoleStateId::Wake:
            updateWake(dtMs);
            return;
        default:
            return;
        }
    }

    // 受击中施法的权限取自已提交技能的来源叶子，挣脱时清除位移和硬直。
    bool tryBreakHit()
    {
        const auto& cast = m_world.ecs().get<SkillCastComponent>(m_entity);
        if (!role::isCanBreak(roleState().state) || cast.skill == kNoSkill)
            return false;
        const auto& book = m_world.ecs().get<SkillBookComponent>(m_entity);
        if (!skill::rules::canCastWhileHit(book.skills[static_cast<size_t>(cast.skill)]))
            return false;
        displacement::rules::reset(m_world, m_entity);
        auto& hit = hitState();
        hit.stiffTime       = {};
        hit.hitTimeMs       = {};
        hit.animationEnd    = false;
        hit.displacementEnd = false;
        transition(RoleStateId::Attack);
        return true;
    }

    // 首次受击重置连击计数，从恢复动作被追击时沿用计数。位移已按角色配置选定。
    void enterHit(bool first)
    {
        auto& hit = hitState();
        hit.hitDefId        = hit.pendingHitDefId;
        hit.hitType         = hit.pendingHitType;
        hit.displacementId  = hit.pendingDisplacementId;
        hit.towardX         = hit.pendingTowardX;
        hit.pendingHitDefId = 0;
        hit.animationEnd    = false;
        hit.displacementEnd = false;
        hit.hitTimeMs       = {};
        if (first)
            hit.hitCounts = 1;
        playHitMotion(motion(), RoleStateId::Hit);
        if (hit.displacementId != -1 && !displacement::rules::set(m_world, m_entity, hit.displacementId))
            hit.displacementId = -1;
        roleState().stateMs = {};
    }

    // 浮空、下落和倒地之间切换时，沿用当前位移曲线。
    void enterHitAir(RoleStateId next)
    {
        transition(next);
        auto& hit = hitState();
        hit.animationEnd    = false;
        hit.displacementEnd = false;
        hit.hitTimeMs       = {};
        playHitMotion(motion(), next);
        roleState().stateMs = {};
    }

    // 每次实际比较硬直时，存活且浮空值耗尽的角色都会再扣一次疲劳。
    Fixed applyStiffFatigue(HitStateComponent& hit, const conf::battle::RoleDef* role, bool dead)
    {
        if (!dead && rigidityExhausted(hit, role))
            hit.stiffTime = std::max(Fixed{}, hit.stiffTime - hit.fatigue * Fixed::fromInt(hit.hitCounts));
        return hit.stiffTime;
    }

    // 击倒或击飞先看动作完成，再看制动与腾空。转移成功时本帧不再处理追击。
    bool updateHit(Fixed dtMs)
    {
        const auto* role = roleDef();
        const bool dead  = roleState().deathRequested;
        auto& hit = hitState();
        if (!hit.animationEnd && motionCompleted(motion()))
        {
            hit.animationEnd = true;
            if (hit.hitType != 0 && role && role->hitDisplacementId == -1)
            {
                enterHitAir(RoleStateId::HitUp);
                return true;
            }
        }
        const auto& disp = displacementState();
        if (disp.brake && !hit.displacementEnd)
        {
            hit.displacementEnd = true;
            hit.hitTimeMs       = {};
        }
        else if (disp.air && !hit.displacementEnd)
        {
            hit.displacementEnd = true;
            if (!hit.animationEnd)
            {
                enterHitAir(RoleStateId::HitDown);
                return true;
            }
        }
        hit.hitTimeMs += dtMs;
        if (identity().roleType == EntityRoleType::kHero && hit.hitProtectExecuted)
        {
            enterHitAir(RoleStateId::HitDown);
            return true;
        }
        const bool timed =
            (hit.hitType == 0 || hit.displacementId == -1 || (role && role->hitDisplacementId != -1)) &&
            hit.animationEnd && (hit.displacementEnd || hit.displacementId == -1) &&
            hit.hitTimeMs >= applyStiffFatigue(hit, role, dead);
        if (!timed)
        {
            roleState().stateMs += dtMs;
            return false;
        }
        if (dead)
        {
            startDeath(role);
            return true;
        }
        hit.stiffTime = {};
        displacement::rules::reset(m_world, m_entity);
        transition(RoleStateId::HitSwitch);
        playHitMotion(motion(), RoleStateId::HitSwitch);
        return true;
    }

    // 受击恢复动作播完才处理死亡，此时不追加死亡位移。
    void updateHitSwitch(Fixed dtMs)
    {
        if (!motionCompleted(motion()))
        {
            roleState().stateMs += dtMs;
            return;
        }
        if (roleState().deathRequested)
        {
            startDeath(nullptr);
            return;
        }
        transition(RoleStateId::Idle);
        playIdle(motion());
    }

    // 动作结束和位移到达空中或落地标记先后不限，两者齐备才转下落。
    void updateHitUp(Fixed dtMs)
    {
        auto& hit = hitState();
        const auto& disp = displacementState();
        if (motionCompleted(motion()))
            hit.animationEnd = true;
        if (disp.air || disp.lie)
            hit.displacementEnd = true;
        if (hit.animationEnd && hit.displacementEnd)
        {
            enterHitAir(RoleStateId::HitDown);
            return;
        }
        roleState().stateMs += dtMs;
    }

    // 两个完成标记首次到达时各自重置硬直计时。若此时已请求死亡，第二个标记到达即转死亡。
    bool updateHitFloor(Fixed dtMs)
    {
        const auto* role = roleDef();
        const bool dead  = roleState().deathRequested;
        auto& hit = hitState();
        if (!hit.animationEnd && motionCompleted(motion()))
        {
            hit.animationEnd = true;
            hit.hitTimeMs    = {};
            if (hit.displacementEnd && dead)
            {
                startDeath(nullptr);
                return true;
            }
        }
        const auto& disp = displacementState();
        if ((disp.brake || disp.lie) && !hit.displacementEnd)
        {
            hit.displacementEnd = true;
            hit.hitTimeMs       = {};
            if (hit.animationEnd && dead)
            {
                startDeath(nullptr);
                return true;
            }
        }
        hit.hitTimeMs += dtMs;
        if (hit.animationEnd && hit.displacementEnd && hit.hitTimeMs >= applyStiffFatigue(hit, role, dead))
        {
            hit.stiffTime = {};
            if (dead)
                startDeath(nullptr);
            else
                enterGetUp();
            return true;
        }
        roleState().stateMs += dtMs;
        return false;
    }

    // 起身会丢弃待处理追击，动作启动后才授予起身保护。
    void enterGetUp()
    {
        transition(RoleStateId::GetUp);
        auto& hit = hitState();
        hit.animationEnd    = false;
        hit.displacementEnd = false;
        hit.pendingHitDefId = 0;
        hit.hitTimeMs       = {};
        playHitMotion(motion(), RoleStateId::GetUp);
        buff::rules::grantHitProtect(m_world, m_entity, conf::battle::HitProtectRole::GetUp);
        roleState().stateMs = {};
    }

    // 起身结束后，死亡优先于醒来，使用角色配置的死亡位移。
    void updateGetUp(Fixed dtMs)
    {
        if (!motionCompleted(motion()))
        {
            roleState().stateMs += dtMs;
            return;
        }
        if (roleState().deathRequested)
        {
            startDeath(roleDef());
            return;
        }
        transition(RoleStateId::Wake);
        playIdle(motion());
        if (const auto* role = roleDef())
            hitState().rigidity = Fixed::fromInt(role->rigidity);
        if (identity().roleType == EntityRoleType::kHero)
            buff::rules::grantHitProtect(m_world, m_entity, conf::battle::HitProtectRole::Wake);
        if (identity().roleType == EntityRoleType::kHero)
        {
            auto& hit = hitState();
            hit.hitProtectHp.reset();
            hit.hitProtectTime     = {};
            hit.hitProtectExecuted = false;
        }
        roleState().stateMs = {};
    }

    // 醒来时已提交的施法保留技能动作，只有回待机才在转换当帧累加时间。
    void updateWake(Fixed dtMs)
    {
        if (roleState().deathRequested)
        {
            startDeath(roleDef());
            return;
        }
        if (m_world.ecs().get<SkillCastComponent>(m_entity).skill != kNoSkill)
        {
            transition(RoleStateId::Attack);
            return;
        }
        transition(RoleStateId::Idle);
        playIdle(motion());
        roleState().stateMs += dtMs;
    }

    // 有追击时占用本帧余下的受击推进，即使配置缺失或当前状态不接追击。
    void handleChase()
    {
        auto& hit = hitState();
        switch (roleState().state)
        {
        case RoleStateId::HitSwitch:
            transition(RoleStateId::Hit);
            enterHit(false);
            return;
        case RoleStateId::Hit:
            if (const auto* data = hitDef(hit.pendingHitDefId))
                chaseHitGround(roleDef(), *data);
            else
                hit.pendingHitDefId = 0;
            return;
        case RoleStateId::HitUp:
        case RoleStateId::HitDown:
            if (motionCompleted(motion()))
                hit.animationEnd = true;
            [[fallthrough]];
        case RoleStateId::HitFloor:
            if (const auto* data = hitDef(hit.pendingHitDefId))
                chaseAir(roleDef(), *data);
            else
                hit.pendingHitDefId = 0;
            return;
        default:
            hit.pendingHitDefId = 0;
            return;
        }
    }

    // 角色位移为零时禁用位移，未覆盖时按高度与命中类型选择曲线。
    void chaseHitGround(const conf::battle::RoleDef* role, const conf::battle::HitDef& data)
    {
        const bool airborne = m_world.ecs().get<TransformComponent>(m_entity).position.y > Fixed{};
        auto& hit = hitState();
        hit.hitDefId        = data.id;
        hit.hitType         = data.hitType;
        hit.towardX         = hit.pendingTowardX;
        hit.pendingHitDefId = 0;
        hit.displacementEnd = false;
        bool toHitUp = false;
        hit.displacementId = role ? role->hitDisplacementId : -1;
        if (hit.displacementId == -1)
        {
            hit.displacementId = data.displacementId;
            if (data.hitType == 0 && !airborne)
            {
                playHitMotion(motion(), RoleStateId::Hit);
                hit.animationEnd = false;
            }
            else if (data.hitType == 0)
                hit.displacementId = data.airDisplacementId;
            else if (hit.animationEnd)
                toHitUp = true;
        }
        else
        {
            playHitMotion(motion(), RoleStateId::Hit);
            hit.animationEnd = false;
            if (hit.displacementId == 0)
                hit.displacementId = -1;
            else if (data.hitType == 0)
                hit.displacementId = data.displacementId;
        }
        if (!displacement::rules::set(m_world, m_entity, hit.displacementId))
            hit.displacementId = -1;
        if (toHitUp)
            enterHitAir(RoleStateId::HitUp);
    }

    // 追击耗尽浮空值后，存活角色按受击次数加快下落并触发浮空保护。
    void applyWeight(const conf::battle::RoleDef* role, Fixed amount)
    {
        auto& hit = hitState();
        hit.rigidity = std::max(Fixed{}, hit.rigidity - amount);
        const bool dead = m_world.ecs().has<HealthComponent>(m_entity) && m_world.ecs().get<HealthComponent>(m_entity).dead;
        if (dead || !rigidityExhausted(hit, role))
            return;
        displacementState().velocity.y -= hit.weight * Fixed::fromInt(hit.hitCounts);
        buff::rules::grantHitProtect(m_world, m_entity, conf::battle::HitProtectRole::AirJuggle);
    }

    // 再次击飞或从倒地转下落时，按转换回调后的属性修正硬直。
    Fixed floorTimeScale() const
    {
        return Fixed::fromInt(1) + m_world.ecs().get<StatsComponent>(m_entity).finalStat(conf::battle::BuffStat::AddFloorTime);
    }

    // 击倒不扣浮空值。其他追击在位移和保护生效后再判断能否重新浮空。
    void chaseAir(const conf::battle::RoleDef* role, const conf::battle::HitDef& data)
    {
        {
            auto& hit = hitState();
            hit.hitDefId        = data.id;
            hit.hitType         = data.hitType;
            hit.towardX         = hit.pendingTowardX;
            hit.pendingHitDefId = 0;
            hit.displacementId  = data.hitType == 0 ? data.airDisplacementId : data.displacementId;
            if (!displacement::rules::set(m_world, m_entity, hit.displacementId))
                hit.displacementId = -1;
        }
        if (data.hitType != 1)
            applyWeight(role, data.hitRigidity);
        const RoleStateId current = roleState().state;
        if (current == RoleStateId::HitUp)
        {
            if (data.hitType == 1)
                enterHitAir(RoleStateId::HitDown);
            if (data.hitType == 0 || data.hitType == 2)
                hitState().displacementEnd = false;
            return;
        }
        const bool knockDown = current == RoleStateId::HitFloor && data.hitType == 1;
        const bool relaunch  = (data.hitType == 0 || data.hitType == 2) && !rigidityExhausted(hitState(), role);
        if (knockDown)
        {
            enterHitAir(RoleStateId::HitDown);
            hitState().stiffTime = Fixed::fromInt(data.stiffTime) * floorTimeScale();
        }
        if (relaunch)
        {
            enterHitAir(RoleStateId::HitUp);
            hitState().stiffTime = Fixed::fromInt(data.stiffTime) * floorTimeScale();
        }
    }

    // 只有待机和移动能直接接已提交的施法。攻击中切招时新技能首片段留到下帧推进。
    bool handleAttack(Fixed dtMs)
    {
        const auto current = roleState().state;
        auto& cast = m_world.ecs().get<SkillCastComponent>(m_entity);
        if (current != RoleStateId::Attack)
        {
            if (cast.skill == kNoSkill || (current != RoleStateId::Idle && !role::isMoveState(current)))
                return false;
            transition(RoleStateId::Attack);
            return true;
        }
        if (cast.switched)
        {
            cast.switched = false;
            skill::rules::endCast(m_world, m_entity, true);
            if (m_world.ecs().get<SkillCastComponent>(m_entity).skill != kNoSkill)
            {
                roleState().stateMs += dtMs;
                return true;
            }
        }
        auto& active = m_world.ecs().get<SkillCastComponent>(m_entity);
        if (active.skill == kNoSkill)
        {
            role::rules::exitAttack(m_world, m_entity, roleState(), active, motion(), m_world.ecs().get<IntentComponent>(m_entity));
            return true;
        }
        roleState().stateMs += dtMs;
        return true;
    }

    // 挂起的挤开请求还未接管位移，取消时只清请求，保留受击等状态的曲线。
    void cancelJostle()
    {
        auto& state = roleState();
        if (state.state == RoleStateId::Jostled)
            displacement::rules::reset(m_world, m_entity);
        state.jostleDisplacementId = -1;
    }

    // 曲线自然结束时会清空曲线标识，挤开请求须保留到动作退出。
    void enterJostle()
    {
        const auto& data = conf::Config::instance().get<conf::DisplacementConfig>(roleState().jostleDisplacementId);
        transition(RoleStateId::Jostled);
        auto& action = motion();
        action.motionName         = role::motionName(RoleStateId::Jostled);
        action.timeMs             = {};
        action.completedLoops     = 0;
        action.completedThisFrame = false;
        action.entryId.clear();
        action.loop               = true;
        action.rate               = conf::kWalkScaleTime;
        action.playing            = true;
        if (hasHorizontalVelocity(data))
        {
            auto& transform = m_world.ecs().get<TransformComponent>(m_entity);
            transform.towardX = -transform.towardX;
        }
        displacement::rules::set(m_world, m_entity, roleState().jostleDisplacementId);
    }

    // 自然制动才翻转移动方向，外部重置曲线时直接结束挤开。
    void updateJostle(Fixed dtMs)
    {
        const auto& disp = displacementState();
        if (!disp.brake && disp.curveId != -1)
        {
            roleState().stateMs += dtMs;
            return;
        }
        if (disp.brake)
        {
            const auto& data = conf::Config::instance().get<conf::DisplacementConfig>(roleState().jostleDisplacementId);
            if (hasHorizontalVelocity(data))
            {
                auto& transform = m_world.ecs().get<TransformComponent>(m_entity);
                transform.vectorX = -transform.vectorX;
            }
        }
        cancelJostle();
        transition(RoleStateId::Idle);
        playIdle(motion());
    }

    // 进行中的挤开不重复接收请求。普通移动在转换帧清速度，下一帧再按意图驱动。
    void advanceMovement(Fixed dtMs)
    {
        const auto& state = roleState();
        if (state.state == RoleStateId::Jostled)
        {
            updateJostle(dtMs);
            return;
        }
        if (state.jostleDisplacementId != -1)
        {
            enterJostle();
            return;
        }
        const auto& intent = m_world.ecs().get<IntentComponent>(m_entity);
        const RoleStateId next = role::rules::locomotionState(state.state, intent.move.mode);
        if (next != state.state)
        {
            transition(next);
            auto& action = motion();
            action.motionName = role::motionName(next);
            action.timeMs     = {};
            action.loop       = true;
            action.playing    = true;
            action.rate       = next == RoleStateId::Walk ? conf::kWalkScaleTime
                                  : next == RoleStateId::Run ? conf::kRunScaleTime
                                                            : conf::kIdleScaleTime;
            displacementState().velocity = {};
        }
        else
            roleState().stateMs += dtMs;
        if (roleState().state == RoleStateId::Idle && motion().motionName == role::motionName(RoleStateId::HitSwitch))
            playIdle(motion());
    }
};
}  // namespace

// 仅推进组件齐备且更新未受阻的活动角色。
void runRoleFsm(World& world)
{
    const Fixed dtMs = world.ecs().singleton<WorldClock>().dtMs;
    world.ecs().each<RoleStateComponent, IntentComponent, MotionStateComponent, DisplacementComponent, SkillCastComponent, HitStateComponent, IdentityComponent>(
        [&](Entity entity, RoleStateComponent&, const IntentComponent&, MotionStateComponent&, DisplacementComponent&,
            SkillCastComponent&, HitStateComponent&, const IdentityComponent&) {
            if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
                return;
            if (room::rules::roleUpdatesBlocked(world, entity))
                return;
            RoleStateMachine(world, entity).advance(dtMs);
        });
}
}  // namespace mugen::sim
