#pragma once

#include "mugen/sim/input/InputSampler.h"

#include "mugen/core/ecs/Entity.h"
#include "mugen/sim/World.h"
#include "mugen/sim/present/PresentationEvent.h"
#include "ui/battle/LocalPresentationBatch.h"

#include <cstdint>
#include <vector>

namespace ax
{
class Node;
}

namespace gameui
{

class BattleTouchInput;

// 联网战斗的延迟概况，供调试面板展示；本地战斗没有。
struct BattleNetInfo
{
    // 到战斗服务器的往返时延与抖动（毫秒，含至多一个服务器 tick 的持有时间）；0 表示尚无样本。
    int64_t m_rttMs = 0;
    int64_t m_jitterMs = 0;
    // 当前自适应输入领先量（帧）与逻辑帧时长（毫秒）。
    uint32_t m_leadFrames = 0;
    uint32_t m_frameMs = 33;
    // 当前本地输入延迟 D（帧）：本地输入晚 D 帧才在本地预测里生效，换取客户端少领先 D 帧。
    uint32_t m_localDelayFrames = 0;
    // 本地输入延迟的控制模式名（"auto" / "forced" / "off"，静态字符串）。
    const char* m_localDelayMode = "auto";
};

class IBattleMode
{
public:
    virtual ~IBattleMode() = default;

    virtual bool init(ax::Node& screenRoot)            = 0;
    virtual void onUpdate(float delta)                 = 0;
    // 地图、相机及首轮角色节点已完成呈现。
    virtual bool presentationReady() const             = 0;
    // 最近一次 present/presentEvents 的批次确认；与资源就绪分离。
    virtual PresentationAck lastPresentationAck() const { return PresentationAck::Preparing; }
    virtual BattleDelivery delivery() const { return {}; }
    virtual bool retryPresentation(uint64_t /*candidate*/) { return false; }
    virtual void acknowledgeReveal(uint64_t /*batch*/) {}
    virtual void setControlsBlocked(bool /*blocked*/) {}
    // 至少成功确认过一次完整目的地批次。
    virtual bool hasPublishedPresentation() const { return false; }
    // 已发布房间在 Preparing / Failed 期间冻结操作输入。
    virtual bool gameplayControlsFrozen() const { return false; }
    // HUD 只读最近一次 Presented 的世界副本；每次 Presented（含普通 tick）都更新。模拟与控制仍用 world()。
    virtual const mugen::sim::World& hudWorld() const { return world(); }
    virtual mugen::Entity hudLocalPlayer() const { return localPlayer(); }
    // 逻辑按键按下/松开（键盘与触屏按钮同一通路，按来源聚合）。
    virtual void setKey(mugen::sim::InputKey key, bool down,
                        mugen::sim::InputSource source = mugen::sim::InputSource::Keyboard,
                        uint32_t physicalId            = 0) = 0;
    // 方向键按下/松开（键盘方向键与虚拟摇杆同一通路，按来源聚合）。
    virtual void setDirectionKey(mugen::sim::DirectionKey key, bool down,
                                 mugen::sim::InputSource source = mugen::sim::InputSource::Keyboard,
                                 uint32_t physicalId            = 0) = 0;
    // 本地采样器，供焦点丢失时统一释放。
    virtual mugen::sim::InputSampler& sampler() = 0;
    // HUD 与生产者共享触屏所有权及警告取消边界。
    virtual BattleTouchInput& touchInput() = 0;
    virtual void onExit() {}

    // 战斗文本的只读渲染时代次；接收方据此清除上一入口的活动文本。
    virtual std::uint64_t textEpoch() const noexcept = 0;
    // 转交已接受的文本事件；揭盖前为空且不触碰表现层待交付队列。
    virtual std::vector<mugen::sim::PresentationEvent> takeTextBatch() = 0;
    // 仅加载揭盖后允许 HUD 排空并推进战斗文本。
    virtual bool textPresentationRevealed() const noexcept = 0;
    // 只由 GameScreen 的实际加载揭盖回调转发。
    virtual void onLoadingRevealed() = 0;

    // 本地玩家实体（HUD 状态读取与镜头跟随）。
    virtual mugen::Entity localPlayer() const { return {}; }
    // 最近一次受到伤害数字的非英雄目标（HUD 目标血条），无则返回空实体。
    virtual mugen::Entity lastHurtTarget() const { return {}; }
    // 只读访问战斗世界（HUD 读取状态）。
    virtual const mugen::sim::World& world() const = 0;
    // 联网模式填充延迟概况并返回 true；本地模式返回 false。
    virtual bool netInfo(BattleNetInfo& /*out*/) const { return false; }
    // 暂停本地推进；仅本地模式支持，联网模式默认无操作。
    virtual void setPaused(bool /*paused*/) {}
    // 自动战斗开关；仅本地模式支持，联网模式默认不支持且无操作。
    virtual bool isAutoFightSupported() const { return false; }
    // 开启即（重新）武装本地自动战斗，关闭立即交还控制权。
    virtual void setAutoFightEnabled(bool /*enabled*/) {}
    // 自动开关在临时手动接管期间仍保持开启，HUD 逐帧查询。
    virtual bool isAutoFightEnabled() const { return false; }
};

}  // namespace gameui
