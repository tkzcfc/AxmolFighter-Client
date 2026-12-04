#include "DisplaySpinePresenter.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/render/spine/MgSkeletonAnimation.h"

#    include <algorithm>

NS_MG_BEGIN

namespace
{
// 演出资源约定的单次播放轨道，不按资源编号选择动画。
const std::string kDisplayAnimation = "animation";
}  // namespace

DisplaySpinePresenter::DisplaySpinePresenter(ax::Node& screenRoot) : m_root(screenRoot)
{
    m_root.retain();
}

DisplaySpinePresenter::~DisplaySpinePresenter()
{
    clear();
    m_root.release();
}

void DisplaySpinePresenter::consume(const sim::DisplaySpine& event)
{
    clear();
    m_groups = event.groups;
    m_generation = std::make_shared<char>(0);
    startNextGroup();
}

void DisplaySpinePresenter::update(float delta)
{
    const ax::Vec2 center = viewportCenter();
    for (const Instance& instance : m_active)
    {
        instance.node->setPosition(center);
        if (!*instance.complete)
            instance.node->update(std::max(0.0f, delta));
    }

    // 等整组求姿态结束后回收，避免在 Spine 回调栈内释放节点。
    for (auto it = m_active.begin(); it != m_active.end();)
    {
        if (*it->complete)
        {
            it->complete.reset();
            releaseNode(it->node);
            it = m_active.erase(it);
        }
        else
            ++it;
    }
    if (m_active.empty())
        startNextGroup();
}

void DisplaySpinePresenter::clear()
{
    m_generation.reset();
    for (Instance& instance : m_active)
    {
        instance.complete.reset();
        releaseNode(instance.node);
    }
    m_active.clear();
    m_groups.clear();
    m_nextGroup = 0;
}

void DisplaySpinePresenter::startNextGroup()
{
    while (m_nextGroup < m_groups.size())
    {
        const auto& group = m_groups[m_nextGroup++];
        const ax::Vec2 center = viewportCenter();
        for (const int32_t spineId : group)
        {
            if (spineId == -1)
                continue;

            // 通过资源 ID 加载，沿用资源表的 authored scale 与共享缓存。
            auto* node = MgSkeletonAnimation::createFromCache(spineId);
            if (!node)
            {
                MG_LOG_E("DisplaySpinePresenter: failed to load spine {}", spineId);
                clear();
                return;
            }
            if (!node->findAnimation(kDisplayAnimation))
            {
                MG_LOG_E("DisplaySpinePresenter: animation '{}' missing for spine {}", kDisplayAnimation, spineId);
                clear();
                return;
            }
            node->setAutoUpdate(false);
            node->setTimeScale(1.0f);
            if (!node->setAnimation(0, kDisplayAnimation, false))
            {
                MG_LOG_E("DisplaySpinePresenter: failed to play animation '{}' for spine {}", kDisplayAnimation,
                         spineId);
                clear();
                return;
            }

            const auto complete = std::make_shared<bool>(false);
            const std::weak_ptr<bool> weakComplete = complete;
            const std::weak_ptr<char> generation = m_generation;
            node->setCompleteListener([generation, weakComplete](const MgTrackEntry& entry) {
                if (generation.expired() || entry.trackIndex() != 0)
                    return;
                if (const auto flag = weakComplete.lock())
                    *flag = true;
            });
            node->retain();
            node->setName("display_spine");
            node->setPosition(center);
            m_root.addChild(node);
            m_active.push_back({node, complete});
        }
        if (!m_active.empty())
        {
            // 全组同时从零开始；初始化姿态也只设置完成标记。
            for (const Instance& instance : m_active)
                instance.node->update(0.0f);
            return;
        }
    }
    clear();
}

ax::Vec2 DisplaySpinePresenter::viewportCenter() const
{
    const auto* director = ax::Director::getInstance();
    const ax::Vec2 origin = director->getVisibleOrigin();
    const ax::Size size = director->getVisibleSize();
    return m_root.convertToNodeSpace({origin.x + size.width * 0.5f, origin.y + size.height * 0.5f});
}

void DisplaySpinePresenter::releaseNode(MgSkeletonAnimation* node)
{
    node->setCompleteListener(nullptr);
    node->clearTracks();
    node->removeFromParent();
    node->release();
}

NS_MG_END

#endif  // RUNTIME_IN_AXMOL
