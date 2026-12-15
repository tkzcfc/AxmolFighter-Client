#pragma once

#include "mugen/core/StdC.h"
#include "mugen/sim/view/WorldView.h"

#ifdef RUNTIME_IN_AXMOL
#    include <map>
#    include <vector>

NS_MG_BEGIN

// 残影使用未叠加身体偏移或抖动的预测坐标，坐标位于身体所属 tier。
struct GhostPlacement
{
    ax::Vec2 position;      // 已插值的 (x, y + z)。
    float depth = 0.0f;     // 已插值的 z，决定独立残影的绘制顺序。
    float towardX = 1.0f;  // 唯一一次水平镜像。
};

// 从已插值的显示节点捕获轮廓与残影，所有计时和纹理均属于表现层。
class AvatarVisualEffects
{
public:
    // 同身份前向换房时暂存采样相位，等候选首次核对残影开关。
    void takeGhostPhaseFrom(uint32_t entity, const AvatarVisualEffects& source);
    // 核对权威开关；关闭和再次开启均保留距下一次采样的相位。
    void setGhostActive(uint32_t entity, bool active);
    // 设置后续残影的 0–255 RGB；未提供时使用白色，已发射画布保持生成时颜色。
    void setGhostColor(uint32_t entity, const ax::Color3B& color);
    // 当前 Buff 事实拥有共享描边画布；重叠交接不重播同样式的开场。
    void setProtectionOutline(uint32_t entity, const sim::ProtectionOutlineView& outline);
    // 推进现有残影淡出。
    void update(float delta);
    // 未启用表现的实体无需查询骨架包围盒。
    bool active(uint32_t entity) const;
    // 捕获当前姿态；Avatar 描边与残影只采样身体及嫁接内容。
    void present(uint32_t entity, ax::Node& node, const ax::Rect& bounds,
                 const GhostPlacement& ghostPlacement, bool ghostSamplingPaused, float delta);
    // 清理实体的持续表现；已发出的残影继续自然淡出。
    void erase(uint32_t entity);
    // 城镇预算撤回时连同独立父层中的已发射残影一起释放。
    void suppress(uint32_t entity);
    // 换图或销毁时释放全部画布。
    void clear();
    // 释放旧父层画布；连续换图保留渲染时钟，回退后从当前事实重新建立时钟。
    void releaseMapNodes(bool preserveContinuousIntent);

private:
    // 每个有持续表现的实体状态。
    struct State
    {
        // 当前公开视图要求残影持续开启。
        bool ghostActive = false;
        // 交接早于候选视图，首次核对时若未开启则丢弃旧相位。
        bool ghostPhasePending = false;
        // 距下一次采样的秒数。
        float ghostInterval = 0.0f;
        // 下一次采样使用的颜色，只在新画布创建时复制到独占材质。
        ax::Color3B ghostColor = ax::Color3B::WHITE;
        // 当前有效描边来源及共享画布样式。
        sim::ProtectionOutlineView outline;
        // 当前连续描边经过的渲染秒数，不受动作冻结影响。
        float outlineTime = 0.0f;
        // 双色闪烁的计时与交替方向；首个阈值仍显示背景色。
        float blinkTime = 0.0f;
        bool blinkAlternation = false;
        bool borderGold = false;
        // 霸体复用的离屏画布，由显示树持有。
        ax::RenderTexture* canvas = nullptr;
        // 已分配的画布尺寸，只在姿态超出尺寸时扩容。
        ax::Size canvasSize;
    };

    // 已捕获的残影及其剩余淡出秒数。
    struct Trail
    {
        uint32_t entity = 0;  // 已发射残影的来源，便于按预算立即清理。
        ax::RenderTexture* canvas = nullptr;
        float remaining = 0.5f;
    };

    // origin 为画布内身体脚底；两个效果都持有源拥有者至帧尾。
    static void capture(ax::RenderTexture& canvas, ax::Node& node, const ax::Vec2& origin);
    // 同步画布的父层、位置、镜像和层内深度。
    static void place(ax::RenderTexture& canvas, ax::Node& node, const ax::Vec2& origin, float scale);
    // 仅为启用效果的实体保留状态。
    std::map<uint32_t, State> m_states;
    // 发射后的残影独立于实体生命周期。
    std::vector<Trail> m_trails;
};

NS_MG_END
#endif
