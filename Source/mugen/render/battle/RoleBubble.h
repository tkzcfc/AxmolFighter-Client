#pragma once

#include "mugen/core/StdC.h"
#include "mugen/sim/World.h"
#include "mugen/sim/present/PresentationEvent.h"
#include "mugen/sim/view/WorldView.h"

#ifdef RUNTIME_IN_AXMOL

#    include <cstdint>
#    include <map>
#    include <string>
#    include <utility>
#    include <vector>

NS_MG_BEGIN

// 角色喊招气泡：按事件 id 读取业务文本并使用角色专属锚点。
class RoleBubble
{
public:
    // 在战斗世界层创建独立气泡根节点。
    explicit RoleBubble(ax::Node& root);
    // 根据喊招事件读取角色位置与对话文案，并启动一次演出。
    void consume(const sim::PresentationEvent& event, sim::World& world);
    // 跟随活动角色、推进显示动画并在实体离场时回收。
    void update(const sim::World& world, float delta, const ax::Node& entityLayer);
    // 摘除活动气泡、图像和文字节点。
    void clear();

private:
    // 单个角色当前显示的喊招气泡。
    struct Item
    {
        // 当前气泡所属实体。
        Entity entity;
        // 气泡背景图。
        ax::Sprite* background = nullptr;
        // 不镜像的气泡文本。
        ax::Label* label = nullptr;
        // 当前动画已播放秒数。
        float elapsed = 0.0f;
        // 生命周期总秒数。
        float duration = 1.0f;
        // 角色配置标识。
        int32_t roleId = 0;
        // 本次使用的普通对白位置槽。
        size_t positionIndex = 0;
        // 创建顺序，用于容量上限时先回收最早气泡。
        uint64_t order = 0;
    };

    // 读取技能对话文本；缺失项返回空，不伪造对白。
    static std::string loadText(int32_t dialogId);
    // 创建或更新实体的气泡显示节点。
    void show(const sim::PresentationEvent& event, sim::World& world, int32_t dialogId);
    // 移除指定角色在某个位置的旧喊招气泡。
    void removePosition(uint32_t entityValue, size_t index);
    // 移除指定角色的全部喊招气泡。
    void remove(uint32_t entityValue);
    // 没有活动气泡时回收该角色的位置轮转状态。
    void prunePosition(uint32_t entityValue);
    // 移除最早创建的活动气泡。
    void removeOldest();

    ax::Node& m_root;
    std::map<std::pair<uint32_t, size_t>, Item> m_items;
    std::map<uint32_t, size_t> m_nextPosition;
    std::vector<sim::VisualEntityView> m_visuals;
    // 下一个气泡的创建顺序。
    uint64_t m_nextOrder = 0;
};

NS_MG_END

#endif
