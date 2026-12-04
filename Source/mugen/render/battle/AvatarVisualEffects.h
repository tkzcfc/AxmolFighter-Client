#pragma once

#include "mugen/core/StdC.h"

#ifdef RUNTIME_IN_AXMOL
#    include <map>
#    include <vector>

NS_MG_BEGIN

// 从已插值的显示节点捕获轮廓与残影，所有计时和纹理均属于表现层。
class AvatarVisualEffects
{
public:
    // 负持续时间开启连续残影，零停止采样，正数按秒计时。
    void setGhost(uint32_t entity, float duration);
    // 开启或关闭霸体描边。
    void setSuperArmor(uint32_t entity, bool enabled);
    // 推进现有残影淡出。
    void update(float delta);
    // 未启用表现的实体无需查询骨架包围盒。
    bool active(uint32_t entity) const;
    // 捕获实体当前姿态；bounds 为显示节点的本地骨架包围盒。
    void present(uint32_t entity, ax::Node& node, const ax::Rect& bounds, float delta);
    // 清理实体的持续表现；已发出的残影继续自然淡出。
    void erase(uint32_t entity);
    // 城镇预算撤回时连同独立父层中的已发射残影一起释放。
    void suppress(uint32_t entity);
    // 换图或销毁时释放全部画布。
    void clear();

private:
    // 每个有持续表现的实体状态。
    struct State
    {
        // 残影剩余秒数，负数表示连续采样。
        float ghostDuration = 0.0f;
        // 距下一次采样的秒数。
        float ghostInterval = 0.0f;
        // 是否显示霸体效果。
        bool armor = false;
        // 霸体已播放秒数，决定起始缩放和双色闪烁。
        float armorTime = 0.0f;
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

    // 将节点本地坐标范围画入纹理，不修改节点位置或朝向。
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
