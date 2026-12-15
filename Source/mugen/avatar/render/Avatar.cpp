#include "Avatar.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/avatar/MissingAvatarMotion.h"
#    include "mugen/avatar/data/AvatarAssetCache.h"

#    include <algorithm>
#    include <cmath>

NS_MG_BEGIN

namespace
{

// 骨架层面的差异（需整体重建）
bool sameSkeleton(const AvatarDesc& a, const AvatarDesc& b)
{
    return a.skeleton == b.skeleton && a.scale == b.scale && a.motionFile == b.motionFile &&
           a.characterClass == b.characterClass;
}

}  // namespace

Avatar* Avatar::create(const AvatarDesc& desc, AvatarLoadMode mode)
{
    auto* ret = new (std::nothrow) Avatar();
    if (ret && ret->initWithDesc(desc, mode))
    {
        ret->autorelease();
        return ret;
    }
    AX_SAFE_DELETE(ret);
    return nullptr;
}

Avatar* Avatar::create(const FashionAppearance& appearance, bool decorations, bool deferredBody)
{
    AvatarDesc desc;
    if (!FashionResolver::resolve(appearance, desc))
    {
        MG_LOG_E("Avatar: resolve appearance failed role={}", appearance.roleId);
        return nullptr;
    }
    auto* avatar = new Avatar();
    avatar->m_decorationsEnabled = decorations;
    avatar->m_deferredBody = deferredBody;
    if (avatar->initWithDesc(desc, AvatarLoadMode::kAsyncExclusive))
    {
        avatar->autorelease();
        return avatar;
    }
    avatar->release();
    return nullptr;
}

// 创建未绑定资源的角色渲染节点。
Avatar::Avatar() : m_timeMs(0), m_loop(false), m_autoPlay(false) {}

// 释放身体和挂件控制对象。
Avatar::~Avatar() = default;

// 使用资源描述初始化身体与挂件。
bool Avatar::initWithDesc(const AvatarDesc& desc, AvatarLoadMode mode)
{
    if (!ax::Node::init())
        return false;
    if (desc.skeleton.empty())
    {
        MG_LOG_E("Avatar: empty skeleton");
        return false;
    }

    m_mode = mode;
    if (!rebuild(desc))
        return false;

    // 始终挂上 update；是否推进由 m_autoPlay 控制（战斗 Avatar 保持 false，由 AvatarPresenter 显式 advance）
    scheduleUpdate();
    return true;
}

// 在保留节点的前提下重建角色资源。
bool Avatar::rebuild(const AvatarDesc& desc)
{
    if (!std::isfinite(desc.scale) || desc.scale <= 0.0f)
    {
        MG_LOG_E("Avatar: invalid scale {} for '{}'", desc.scale, desc.skeleton);
        return false;
    }
    const MotionMap* motionMap = AvatarAssetCache::getInstance()->getMotionMap(desc.motionFile);
    if (!motionMap)
    {
        MG_LOG_E("Avatar: motion map not found '{}'", desc.motionFile);
        return false;
    }

    m_pendingAccessories = {};
    m_accessories = {};
    m_body.reset();
    m_revealed = false;

    // 保留当前动作与时间（换角色时按动作名重新对应）
    m_desc      = desc;
    m_pendingDesc.reset();
    m_motionMap = motionMap;
    m_motion    = m_motionName.empty() ? nullptr : m_motionMap->findMotion(m_motionName);
    ++m_appearanceRevision;
    normalizeTime();

    // 先建全部部件再开始加载：同步/命中缓存的回调会立即触发 tryReveal
    m_body = std::make_unique<SpineBody>(this, m_desc, m_mode, m_deferredBody);
    m_body->setPoseEnabled(m_presentationActive);
    m_body->setAtlasCallback([this] { tryCommitAppearance(); });
    syncAccessories(AppearanceUpdate::Rebuild);
    return true;
}

// 解析外观并应用可用的换装更新。
bool Avatar::setAppearance(const FashionAppearance& appearance)
{
    if (m_mode != AvatarLoadMode::kAsyncExclusive)
    {
        MG_LOG_W("Avatar::setAppearance: requires kAsyncExclusive avatar");
        return false;
    }

    AvatarDesc desc;
    if (!FashionResolver::resolve(appearance, desc))
    {
        MG_LOG_E("Avatar::setAppearance: resolve failed role={}", appearance.roleId);
        return false;
    }

    if (!sameSkeleton(desc, m_desc) || (!m_body->isReady() && m_body->hasSettledFailure()))
        return rebuild(desc);

    if (m_revealed)
        m_pendingDesc = std::move(desc);
    else
        m_desc = std::move(desc);
    // 已显示的幻影按版本重建，延迟到提交点才使旧实例失效。
    if (!m_revealed || !m_desc.phantom)
        ++m_appearanceRevision;
    syncAccessories(AppearanceUpdate::Outfit);
    return true;
}

void Avatar::cancelPendingAppearance()
{
    if (!m_pendingDesc)
        return;
    // 无需重新提交旧外观，已显示的节点、嫁接和幻影仍由原描述持有。
    m_body->cancelPendingLook();
    m_pendingDesc.reset();
    m_pendingAccessories = {};
}

// 按当前描述增删或保留挂件。
void Avatar::syncAccessories(AppearanceUpdate update)
{
    std::array<AvatarAccessory*, static_cast<size_t>(AvatarAccessorySlot::kCount)> toLoad{};
    for (size_t i = 0; i < m_accessories.size(); ++i)
    {
        const auto slot  = static_cast<AvatarAccessorySlot>(i);
        const int32_t id = accessoryId(slot);
        auto& current    = m_accessories[i];
        auto& target     = m_revealed ? m_pendingAccessories[i] : current;
        // 回到原外观时直接保留已显示的节点，并销毁过期请求的回调令牌。
        if (m_revealed && current && current->resSpineId() == id && current->node())
        {
            target.reset();
            continue;
        }
        if (target && target->resSpineId() == id && (!target->isSettled() || target->node()))
            continue;
        target.reset();
        if (!id)
            continue;
        target = std::make_unique<AvatarAccessory>(this, slot, id,
                                                   AvatarAccessoryRules::rule(slot, m_desc.characterClass));
        toLoad[i] = target.get();
    }
    // 命中缓存时 load 会同步回调，必须能看见所有尚未结算的槽位。
    m_body->setLookBlocked(m_revealed);
    if (update == AppearanceUpdate::Rebuild)
        m_body->load([this] { onBodyLoaded(); });
    else if (update == AppearanceUpdate::Outfit)
    {
        const auto& look = m_pendingDesc ? *m_pendingDesc : m_desc;
        m_body->setLook(look.atlases, look.skin);
    }
    for (auto* accessory : toLoad)
        if (accessory)
            accessory->load(m_mode, [this](AvatarAccessory*) { tryCommitAppearance(); });
    // 纯移除没有后续回调。
    tryCommitAppearance();
}

void Avatar::tryCommitAppearance()
{
    if (!m_revealed)
    {
        syncGrafts();
        tryReveal();
        return;
    }
    for (const auto& next : m_pendingAccessories)
        if (next && (!next->node() || !next->node()->isValid()))
            return;
    m_body->setLookBlocked(false);
    if (!m_body->currentLookReady())
        return;
    if (m_pendingDesc)
    {
        if (m_desc.phantom)
            ++m_appearanceRevision;
        m_desc = std::move(*m_pendingDesc);
        m_pendingDesc.reset();
    }
    for (size_t i = 0; i < m_accessories.size(); ++i)
        if (m_pendingAccessories[i] || !accessoryId(static_cast<AvatarAccessorySlot>(i)))
            m_accessories[i] = std::move(m_pendingAccessories[i]);
    syncGrafts();
    refreshVisibility();
}

int32_t Avatar::accessoryId(AvatarAccessorySlot slot) const
{
    if (!m_decorationsEnabled &&
        (slot == AvatarAccessorySlot::kHaloBack || slot == AvatarAccessorySlot::kHaloFront))
        return 0;
    return (m_pendingDesc ? *m_pendingDesc : m_desc).accessory(slot);
}

void Avatar::setDecorationsEnabled(bool enabled)
{
    if (m_decorationsEnabled == enabled)
        return;
    m_decorationsEnabled = enabled;
    if (!enabled)
    {
        // 预算关闭装饰时，即使其他部件仍在换装也要释放旧光环。
        m_accessories[static_cast<size_t>(AvatarAccessorySlot::kHaloBack)].reset();
        m_accessories[static_cast<size_t>(AvatarAccessorySlot::kHaloFront)].reset();
    }
    syncAccessories(AppearanceUpdate::Decorations);
}

void Avatar::setPresentationActive(bool active)
{
    if (m_presentationActive == active)
        return;
    m_presentationActive = active;
    m_body->setPoseEnabled(active);
    if (active)
        scheduleUpdate();
    else
        unscheduleUpdate();
    setVisible(active);
    refreshVisibility();
}

bool Avatar::materializePendingBody()
{
    return m_body->materializePending();
}

bool Avatar::hasSettledFailure() const
{
    if (!m_body)
        return false;
    if (m_body->hasSettledFailure())
        return true;
    for (size_t i = 0; i < m_accessories.size(); ++i)
    {
        const int32_t id = accessoryId(static_cast<AvatarAccessorySlot>(i));
        if (id == 0)
            continue;
        const auto& accessory = m_pendingAccessories[i] ? m_pendingAccessories[i] : m_accessories[i];
        if (accessory && accessory->isSettled() && !accessory->node())
            return true;
    }
    return false;
}

// 初次浮现不代表后续换装成功；只观察当前身体和必需挂件的实际资源。
bool Avatar::currentAppearanceReady() const
{
    if (!m_revealed || !m_body->currentLookReady())
        return false;
    for (size_t i = 0; i < m_accessories.size(); ++i)
    {
        const int32_t id = accessoryId(static_cast<AvatarAccessorySlot>(i));
        const auto& accessory = m_accessories[i];
        if (m_pendingAccessories[i] || (accessory ? accessory->resSpineId() : 0) != id)
            return false;
        if (!accessory)
            continue;
        const auto* node = accessory->node();
        if (!node || !node->isValid())
            return false;
    }
    return true;
}

// 在身体加载完成后同步挂件和嫁接。
void Avatar::onBodyLoaded()
{
    if (!m_body->isReady())
        return;
#    if _DEBUG
    // 校验只报告资源差异，不改写共享动作。
    if (m_motion)
        m_body->validateMotion(*m_motion);
#    endif
    syncGrafts();
    applyTime();
    tryReveal();
}

// 将可用武器和翅膀数据嫁接到身体。
void Avatar::syncGrafts()
{
    if (!m_body || !m_body->isExclusive())
        return;
    for (size_t i = 0; i < m_accessories.size(); ++i)
    {
        const auto slot = static_cast<AvatarAccessorySlot>(i);
        const auto rule = AvatarAccessoryRules::rule(slot, m_desc.characterClass);
        if (!rule.graftSlots || rule.graftSlots->empty())
            continue;
        const auto& accessory = m_accessories[i];
        MgSkeletonDataPtr donor =
            accessory && accessory->node() ? accessory->node()->skeletonDataPtr() : MgSkeletonDataPtr();
        m_body->setGraft(slot, std::move(donor), rule.graftSlots);
    }
}

// 在全部初始资源结算后显示角色。
void Avatar::tryReveal()
{
    if (m_revealed || !m_body || !m_body->isReady())
        return;
    if (!m_body->currentLookReady() && !m_body->hasSettledFailure())
        return;
    for (const auto& accessory : m_accessories)
    {
        if (accessory && !accessory->isSettled())
            return;
    }
    m_revealed = true;
    refreshVisibility();
}

// 按当前动作和就绪状态刷新挂件显示。
void Avatar::refreshVisibility()
{
    if (!m_body)
        return;
    const bool visible = m_revealed && m_presentationActive;
    m_body->setVisible(visible);
    const bool standing = m_motionName == AvatarAccessoryRules::kStandAnim;
    for (auto& accessory : m_accessories)
    {
        if (accessory)
            accessory->refresh(visible, standing);
    }
}

// 选择动作、片段和循环方式。
void Avatar::setMotion(const std::string& motionName, const std::string& entryId, bool loop)
{
    m_motionName = motionName;
    m_entryId    = entryId;
    m_loop       = loop;
    m_timeMs     = 0;
    m_motion     = findAvatarMotion(*m_motionMap, m_desc.motionFile, motionName);
    if (m_motion)
    {
        const int startMs = m_motion->startTimeMs(entryId);
        if (startMs < 0)
            MG_LOG_W("Avatar: entry '{}' not found in motion '{}'", entryId, motionName);
        m_timeMs = std::max(0, startMs);
#    if _DEBUG
        if (m_body->isReady())
            m_body->validateMotion(*m_motion);
#    endif
    }

    m_body->resetClip();
    applyTime();
    refreshVisibility();
}

// 将当前时间限制或回绕到动作时长内。
void Avatar::normalizeTime()
{
    if (!m_motion)
    {
        m_timeMs = 0;
        return;
    }
    const int dur = m_motion->durationMs();
    m_timeMs      = std::max(0, m_timeMs);
    m_timeMs      = m_loop ? m_timeMs % dur : std::min(m_timeMs, dur);
}

// 将当前绝对时间应用到身体动作片段。
void Avatar::applyTime()
{
    if (!m_presentationActive || !m_motion || !m_body || !m_body->isReady())
        return;
    int localMs            = 0;
    size_t index           = 0;
    const MotionClip* clip = m_motion->clipAt(m_timeMs, &localMs, &index);
    if (clip)
        m_body->applyClip(index, *clip, localMs);
}

// 推进角色动作和独立挂件动画。
void Avatar::step(int dtMs)
{
    if (dtMs <= 0)
        return;
    advance(static_cast<float>(dtMs) / 1000.0f);
    stepAccessories(static_cast<float>(dtMs) / 1000.0f);
}

// 按秒推进身体动作时间，余量累积到整毫秒。
void Avatar::advance(float dtSec)
{
    if (dtSec <= 0.0f || !m_motion)
        return;
    m_autoPlayCarry += dtSec * 1000.0f;
    const int dtMs = static_cast<int>(m_autoPlayCarry);
    if (dtMs == 0)
        return;
    m_autoPlayCarry -= static_cast<float>(dtMs);
    m_timeMs += dtMs;
    normalizeTime();
    applyTime();
}

// 推进已加载挂件的独立循环动画。
void Avatar::stepAccessories(float dtSec)
{
    if (!m_presentationActive || dtSec <= 0.0f)
        return;
    for (auto& accessory : m_accessories)
    {
        if (accessory)
            accessory->step(dtSec);
    }
}

// 定位角色到指定绝对动作时间。
void Avatar::seek(int timeMs)
{
    m_timeMs = timeMs;
    normalizeTime();
    applyTime();
}

// 自动播放模式下累积帧时间。
void Avatar::update(float delta)
{
    // UI 展示：等全部部件就绪再推进，避免就绪后动画突然跳跃
    if (!m_presentationActive || !m_autoPlay || !m_revealed)
        return;
    m_autoPlayCarry += delta * 1000.0f;
    const int dtMs = static_cast<int>(m_autoPlayCarry);
    m_autoPlayCarry -= static_cast<float>(dtMs);
    step(dtMs);
}

// 返回已加载身体的本地包围盒。
ax::Rect Avatar::localSkeletonBounds() const
{
    return m_body ? m_body->bounds() : ax::Rect::ZERO;
}

void Avatar::visitBodyForCapture(ax::Renderer& renderer, const ax::Mat4& avatarToCapture)
{
    if (!m_revealed || !isVisible())
        return;
    auto& body = *m_body->node();
    const ax::Mat4 transform = body.getNodeToParentTransform();
    ax::Mat4 localOrigin;
    ax::Mat4::createTranslation(-body.getPositionX(), -body.getPositionY(), 0.0f, &localOrigin);
    // 身体位置以捕获脚底为准，骨架资源缩放和嫁接姿态仍应用一次。
    body.visit(&renderer, avatarToCapture * localOrigin, ax::Node::FLAGS_TRANSFORM_DIRTY);
    // 离屏访问缓存了画布矩阵，正常遍历身体时必须重新计算整棵身体子树。
    body.setNodeToParentTransform(transform);
}

// 判断非循环动作是否到达结尾。
bool Avatar::isFinished() const
{
    if (m_loop)
        return false;
    return !m_motion || m_timeMs >= m_motion->durationMs();
}

NS_MG_END

#endif  // RUNTIME_IN_AXMOL
