#pragma once
#include "mugen/core/ecs/Entity.h"
#include "mugen/core/math/FixedVec2.h"
#include "mugen/core/reflect/Reflect.h"
#include "mugen/sim/input/InputTypes.h"
#include "mugen/sim/room/PortalDenialReason.h"
#include <cstdint>
#include <map>
#include <string>
#include <variant>
#include <vector>

namespace mugen::sim
{
// 表现层看到的实体种类。数值与生成种类对齐，避免本头依赖事实事件定义。
enum class PresentEntityKind : uint8_t
{
    // 角色。
    Role = 0,
    // 特效。
    Effect = 1,
    // 障碍。
    Obstacle = 2,
    // 物品。
    Goods = 3,
    // 传送门。
    Portal = 4
};

// 音效播放或停止通知。
struct Sound
{
    // 音效配置标识。
    int32_t id = 0;
    // 供表现层自行挑选的候选音效。
    std::vector<int32_t> candidates;
    // 是否停止循环音效。
    bool stopLoop = false;
    // 关联的动作标识。
    int32_t actionId = -1;
    MG_REFLECT(Sound, id, candidates, stopLoop, actionId)
};

// 镜头震动参数。
struct CameraShake
{
    // 震动强度。
    Fixed strength;
    // 震动持续毫秒。
    Fixed durationMs;
    // 目标镜头标识。
    int32_t cameraId = -1;
    MG_REFLECT(CameraShake, strength, durationMs, cameraId)
};

// 全屏骨骼特效。
struct DisplaySpine
{
    // 特效配置标识。
    int32_t id = 0;
    // 特效分组参数。
    std::vector<std::vector<int32_t>> groups;
    MG_REFLECT(DisplaySpine, id, groups)
};

// 伤害或治疗漂字。
struct HurtNumber
{
    // 显示的数值；正为伤害，负为治疗。
    int64_t value = 0;
    // 本次伤害是否暴击。
    bool critical = false;
    // 是否携带命中接触点。
    bool hasContact = false;
    // 命中接触点（屏幕平面：横向与高度加纵深）。
    FixedVec2 contact;
    MG_REFLECT(HurtNumber, value, critical, hasContact, contact)
};

// 残影开关通知，持续状态由实体视图提供。
struct Ghost
{
    // 残影持续毫秒；负一表示开始，零表示停止。
    Fixed durationMs;
    MG_REFLECT(Ghost, durationMs)
};

// 对话气泡。
struct Bubble
{
    // 气泡配置标识。
    int32_t id = 0;
    MG_REFLECT(Bubble, id)
};

// 漂字提示。渲染支持 MISS、DODGE、BIND、CRITICAL、EXTRA、FLASH、ICE、INTROSPECTION、POISON、CORROSION、STUN。
struct HurtNumberTips
{
    // 渲染资源标记。
    std::string text;
    MG_REFLECT(HurtNumberTips, text)
};

// 战斗提示（text_fighttips）。
struct FightTip
{
    // 战斗提示配置标识。
    int32_t fightTipsId = 0;
    MG_REFLECT(FightTip, fightTipsId)
};

// 房间场景名（text_name）。
struct SceneTitle
{
    // 名称文本配置标识。
    int32_t nameTextId = 0;
    MG_REFLECT(SceneTitle, nameTextId)
};

// 传送被拒绝的提示（text_content）。
struct PortalDenied
{
    // 拒绝原因。
    PortalDenialReason reason = PortalDenialReason::KeyShortage;
    // 内容文本配置标识。
    int32_t contentTextId = 0;
    // 触发拒绝的传送门句柄。
    Entity portalEntity{};
    MG_REFLECT(PortalDenied, reason, contentTextId, portalEntity)
};

// 墨汁遮屏效果，仅在施加时发出。
struct InkScreen
{
    // 骨骼资源标识。
    int32_t spineId = 0;
    MG_REFLECT(InkScreen, spineId)
};

// 房间状态变更。
struct RoomStateChanged
{
    // 新的房间状态值。
    int32_t state = 0;
    MG_REFLECT(RoomStateChanged, state)
};

// 房间胜利。
struct Victory
{
    // 产生结果的房间标识。
    int32_t roomId = 0;
    MG_REFLECT(Victory, roomId)
};

// 房间失败。
struct Failure
{
    // 产生结果的房间标识。
    int32_t roomId = 0;
    MG_REFLECT(Failure, roomId)
};

// 角色因死亡动作结束而离场的通知。
struct RoleDeath
{
    // 死亡角色的配置标识。
    int32_t roleId = 0;
    MG_REFLECT(RoleDeath, roleId)
};

// 进入或退出受击状态时的亮度变化。
struct RoleIntensity
{
    // 亮度倍率，正常显示为一。
    Fixed value = "1"_fx;
    MG_REFLECT(RoleIntensity, value)
};

// 白帧保护开关通知，当前描边来源由实体视图提供。
struct WhiteFrame
{
    // 是否显示保护效果。
    bool enabled = false;
    MG_REFLECT(WhiteFrame, enabled)
};

// Buff 骨骼阶段事件：一出现、二持续、三消失、零删除。
struct BuffSpine
{
    // 实例序号。
    uint64_t serial = 0;
    // 骨骼资源标识。
    int32_t spineId = -1;
    // 播放阶段。
    int32_t stage = 0;
    // 配置来源，供表现层读偏移与层级。
    int32_t buffId = -1;
    MG_REFLECT(BuffSpine, serial, spineId, stage, buffId)
};

// 房间警告，首领警告的阻塞时长由逻辑帧决定。
struct RoomWarning
{
    // 警告资源编号。
    int32_t id = 0;
    // 是否为首领警告。
    bool boss = false;
    MG_REFLECT(RoomWarning, id, boss)
};

// 决斗回合结束原因。
enum class PvpRoundEndReason : int32_t
{
    // 一方阵营被击倒清空。
    Ko = 0,
    // 决斗限时到达。
    Timeout = 1
};

// 决斗回合结束通知。
struct PvpRoundEnd
{
    // 获胜阵营位；零表示平局。
    int32_t winnerCamp = 0;
    // 结束原因。
    PvpRoundEndReason reason = PvpRoundEndReason::Ko;
    // 各阵营剩余生命比例。
    std::map<int32_t, Fixed> hpRatios;
    MG_REFLECT(PvpRoundEnd, winnerCamp, reason, hpRatios)
};

// 实体已生成。
struct EntitySpawned
{
    // 实体种类。
    PresentEntityKind kind = PresentEntityKind::Role;
    // 配置标识。
    int32_t configId = 0;
    MG_REFLECT(EntitySpawned, kind, configId)
};

// 实体离场通知，实际回收可晚于事件生成。
struct EntityDespawned
{
    // 实体种类。
    PresentEntityKind kind = PresentEntityKind::Role;
    // 配置标识。
    int32_t configId = 0;
    MG_REFLECT(EntityDespawned, kind, configId)
};

// 变身时旧实体与新实体的显示切换。
struct TransformSwap
{
    // 旧实体。
    Entity oldEntity;
    // 新实体。
    Entity newEntity;
    MG_REFLECT(TransformSwap, oldEntity, newEntity)
};

// 隐身开关通知。
struct StealthView
{
    // 是否启用隐身视图。
    bool enabled = false;
    MG_REFLECT(StealthView, enabled)
};

// 霸体描边开关通知，当前描边来源由实体视图提供。
struct SuperArmorBorder
{
    // 是否显示描边。
    bool enabled = false;
    MG_REFLECT(SuperArmorBorder, enabled)
};

// 玩家按下已映射但当前不可施放的技能后的表现事实。
struct CastRejected
{
    // 触发拒绝反馈的逻辑输入键。
    InputKey key = InputKey::None;
    MG_REFLECT(CastRejected, key)
};

// 每次直接命中都通知受击者，包括零伤害命中。
struct HitImpact
{
    // 本次命中是否暴击。
    bool critical = false;
    MG_REFLECT(HitImpact, critical)
};

// 快照按备选项顺序编码表现载荷。
using PresentationPayload = std::variant<Sound,
                                         CameraShake,
                                         DisplaySpine,
                                         HurtNumber,
                                         Ghost,
                                         Bubble,
                                         HurtNumberTips,
                                         RoomStateChanged,
                                         Victory,
                                         Failure,
                                         RoleDeath,
                                         RoleIntensity,
                                         WhiteFrame,
                                         BuffSpine,
                                         RoomWarning,
                                         PvpRoundEnd,
                                         EntitySpawned,
                                         EntityDespawned,
                                         TransformSwap,
                                         StealthView,
                                         SuperArmorBorder,
                                         CastRejected,
                                         HitImpact,
                                         FightTip,
                                         SceneTitle,
                                         PortalDenied,
                                         InkScreen>;

// 由逻辑帧产生、仅供表现层消费的事件。
struct PresentationEvent
{
    // 产生事件的逻辑帧。
    uint64_t frame = 0;
    // 事件所属实体。
    Entity entity;
    // 同一帧内的稳定顺序号，每帧从零重计。
    uint64_t ordinal = 0;
    // 当前世界跨帧递增的事件序号。
    uint64_t seq = 0;
    // 事件具体内容。
    PresentationPayload payload;
    MG_REFLECT(PresentationEvent, frame, entity, ordinal, seq, payload)
};

// 表现队列与跨帧序号一同参与世界快照和哈希。
struct PresentationEvents
{
    // 本次生成的事件保留到下一逻辑帧开始。
    std::vector<PresentationEvent> events;
    // 清空事件列表时保留的下一序号。
    uint64_t nextSeq = 0;
    MG_REFLECT(PresentationEvents, events, nextSeq)
};
}  // namespace mugen::sim
