#pragma once

#include "mugen/core/math/Fixed.h"
#include "mugen/sim/input/InputTypes.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace gameui
{

// 控制器把 picker 弱句柄转换为本次选择的值身份；这里不保存任何强生命周期令牌。
// 同次选择以 occurrence 的 owner_before 等价关系、摆放槽和 npcId 核对原弱句柄。
// 替换选择时分配新代数；不能只凭槽或 npcId 给新 occurrence 沿用旧代数。
struct TownNpcIdentity
{
    // 非零控制器选择代数；字段名不表示 picker 提供数值 generation。
    uint64_t presenterGeneration = 0;
    // picker 的非负 int32 槽位经调用者校验后转换。
    size_t placementSlot         = 0;
    int32_t npcId                 = 0;

    bool operator==(const TownNpcIdentity&) const = default;
};

// 地面坐标；z 是纵深，不能用屏幕 y 或角色高度代替。
struct TownGroundPoint
{
    mugen::Fixed x;
    mugen::Fixed z;

    bool operator==(const TownGroundPoint&) const = default;
};

// 只描述界面拥有的接近生命周期，不进入世界快照。
enum class TownNpcApproachPhase : uint8_t
{
    Idle,
    // 停步后经过三个已完成的 30Hz 帧，即 0.1 秒。
    RestartDelay,
    Approaching,
    // 真实接触立即停步，再等待十五个已完成的 30Hz 帧，即 0.5 秒。
    Settling,
    Ready,
    // 路线耗尽但未接触，或移动无法继续；不会产生对话就绪。
    Unreached,
};

// 点击时的独立值快照；偏移由界面随机源提供，两轴均须在 [-5, 5] 内。
struct TownNpcApproachStart
{
    TownNpcIdentity target;
    TownGroundPoint heroPosition;
    TownGroundPoint authoredPosition;
    TownGroundPoint offset;
    // 已完成的 30Hz 逻辑帧，不是绘制次数。
    uint64_t logicFrame = 0;
};

// 每个逻辑步使用当前事实重新转向；接触发生后可在同一帧再次调用以立即停步。
struct TownNpcApproachStep
{
    uint64_t logicFrame = 0;
    TownGroundPoint heroPosition;
    // 下一普通 Run 逻辑步的轴向最大位移，z 已乘实际纵深倍率。
    // 使用单个逻辑步的值，不能乘一帧绘制内补跑的逻辑步数。
    TownGroundPoint maxLogicStep;
    // 调用者每次重新解析原 picker 弱句柄，仍有效才映射到本次选择代数。
    // occurrence 过期、槽失效或身份变化时传空；包括 Settling/Ready，读取就绪前也要解析。
    std::optional<TownNpcIdentity> resolvedTarget;
    // 仅由实际多边形交叠和纵深接触产生；距离接近不能填写此字段。
    // 接触句柄须先以 occurrence owner identity 和槽核对，再映射到相同选择代数。
    std::optional<TownNpcIdentity> contact;
};

// 只输出普通方向意图，不持有 World、实体、随机源或延迟回调。
class TownNpcApproach
{
public:
    // 替换旧选择并排入 Neutral；非法身份或偏移返回 false，旧就绪同样失效。
    bool start(const TownNpcApproachStart& request);
    // 每个待组合输入的逻辑步调用一次；重复帧不推进计时，但仍处理接触和失效。
    void update(const TownNpcApproachStep& step);
    // 手动操作、离场、失焦、传送或纠偏均由调用者映射到此入口。
    void cancel();

    // 调用者将方向组合进现有 PlayerInput。取消后即使 active 为假也必须取出 Neutral。
    // 未消费的 Neutral 优先于之后的移动，避免慢绘制吞掉停止意图。
    std::optional<mugen::sim::InputDirection> takeMoveIntent();
    // 一次生命周期只取出一次；start/cancel/目标失效均清除尚未取出的就绪。
    std::optional<TownNpcIdentity> takeReady();

    TownNpcApproachPhase phase() const { return m_phase; }
    const std::optional<TownNpcIdentity>& selected() const { return m_selected; }
    bool active() const;
    // 等待对话和已经就绪时只允许 Neutral；显式 cancel 始终有效。
    bool inputLocked() const;

private:
    // 路线最多三个点，容差只来自当前单逻辑步位移。
    void steer(const TownNpcApproachStep& step);
    void queueMove(mugen::sim::InputDirection direction);
    void markUnreached();

    TownNpcApproachPhase m_phase = TownNpcApproachPhase::Idle;
    std::optional<TownNpcIdentity> m_selected;
    std::array<TownGroundPoint, 3> m_waypoints{};
    size_t m_waypointCount = 0;
    size_t m_waypointIndex = 0;
    uint64_t m_phaseFrame  = 0;
    uint64_t m_lastFrame   = 0;
    // 停滞和总时限使不可达目标也有界结束。
    uint64_t m_lastProgressFrame = 0;
    TownGroundPoint m_lastHeroPosition;
    std::optional<mugen::sim::InputDirection> m_moveIntent;
    bool m_readyPending = false;
};

}  // namespace gameui
