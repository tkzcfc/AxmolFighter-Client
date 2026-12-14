// [11.1] PresentationSystem
// 读：WorldClock、实体身份与变换、阵营生命汇总、角色与表现配置
// 写：PresentationEvents（事件列表与跨帧序号）
// 消费：只读 Spawn、State、Hit、Hp、Buff、Cue、Despawn、Room 八类事实队列
// 产生：`PresentationEvent`
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/role/RoleState.h"
#include "mugen/sim/room/CampHealthSummary.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/BuffDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/conf/tables/ActionTables.h"
#include "mugen/conf/tables/EntityTables.h"
#include <string>
#include <utility>
#include <vector>

namespace mugen::sim
{
namespace
{
// 漂字投影将高度与纵深相加，受击者的横向偏移随攻击特效朝向翻转。
FixedVec2 hurtContact(World& world, const HitEvent& ev)
{
    FixedVec2 screen{ev.contact.x, ev.contact.y + ev.contact.z};
    const auto* identity = world.ecs().tryGet<IdentityComponent>(ev.target);
    if (!identity || identity->kind != SpawnKind::Role)
        return screen;
    const auto* row = conf::Config::instance().find<conf::battle::RoleDef>(identity->configId);
    if (!row || row->hurtNumPos.size() < 2)
        return screen;
    Fixed vectorX = Fixed::fromInt(1);
    if (const auto* xf = world.ecs().tryGet<TransformComponent>(ev.effect))
        vectorX = xf->vectorX;
    screen.x -= vectorX * Fixed::fromInt(row->hurtNumPos[0]);
    screen.y += Fixed::fromInt(row->hurtNumPos[1]);
    return screen;
}

// 每次构建只借用当前世界，帧内序号由所有事实队列共享。
class PresentationBuilder
{
public:
    // 跨帧序号随世界快照恢复，构建时无需重置。
    explicit PresentationBuilder(World& world) : m_world(world) {}

    // 调整队列顺序会改变回滚重放时的事件身份。
    void build()
    {
        auto& ecs = m_world.ecs();
        for (const SpawnEvent& ev : ecs.singleton<EventQueue<SpawnEvent>>().items)
            emitSpawn(ev);
        for (const StateEvent& ev : ecs.singleton<EventQueue<StateEvent>>().items)
            emitState(ev);
        for (const HitEvent& ev : ecs.singleton<EventQueue<HitEvent>>().items)
            emitHit(ev);
        for (const HpEvent& ev : ecs.singleton<EventQueue<HpEvent>>().items)
            emitHp(ev);
        for (const BuffEvent& ev : ecs.singleton<EventQueue<BuffEvent>>().items)
            emitBuff(ev);
        for (const CueEvent& ev : ecs.singleton<EventQueue<CueEvent>>().items)
            emitCue(ev);
        for (const DespawnEvent& ev : ecs.singleton<EventQueue<DespawnEvent>>().items)
            emitDespawn(ev);
        for (const RoomEvent& ev : ecs.singleton<EventQueue<RoomEvent>>().items)
            emitRoom(ev);
    }

private:
    // 一条事实可产生零到多条事件，每次发出时才分配两个序号。
    void emit(Entity entity, PresentationPayload payload)
    {
        auto& out = m_world.ecs().singleton<PresentationEvents>();
        out.events.push_back(PresentationEvent{
            m_world.ecs().singleton<WorldClock>().frame,
            entity,
            m_ordinal++,
            out.nextSeq++,
            std::move(payload),
        });
    }

    // 出生事件沿用实体种类与配置编号。
    void emitSpawn(const SpawnEvent& ev)
    {
        emit(ev.entity, EntitySpawned{static_cast<PresentEntityKind>(ev.kind), ev.configId});
    }

    // 先处理受击亮度变化。转入非死亡受击状态时，即使原先已在受击，也可播放音效。
    void emitState(const StateEvent& ev)
    {
        const auto from   = static_cast<RoleStateId>(ev.from);
        const auto to     = static_cast<RoleStateId>(ev.to);
        const bool wasHit = role::isHitState(from);
        const bool nowHit = role::isHitState(to);
        if (!wasHit && nowHit)
            emit(ev.entity, RoleIntensity{"1.3"_fx});
        else if (wasHit && !nowHit)
            emit(ev.entity, RoleIntensity{"1"_fx});

        if (!nowHit || to == RoleStateId::Death)
            return;
        const auto* identity = m_world.ecs().tryGet<IdentityComponent>(ev.entity);
        if (!identity || identity->kind != SpawnKind::Role)
            return;
        const auto* row = conf::Config::instance().find<conf::battle::RoleDef>(identity->configId);
        if (!row || row->soundId.empty())
            return;
        std::vector<int32_t> sounds;
        for (const int32_t id : row->soundId)
            if (id > 0)
                sounds.push_back(id);
        if (!sounds.empty())
            emit(ev.entity, Sound{0, std::move(sounds), false, -1});
    }

    // 直接命中以受击者为事件主体。零伤也有逐击反馈，正伤害才追加漂字。
    void emitHit(const HitEvent& ev)
    {
        if (ev.result == HitResult::Miss)
            emit(ev.target, HurtNumberTips{"MISS"});
        else if (ev.result == HitResult::Evade)
            emit(ev.target, HurtNumberTips{"DODGE"});
        else if (ev.result == HitResult::Hit)
        {
            emit(ev.target, HitImpact{ev.critical});
            if (ev.damage > Fixed{})
                emit(ev.target, HurtNumber{ev.damage.toInt(), ev.critical, true, hurtContact(m_world, ev)});
        }
    }

    // 仅为非零持续伤害和治疗补充漂字，避免直接命中重复显示。
    void emitHp(const HpEvent& ev)
    {
        if (ev.cause != HpCause::Dot && ev.cause != HpCause::Heal)
            return;
        if (ev.delta != Fixed{})
            emit(ev.entity, HurtNumber{(-ev.delta).toInt(), false, false, {}});
    }

    // 没有出现动画时直接持续，没有消失动画时直接移除。
    void emitBuff(const BuffEvent& ev)
    {
        const auto* def = conf::Config::instance().find<conf::battle::BuffDef>(ev.buffId);
        if (!def || def->presentation.spineId <= 0)
            return;
        const int32_t spineId   = def->presentation.spineId;
        const auto& step        = def->presentation.spineStep;
        const bool hasAppear    = !step.empty() && step[0] == 1;
        const bool hasDisappear = step.size() >= 3 && step[2] == 1;
        if (ev.phase == BuffPhase::Added)
            emit(ev.entity, BuffSpine{ev.serial, spineId, hasAppear ? 1 : 2, ev.buffId});
        else if (ev.phase == BuffPhase::Removed)
            emit(ev.entity, BuffSpine{ev.serial, spineId, hasDisappear ? 3 : 0, ev.buffId});
    }

    // Added 也会记录刷新和延迟激活，只有实际生效的提示才触发漂字。
    void emitBuffHurtWord(const CueEvent& ev)
    {
        const auto* def = conf::Config::instance().find<conf::battle::BuffDef>(ev.id);
        if (!def)
            return;
        using conf::battle::BuffHurtWord;
        switch (def->presentation.hurtWord)
        {
        case BuffHurtWord::None:
            break;
        case BuffHurtWord::Stun:
            emit(ev.entity, HurtNumberTips{"STUN"});
            break;
        case BuffHurtWord::Poison:
            emit(ev.entity, HurtNumberTips{"POISON"});
            break;
        case BuffHurtWord::Cold:
            emit(ev.entity, HurtNumberTips{"ICE"});
            break;
        case BuffHurtWord::Durance:
            emit(ev.entity, HurtNumberTips{"BIND"});
            break;
        }
    }

    // 提示按来源实体发出，音效候选保留原顺序供表现层选择。
    void emitCue(const CueEvent& ev)
    {
        switch (ev.kind)
        {
        case CueKind::Sound:
            emit(ev.entity, Sound{ev.id, ev.candidates, ev.stopLoop, ev.param});
            break;
        case CueKind::ShakeScreen:
            if (const auto* cam = conf::Config::instance().find<conf::CameraConfig>(ev.id))
                emit(ev.entity,
                     CameraShake{Fixed::fromInt(cam->amplitudeY), Fixed::fromInt(cam->duration), ev.id});
            break;
        case CueKind::AfterImage:
            emit(ev.entity, Ghost{ev.param != 0 ? "-1"_fx : Fixed{}});
            break;
        case CueKind::FightTip:
            emit(ev.entity, FightTip{ev.id});
            break;
        case CueKind::Dialogue:
            emit(ev.entity, Bubble{ev.id});
            break;
        case CueKind::FullScreen:
            emit(ev.entity, DisplaySpine{ev.id, ev.groups});
            break;
        case CueKind::WhiteFrame:
            emit(ev.entity, WhiteFrame{ev.param != 0});
            break;
        case CueKind::StealthView:
            emit(ev.entity, StealthView{ev.param != 0});
            break;
        case CueKind::SuperArmorOutline:
            emit(ev.entity, SuperArmorBorder{ev.param != 0});
            break;
        case CueKind::TransformSwap:
            emit(ev.entity, TransformSwap{ev.entity, Entity{static_cast<uint32_t>(ev.param)}});
            break;
        case CueKind::InkScreen:
            // 施加时才携带正资源编号，解除时不打断已在播放的墨汁效果。
            if (ev.id > 0)
                emit(ev.entity, InkScreen{ev.id});
            break;
        case CueKind::BuffHurtWord:
            emitBuffHurtWord(ev);
            break;
        case CueKind::CastRejected:
            emit(ev.entity, CastRejected{static_cast<InputKey>(ev.param)});
            break;
        }
    }

    // 停止片段循环音效或通知死亡后，最后发出实体离场事件。
    void emitDespawn(const DespawnEvent& ev)
    {
        if (ev.kind == SpawnKind::Effect && ev.clipId != 0)
            emit(ev.entity, Sound{0, {}, true, ev.clipId});
        if (ev.kind == SpawnKind::Role && ev.reason == DespawnReason::DeathEnd)
            emit(ev.entity, RoleDeath{ev.configId});
        emit(ev.entity, EntityDespawned{static_cast<PresentEntityKind>(ev.kind), ev.configId});
    }

    // 决斗结束时读取当前阵营血量，传送失败时保留触发门的世代句柄。
    void emitRoom(const RoomEvent& ev)
    {
        switch (ev.kind)
        {
        case RoomEventKind::StateChanged:
            emit(ev.entity, RoomStateChanged{ev.payload});
            break;
        case RoomEventKind::Victory:
            emit(ev.entity, Victory{ev.payload});
            break;
        case RoomEventKind::Failure:
            emit(ev.entity, Failure{ev.payload});
            break;
        case RoomEventKind::Warning:
            emit(ev.entity, RoomWarning{ev.payload, ev.param != 0});
            break;
        case RoomEventKind::PvpEnded:
            emit(ev.entity,
                 PvpRoundEnd{ev.payload, static_cast<PvpRoundEndReason>(ev.param),
                             room::queryCampHealthSummary(m_world).ratios});
            break;
        case RoomEventKind::PortalDenied:
        {
            const auto& portal = conf::Config::instance().get<conf::PortalConfig>(ev.payload);
            if (portal.closeSystemPx.size() < 2)
            {
                MG_LOG_E("PortalDenied portal {} closeSystemPx size {} requires 2 entries",
                         ev.payload, portal.closeSystemPx.size());
                MG_ASSERT(portal.closeSystemPx.size() >= 2 && "PortalDenied requires closeSystemPx[1]");
            }
            emit(ev.entity, PortalDenied{ev.reason, portal.closeSystemPx[1], ev.portalEntity});
            break;
        }
        case RoomEventKind::RoomEntered:
        {
            const auto& roomCfg = conf::Config::instance().get<conf::RoomConfig>(ev.payload);
            if (roomCfg.sceneName > 0)
                emit(ev.entity, SceneTitle{roomCfg.sceneName});
            break;
        }
        }
    }

    World& m_world;          // 提供本次事实队列和事件输出。
    uint64_t m_ordinal = 0;  // 本帧下一条表现事件的序号。
};
}  // namespace

// 按本帧事实追加表现事件，原队列留给后续系统读取。
void runPresentation(World& world)
{
    PresentationBuilder(world).build();
}
}  // namespace mugen::sim
