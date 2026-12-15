#include "SpineBody.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/avatar/AvatarAccessoryRules.h"
#    include "mugen/render/spine/MgSpineLoadPipeline.h"
#    include "mugen/render/spine/MgSpineUtils.h"
#    include "mugen/render/spine/SpineSkeletonCache.h"

#    include <algorithm>
#    include <atomic>
#    include <cmath>

NS_MG_BEGIN

namespace
{
std::atomic_size_t s_pendingBodyResourceRequests{0};

// 令牌由最终管线回调持有，拥有者失效也不提前结束资源请求生命周期。
class BodyResourceRequest
{
public:
    BodyResourceRequest() { s_pendingBodyResourceRequests.fetch_add(1); }
    ~BodyResourceRequest() { s_pendingBodyResourceRequests.fetch_sub(1); }
};
}  // namespace

size_t SpineBody::pendingResourceRequests() noexcept
{
    return s_pendingBodyResourceRequests.load();
}

// 保存身体加载所需的父节点、资源描述和数据归属方式。
SpineBody::SpineBody(ax::Node* parent, const AvatarDesc& desc, AvatarLoadMode mode, bool deferred)
    : m_parent(parent)
    , m_mode(mode)
    , m_skeleton(desc.skeleton)
    , m_scale(desc.scale)
    , m_deferred(deferred)
    , m_token(std::make_shared<char>(0))
{
    m_requested.atlases = resolveAtlasFiles(desc.skeleton, desc.atlases);
    m_requested.skin    = desc.skin;
}

// 使未完成异步回调失效并移除身体节点。
SpineBody::~SpineBody()
{
    m_token.reset();
    if (m_node)
        m_node->removeFromParent();
}

// 按指定数据归属方式加载身体骨架。
void SpineBody::load(LoadedCallback callback)
{
    m_onLoaded = std::move(callback);
    m_loadingLook = m_requested;
    // 直接构造的身体也必须结算失败，避免独占加载绕过共享缓存的缩放校验。
    if (!std::isfinite(m_scale) || m_scale <= 0.0f)
    {
        onLoaded(nullptr);
        return;
    }

    if (m_mode == AvatarLoadMode::kSyncShared)
    {
        auto data = SpineSkeletonCache::getInstance()->getOrCreate(m_skeleton, m_requested.atlases, m_scale);
        onLoaded(MgSkeletonAnimation::createWithData(std::move(data)));
        return;
    }

    std::weak_ptr<char> token = m_token;
    auto request = std::make_shared<BodyResourceRequest>();
    MgSpineLoadPipeline::start(m_skeleton, m_loadingLook.atlases, m_scale, true,
                              [this, token, request](MgSkeletonDataPtr data) {
        if (token.expired())
            return;
        if (!data)
        {
            onLoaded(nullptr);
            return;
        }
        m_pendingData = std::move(data);
        if (!m_deferred)
            materializePending();
    });
}

bool SpineBody::materializePending()
{
    if (!m_pendingData || !m_poseEnabled)
        return false;
    onLoaded(MgSkeletonAnimation::createWithData(std::move(m_pendingData)));
    return true;
}

// 旧节点可在换装期间继续显示，只有请求与实际应用一致才表示当前资源就绪。
bool SpineBody::currentLookReady() const
{
    if (m_lookFailed || !m_node || !m_node->isValid())
        return false;
    if (m_requested.atlases != m_applied.atlases || m_requested.skin != m_applied.skin)
        return false;
    // 实际身体必须包含当前请求的皮肤，不能以期望值代替应用结果。
    if (!m_requested.skin.empty() && !m_node->skeletonData()->hasSkin(m_requested.skin.c_str()))
        return false;
    for (const auto& graft : m_grafts)
        if (graft.desired != graft.applied)
            return false;
    return true;
}

// 接收身体加载结果并初始化骨架状态。
void SpineBody::onLoaded(MgSkeletonAnimation* node)
{
    m_loadSettled = true;
    if (!node)
    {
        MG_LOG_E("SpineBody: failed to load skeleton '{}'", m_skeleton);
        m_onLoaded();
        return;
    }

    m_node = node;
    m_node->setAutoUpdate(false);
    m_node->setTimeScale(1.0f);
    m_node->setVisible(false);
    m_parent->addChild(m_node, AvatarAccessoryRules::kBodyZOrder);

    // 骨架按加载时的 atlas 建立；皮肤尚未设置
    m_applied.atlases = m_loadingLook.atlases;
    m_applied.skin.clear();
    syncLook();
    syncGrafts();

    m_onLoaded();
}

// 请求新的图集和皮肤组合。
void SpineBody::setLook(const std::vector<std::string>& atlases, const std::string& skin)
{
    // 判断一下换装是否可行，避免在非独占模式下误操作
    MG_ASSERT(isExclusive() && "SpineBody::setLook requires exclusive skeleton data");
    if (!isExclusive())
    {
        MG_LOG_W("SpineBody: setLook requires exclusive skeleton data");
        return;
    }

    auto resolved = resolveAtlasFiles(m_skeleton, atlases);
    if (resolved == m_requested.atlases && skin == m_requested.skin && !m_lookFailed)
        return;
    m_lookFailed = false;
    m_requested.atlases = std::move(resolved);
    m_requested.skin    = skin;
    syncLook();
}

// 异步或同步应用当前请求的图集。
void SpineBody::syncLook()
{
    if (!m_node)
        return;

    // 任何新请求都使在途的 atlas 加载失效
    const uint32_t seq = ++m_lookSeq;
    m_pendingAtlas.reset();
    if (m_requested.atlases == m_applied.atlases)
    {
        commitLook();
        return;
    }

    std::weak_ptr<char> token = m_token;
    auto request = std::make_shared<BodyResourceRequest>();
    MgSpineLoadPipeline::loadAtlas(m_node->skeletonData()->runtime(), m_requested.atlases,
                                   [this, token, seq, request](MgAtlasHandlePtr atlas) {
        if (token.expired() || seq != m_lookSeq)
            return;
        if (!atlas)
        {
            m_lookFailed = true;
            MG_LOG_W("SpineBody: atlas swap failed '{}'", m_skeleton);
        }
        else
        {
            m_pendingAtlas = std::move(atlas);
            commitLook();
        }
        if (m_onAtlas)
            m_onAtlas();
    });
}

void SpineBody::cancelPendingLook()
{
    // 先使在途回调失效，解除阻塞时也不能提交已到达的候选图集。
    ++m_lookSeq;
    m_pendingAtlas.reset();
    m_requested = m_applied;
    m_lookFailed = false;
    m_lookBlocked = false;
}

void SpineBody::setLookBlocked(bool blocked)
{
    if (m_lookBlocked == blocked)
        return;
    m_lookBlocked = blocked;
    if (!blocked && m_node)
        commitLook();
}

void SpineBody::commitLook()
{
    if (m_lookBlocked || m_lookFailed)
        return;
    const auto& skin = m_requested.skin;
    const bool validSkin = skin.empty() || m_node->skeletonData()->hasSkin(skin.c_str());
    const bool changeAtlas = m_requested.atlases != m_applied.atlases;
    // 首次加载期间被改写的请求仍需完成图集初始化；已有外观则在替换前校验皮肤。
    if (changeAtlas && (validSkin || !m_hasAppliedLook))
    {
        if (!m_pendingAtlas)
            return;
        if (!m_node->replaceAtlas(std::move(m_pendingAtlas)))
        {
            m_lookFailed = true;
            MG_LOG_W("SpineBody: atlas swap failed '{}'", m_skeleton);
            return;
        }
        m_applied.atlases = m_requested.atlases;
    }
    if (!validSkin)
    {
        m_pendingAtlas.reset();
        m_lookFailed = true;
        MG_LOG_W("SpineBody: skin not found '{}' in '{}'", skin, m_skeleton);
        return;
    }
    m_hasAppliedLook = true;
    if (skin == m_applied.skin && !changeAtlas)
        return;
    if (skin != m_applied.skin)
    {
        // 空字符串也交给运行时，清除命名皮肤并恢复默认槽位后重新嫁接。
        m_node->setSkin(skin);
        m_applied.skin = skin;
    }
    applyPose();
}

// 更新指定挂件槽位的数据嫁接。
void SpineBody::setGraft(AvatarAccessorySlot slot, MgSkeletonDataPtr donor, const std::vector<std::string>* slotNames)
{
    MG_ASSERT(isExclusive() && "SpineBody::setGraft requires exclusive skeleton data");
    auto& graft     = m_grafts[static_cast<size_t>(slot)];
    graft.desired   = std::move(donor);
    graft.slotNames = slotNames;
    syncGrafts();
}

// 将待应用挂件数据同步到身体插槽。
void SpineBody::syncGrafts()
{
    if (!m_node || !isExclusive())
        return;

    bool changed = false;
    for (auto& graft : m_grafts)
    {
        if (graft.desired == graft.applied)
            continue;
        changed = true;
        if (graft.applied)
            m_node->clearSkinSlots(*graft.slotNames);
        if (graft.desired)
            m_node->graftSkinSlots(graft.desired, AvatarAccessoryRules::kDonorSkin, *graft.slotNames);
        graft.applied = graft.desired;
    }
    if (changed)
        applyPose();
}

// 清除当前轨道缓存以强制重设动作，并在下次 applyClip 恢复 setup pose。
void SpineBody::resetClip()
{
    m_clipIndex = static_cast<size_t>(-1);
    m_hasTrack  = false;
    m_zeroDurationTrack = false;
    m_trackSec  = 0.0f;
    m_resetPose = true;
}

// 将片段局部时间定位到身体动画轨道。
void SpineBody::applyClip(size_t clipIndex, const MotionClip& clip, int localMs)
{
    if (clipIndex != m_clipIndex)
    {
        if (m_resetPose)
        {
            m_node->resetToSetupPose();
            m_resetPose = false;
        }
        m_clipIndex = clipIndex;
        m_hasTrack  = static_cast<bool>(m_node->setAnimation(0, clip.source, false));
        if (!m_hasTrack)
        {
            MG_LOG_W("SpineBody: setAnimation failed '{}' in '{}'", clip.source, m_skeleton);
            return;
        }
        // 轨道不自行结束，时间完全由 Avatar 以绝对值驱动
        m_node->keepCurrentTrackAlive(0);
        m_zeroDurationTrack = m_node->findAnimation(clip.source).duration() == 0.0f;
    }
    if (!m_poseEnabled || !m_hasTrack)
        return;

    const int clamped = clip.durationMs > 0 ? std::clamp(localMs, 0, clip.durationMs) : std::max(0, localMs);
    m_trackSec        = m_zeroDurationTrack ? 0.0f : static_cast<float>(clamped) / 1000.0f;
    applyPose();
}

// 按缓存轨道时间更新骨架姿势。
void SpineBody::applyPose()
{
    if (!m_poseEnabled || !m_hasTrack)
        return;
    m_node->seekCurrentTrack(0, m_trackSec);
    m_node->update(0.0f);
}

// 设置身体节点可见性。
void SpineBody::setVisible(bool visible)
{
    if (m_node)
        m_node->setVisible(visible);
}

// 返回身体节点的本地包围盒。
ax::Rect SpineBody::bounds() const
{
    return m_node ? m_node->getBoundingBox() : ax::Rect::ZERO;
}

#    if _DEBUG
size_t SpineBody::validateMotion(const Motion& motion) const
{
    size_t mismatches = 0;
    for (size_t i = 0; i < motion.clips.size(); ++i)
    {
        const MotionClip& clip = motion.clips[i];
        if (clip.type != MotionEntryType::kSpine)
        {
            MG_LOG_W("SpineBody: motion '{}' clip '{}' is not a spine clip", motion.name, clip.id);
            ++mismatches;
            continue;
        }
        const MgAnimation anim = m_node->findAnimation(clip.source);
        if (!anim)
        {
            MG_LOG_W("SpineBody: animation '{}' not found in '{}'", clip.source, m_skeleton);
            ++mismatches;
            continue;
        }
        const double spineMsExact = static_cast<double>(anim.duration()) * 1000.0;
        const int coveredMs       = std::max(0, static_cast<int>(std::ceil(spineMsExact - 1e-4)));
        // 静态动画的逻辑时长仍来自框时间轴；差异仅报告，视觉采样在实例内适配。
        if ((coveredMs == 0 && clip.durationMs != 0) || clip.durationMs < coveredMs)
        {
            ++mismatches;
            MG_LOG_W("SpineBody: motion '{}' clip '{}' durationMs {} spine coverageMs {} in '{}'", motion.name,
                     clip.id, clip.durationMs, coveredMs, m_skeleton);
        }
        MG_ASSERT(clip.durationMs >= coveredMs);
    }
    return mismatches;
}
#    endif

NS_MG_END

#endif  // RUNTIME_IN_AXMOL
