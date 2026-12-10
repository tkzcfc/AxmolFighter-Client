#include "InkScreenPresenter.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/render/spine/MgSkeletonAnimation.h"

#    include <algorithm>

NS_MG_BEGIN

namespace
{
// 动画名属于演出约定，不根据内容编号选择或替换动画。
const std::string kInkAnimation = "animation";
}  // namespace

InkScreenPresenter::InkScreenPresenter(ax::Node& screenRoot) : m_root(screenRoot)
{
    m_root.retain();
}

InkScreenPresenter::~InkScreenPresenter()
{
    clear();
    m_root.release();
}

void InkScreenPresenter::consume(const sim::InkScreen& event)
{
    if (event.spineId <= 0)
    {
        MG_LOG_E("InkScreenPresenter: invalid spine resource {}", event.spineId);
        return;
    }

    auto* node = MgSkeletonAnimation::createFromCache(event.spineId);
    if (!node)
    {
        MG_LOG_E("InkScreenPresenter: failed to load spine {}", event.spineId);
        return;
    }
    if (!node->findAnimation(kInkAnimation))
    {
        MG_LOG_E("InkScreenPresenter: animation '{}' missing for spine {}", kInkAnimation, event.spineId);
        return;
    }
    node->setAutoUpdate(false);
    node->setTimeScale(1.0f);
    if (!node->setAnimation(0, kInkAnimation, false))
    {
        MG_LOG_E("InkScreenPresenter: failed to play animation '{}' for spine {}", kInkAnimation, event.spineId);
        return;
    }

    // 候选资源与轨道已成功建立，失败请求始终保留原发生及其播放进度。
    clear();
    m_generation = std::make_shared<char>(0);
    m_complete = std::make_shared<bool>(false);
    const std::weak_ptr<char> generation = m_generation;
    const std::weak_ptr<bool> complete = m_complete;
    node->setCompleteListener([generation, complete](const MgTrackEntry& entry) {
        if (generation.expired() || entry.trackIndex() != 0)
            return;
        if (const auto flag = complete.lock())
            *flag = true;
    });
    m_node = node;
    m_node->retain();
    m_node->setName("ink_screen");
    m_node->setPosition(viewportCenter());
    m_root.addChild(m_node);
    // 初次可见必须已经求出零时刻姿态，完成通知也只标记、不摘除节点。
    m_node->update(0.0f);
}

void InkScreenPresenter::update(float renderDelta)
{
    if (!m_node)
        return;
    m_node->setPosition(viewportCenter());
    if (!*m_complete)
        m_node->update(std::max(0.0f, renderDelta));
    // 完成回调和骨架求姿态均已返回，才允许拆除监听、轨道与节点引用。
    if (*m_complete)
        clear();
}

void InkScreenPresenter::clear()
{
    m_generation.reset();
    m_complete.reset();
    if (!m_node)
        return;
    m_node->setCompleteListener(nullptr);
    m_node->clearTracks();
    m_node->removeFromParent();
    m_node->release();
    m_node = nullptr;
}

ax::Vec2 InkScreenPresenter::viewportCenter() const
{
    const auto* director = ax::Director::getInstance();
    const ax::Vec2 origin = director->getVisibleOrigin();
    const ax::Size size = director->getVisibleSize();
    return m_root.convertToNodeSpace({origin.x + size.width * 0.5f, origin.y + size.height * 0.5f});
}

NS_MG_END

#endif  // RUNTIME_IN_AXMOL
