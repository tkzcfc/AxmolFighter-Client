#include "BossWarningPresenter.h"

#ifdef RUNTIME_IN_AXMOL

#    include "FairyGUI.h"
#    include "mugen/render/spine/MgSkeletonAnimation.h"

NS_MG_BEGIN

namespace
{
// 锚点与各骨架均保持单位缩放；资源缩放仅由共享缓存应用一次。
ax::Node& createWarningRoot(ax::Node& parent)
{
    auto* node = ax::Node::create();
    node->setName("bossWarningScreen");
    parent.addChild(node, 2);
    return *node;
}

// 名字只用于区分显示树的三个独立实例。
constexpr std::array<const char*, 3> kTrackNames{
    "boss_warning_back", "boss_warning_boss", "boss_warning_front"};
}  // namespace

BossWarningPresenter::BossWarningPresenter(ax::Node& screenRoot)
    : m_context(screenRoot), m_root(createWarningRoot(screenRoot))
{
    m_context.retain();
    m_root.retain();
}

BossWarningPresenter::~BossWarningPresenter()
{
    clear();
    m_root.removeFromParent();
    m_root.release();
    m_context.release();
}

bool BossWarningPresenter::sameOccurrence(const sim::BossWarningView& view) const
{
    return m_view.present && view.roomId == m_view.roomId && view.startFrame == m_view.startFrame &&
           view.resourceId == m_view.resourceId && view.animation == m_view.animation &&
           view.bossSpineId == m_view.bossSpineId;
}

void BossWarningPresenter::reconcile(const sim::BossWarningView& view)
{
    if (!view.present)
    {
        clear();
        return;
    }
    const bool same = sameOccurrence(view);
    const bool rewind = same && view.elapsedFrames < m_view.elapsedFrames;
    if (!same)
        clear();
    m_view = view;
    placeOverlay();
    if (!same)
    {
        m_generation = std::make_shared<char>(0);
        loadTracks();
    }
    for (auto& track : m_tracks)
        if (track.node)
            applyPose(track, rewind);
}

void BossWarningPresenter::loadTracks()
{
    m_tracks = {{{m_view.resourceId, m_view.animation},
                 {m_view.bossSpineId, "enter"},
                 {m_view.resourceId, "front"}}};
    const std::weak_ptr<char> generation = m_generation;
    for (size_t index = 0; index < m_tracks.size(); ++index)
    {
        MgSkeletonAnimation::createFromCacheAsync(m_tracks[index].resourceId,
            [this, generation, index](MgSkeletonAnimation* node) {
                // 检查令牌必须先于任何 this 访问；过期节点仍由工厂的 autorelease 回收。
                if (generation.expired())
                    return;
                acceptTrack(index, node);
            });
    }
}

void BossWarningPresenter::acceptTrack(size_t index, MgSkeletonAnimation* node)
{
    auto& track = m_tracks[index];
    if (!node)
    {
        MG_LOG_E("BossWarningPresenter: failed to load spine {}", track.resourceId);
        return;
    }
    const auto animation = node->findAnimation(track.animation);
    if (!animation || animation.duration() <= 0.0f)
    {
        MG_LOG_E("BossWarningPresenter: animation '{}' missing or empty for spine {}", track.animation,
                 track.resourceId);
        return;
    }
    node->setAutoUpdate(false);
    node->setTimeScale(1.0f);
    if (!node->setAnimation(0, track.animation, false))
    {
        MG_LOG_E("BossWarningPresenter: failed to play animation '{}' for spine {}", track.animation,
                 track.resourceId);
        return;
    }
    node->keepCurrentTrackAlive(0);
    node->retain();
    node->setName(kTrackNames[index]);
    track.node = node;
    track.durationSeconds = animation.duration();
    // 先求当前姿态和可见性，迟到的已结束轨道不能短暂闪现零帧。
    applyPose(track, false);
    placeOverlay();
    m_root.addChild(node, static_cast<int>(index));
}

void BossWarningPresenter::applyPose(Track& track, bool rewind)
{
    auto& node = *track.node;
    if (rewind)
    {
        node.resetToSetupPose();
        node.setAnimation(0, track.animation, false);
        node.keepCurrentTrackAlive(0);
    }
    const float elapsedSeconds = static_cast<float>(m_view.elapsedFrames) / 30.0f;
    node.seekCurrentTrack(0, elapsedSeconds);
    node.update(0.0f);
    node.setVisible(elapsedSeconds < track.durationSeconds);
}

void BossWarningPresenter::placeOverlay()
{
    auto* uiRoot = fairygui::GRoot::getInstance();
    bool inUiRoot = false;
    bool visible = true;
    for (auto* ancestor = &m_context; ancestor; ancestor = ancestor->getParent())
    {
        visible = visible && ancestor->isVisible();
        if (uiRoot && ancestor == uiRoot->displayObject())
        {
            inUiRoot = true;
            break;
        }
    }
    if (inUiRoot && !m_cover)
    {
        // ScreenManager 的屏幕层与 HUD 层均为根下 sortingOrder=0；覆盖层在它们之上，
        // 仍低于连接遮罩等显式最高优先级层。不安装触摸监听或修改操作状态。
        m_cover = fairygui::GComponent::create();
        m_cover->retain();
        m_cover->name = "bossWarningCover";
        m_cover->setTouchable(false);
        m_cover->setOpaque(false);
        m_cover->setSortingOrder(1);
        uiRoot->addChild(m_cover);
        m_root.removeFromParent();
        m_cover->displayObject()->addChild(&m_root);
    }
    if (m_cover)
        m_cover->setVisible(visible);

    const auto* director = ax::Director::getInstance();
    const ax::Vec2 origin = director->getVisibleOrigin();
    const ax::Size size = director->getVisibleSize();
    m_root.setPosition(m_root.getParent()->convertToNodeSpace({origin.x + size.width * 0.5f, origin.y}));
}

void BossWarningPresenter::clear()
{
    m_generation.reset();
    for (auto& track : m_tracks)
    {
        if (track.node)
        {
            track.node->setCompleteListener(nullptr);
            track.node->clearTracks();
            track.node->removeFromParent();
            track.node->release();
        }
        track = {};
    }
    m_view = {};
    if (m_cover)
    {
        m_root.removeFromParent();
        m_cover->removeFromParent();
        m_cover->release();
        m_cover = nullptr;
        m_context.addChild(&m_root, 2);
    }
}

NS_MG_END

#endif  // RUNTIME_IN_AXMOL
