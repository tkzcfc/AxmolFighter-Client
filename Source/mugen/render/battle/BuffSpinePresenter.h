#pragma once

#include "mugen/core/StdC.h"
#include "mugen/sim/present/PresentationEvent.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/render/spine/MgSkeletonAnimation.h"

#    include <cstdint>
#    include <map>
#    include <memory>
#    include <vector>

NS_MG_BEGIN

// 角色节点下的 Buff Spine 表现。每个实体序号独立持有一个骨架。
class BuffSpinePresenter final
{
public:
    // 创建空的 Buff 表现管理器。
    BuffSpinePresenter() = default;
    // 释放全部骨架和完成回调。
    ~BuffSpinePresenter();
    // 实例持有独立骨架与回调，不允许复制。
    BuffSpinePresenter(const BuffSpinePresenter&) = delete;
    BuffSpinePresenter& operator=(const BuffSpinePresenter&) = delete;
    // 消费去重后的 Buff 表现事件；资源、角色或挂载节点缺失时忽略事件。
    void consume(const sim::PresentationEvent& event, int32_t roleId, ax::Node* frontHost, ax::Node* backHost);
    // 从当前公开事实恢复单个角色的显示；不改写现有动画进度。
    void reconcileEntity(Entity entity, int32_t roleId, ax::Node* frontHost, ax::Node* backHost,
                         const std::vector<sim::BuffSpine>& buffs);
    // 推进所有已挂载 Buff 骨架，并清理已脱离角色节点的实例。
    void present(float renderDelta);
    // 清除一个实体的全部 Buff 骨架。
    void remove(uint32_t entityValue);
    // 清除一个实体的一个 Buff 实例。
    void remove(uint32_t entityValue, uint64_t serial);
    // 清除全部 Buff 骨架。
    void clear();

private:
    // 实例键使用实体句柄值和 Buff serial，避免同一角色的重复层互相覆盖。
    struct BuffKey
    {
        // 所属实体值。
        uint32_t entityValue = 0;
        // Buff 实例序号。
        uint64_t serial      = 0;

        bool operator<(const BuffKey& other) const
        {
            return entityValue < other.entityValue ||
                   (entityValue == other.entityValue && serial < other.serial);
        }
    };

    // 一个 Buff Spine 的节点和当前阶段。
    struct BuffItem
    {
        // Buff 骨架节点。
        MgSkeletonAnimation* node = nullptr;
        // 前后附着锚点。
        ax::Node* host             = nullptr;
        // 当前播放阶段。
        int32_t stage              = 0;
        // 当前骨架资源 id。
        int32_t spineId            = 0;
        // 当前 Buff 配置 id。
        int32_t buffId             = 0;
        // 单次阶段动画已完成。
        bool completed             = false;
        // appear 完成后是否进入 continue。
        bool continueAfterAppear  = false;
    };

    // 按阶段切换 Spine 动画；动画缺失时返回 false。
    bool play(BuffKey key, const char* animation, bool loop);
    // 处理一次性动画结束。
    void onComplete(BuffKey key);
    // 移除一个已经找到的实例。
    void erase(std::map<BuffKey, BuffItem>::iterator it);
    // 用资源配置中的二维数组读取偏移分量。
    static float offsetAxis(const std::vector<int32_t>& values, size_t index);

    // 所有活动 Buff Spine，按稳定实例键排序。
    std::map<BuffKey, BuffItem> m_items;
    // 骨架完成回调的生命周期令牌。
    std::shared_ptr<char> m_lifeToken = std::make_shared<char>(0);
};

NS_MG_END

#endif
