#include "AvatarPhantom.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/avatar/render/Avatar.h"
#    include "mugen/render/spine/SpineSkeletonCache.h"

#    include <algorithm>
#    include <cmath>

NS_MG_BEGIN

AvatarPhantom::AvatarPhantom(const AvatarPhantomDesc& desc)
    : m_desc(desc)
    , m_loadToken(std::make_shared<char>(0))
    , m_followComplete(std::make_shared<bool>(false))
{
    const std::weak_ptr<char> token = m_loadToken;
    SpineSkeletonCache::getInstance()->loadAsync(m_desc.resourceId, [this, token](MgSkeletonDataPtr data) {
        if (!token.expired())
            onLoaded(MgSkeletonAnimation::createWithData(std::move(data)));
    });
}

AvatarPhantom::~AvatarPhantom()
{
    m_loadToken.reset();
    if (m_followNode)
        releaseNode(m_followNode);
    for (const Trail& trail : m_trails)
        releaseNode(trail.node);
    m_playback.reset();
}

void AvatarPhantom::onLoaded(MgSkeletonAnimation* node)
{
    if (!node)
    {
        MG_LOG_E("AvatarPhantom: failed to load spine {}", m_desc.resourceId);
        m_failed = true;
        return;
    }
    for (const auto* animation : {&m_desc.idleAnimation, &m_desc.moveAnimation, &m_desc.fadeAnimation})
    {
        if (!node->findAnimation(*animation))
        {
            MG_LOG_E("AvatarPhantom: animation '{}' missing for spine {}", *animation, m_desc.resourceId);
            m_failed = true;
        }
    }
    if (m_failed)
        return;

    m_followNode = node;
    m_followNode->retain();
    m_followNode->setName("avatar_phantom_follow");
    m_followNode->setAutoUpdate(false);
    m_followNode->setTimeScale(1.0f);
    m_followNode->setVisible(false);
    const std::weak_ptr<bool> complete = m_followComplete;
    m_followNode->setCompleteListener([complete](const MgTrackEntry&) {
        if (const auto flag = complete.lock())
            *flag = true;
    });
}

void AvatarPhantom::present(Avatar& avatar, ax::Node& groundLayer, sim::VisualRoleActivity activity,
                           float x, float z, float towardX, float renderDelta)
{
    const float delta = std::max(0.0f, renderDelta);
    advanceTrails(delta);
    const bool ready = m_followNode && avatar.isReady() && !m_failed;
    const bool emit  = m_playback.advance(activity, static_cast<double>(delta) * 1000.0, m_desc.intervalMs, ready);
    if (!m_followNode)
        return;
    if (!m_followNode->getParent())
        avatar.addChild(m_followNode, m_desc.foreground ? 1 : -1);
    if (!ready)
    {
        m_followNode->setVisible(false);
        return;
    }

    syncFollowAnimation();
    if (!m_failed && m_appliedFollow != PhantomFollowAnimation::Hidden)
    {
        m_followNode->update(delta);
        if (m_appliedFollow == PhantomFollowAnimation::Fade && *m_followComplete)
        {
            m_playback.completeFade();
            syncFollowAnimation();
        }
    }
    if (emit && !m_failed)
        spawnTrail(groundLayer, x, z, towardX);
}

void AvatarPhantom::syncFollowAnimation()
{
    const auto desired = m_playback.followAnimation();
    if (desired == m_appliedFollow)
    {
        m_followNode->setVisible(desired != PhantomFollowAnimation::Hidden);
        return;
    }
    m_followNode->clearTracks();
    *m_followComplete = false;
    m_followNode->setVisible(false);
    if (desired != PhantomFollowAnimation::Hidden)
    {
        const std::string& animation =
            desired == PhantomFollowAnimation::Fade ? m_desc.fadeAnimation : m_desc.idleAnimation;
        m_followNode->setSlotsToSetupPose();
        if (!m_followNode->setAnimation(0, animation, desired == PhantomFollowAnimation::Idle))
        {
            MG_LOG_E("AvatarPhantom: failed to play animation '{}' for spine {}", animation, m_desc.resourceId);
            m_failed = true;
            return;
        }
        m_followNode->setVisible(true);
        m_followNode->update(0.0f);
    }
    m_appliedFollow = desired;
}

void AvatarPhantom::spawnTrail(ax::Node& groundLayer, float x, float z, float towardX)
{
    // 异步随身资源已完成；通过同一缓存 API 创建，保留 ResSpine 的统一解析和缩放。
    auto* node = MgSkeletonAnimation::createFromCache(m_desc.resourceId);
    if (!node)
    {
        MG_LOG_E("AvatarPhantom: failed to create trail spine {}", m_desc.resourceId);
        m_failed = true;
        return;
    }
    node->setAutoUpdate(false);
    node->setTimeScale(1.0f);
    if (!node->setAnimation(0, m_desc.moveAnimation, false))
    {
        MG_LOG_E("AvatarPhantom: failed to play animation '{}' for spine {}",
                 m_desc.moveAnimation, m_desc.resourceId);
        m_failed = true;
        return;
    }
    const auto complete                   = std::make_shared<bool>(false);
    const std::weak_ptr<bool> weakComplete = complete;
    node->setCompleteListener([weakComplete](const MgTrackEntry&) {
        if (const auto flag = weakComplete.lock())
            *flag = true;
    });
    node->retain();
    node->setName("avatar_phantom_trail");
    node->setPosition(x, z);
    node->setScaleX(towardX);
    groundLayer.addChild(node, -static_cast<int>(std::floor(z)));
    m_trails.push_back({node, complete});
    node->update(0.0f);
}

void AvatarPhantom::advanceTrails(float delta)
{
    for (auto it = m_trails.begin(); it != m_trails.end();)
    {
        it->node->update(delta);
        if (*it->complete)
        {
            releaseNode(it->node);
            it = m_trails.erase(it);
        }
        else
            ++it;
    }
}

void AvatarPhantom::releaseNode(MgSkeletonAnimation* node)
{
    node->setCompleteListener(nullptr);
    node->removeFromParent();
    node->release();
}

NS_MG_END

#endif  // RUNTIME_IN_AXMOL
