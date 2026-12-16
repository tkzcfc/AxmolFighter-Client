#include "AvatarPresenter.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/avatar/AvatarPaths.h"
#    include "mugen/avatar/AvatarAccessoryRules.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/conf/CharacterClassRules.h"
#    include "mugen/conf/battle/BuffDef.h"
#    include "ui/progress/SessionFashionAppearance.h"

#    include <algorithm>
#    include <cmath>
#    include <variant>

NS_MG_BEGIN

namespace
{
float renderValue(Fixed value)
{
    return value.toFloatForRender();
}

// 实体外观配置：Spine 资源、绘制层级、Spine 相对偏移和挂件职业。
struct AvatarLook
{
    int32_t roleId     = 0;
    int32_t resSpineId = 0;
    int32_t tier       = 0;
    std::vector<int32_t> spineOffset;
    CharacterClass characterClass = CharacterClass::kUnknown;
};

// 从实体配置行读取共有的外观字段。
template <class Row>
AvatarLook lookFromRow(const Row& row)
{
    AvatarLook look;
    look.resSpineId  = row.resSpineId;
    look.tier        = row.tier;
    look.spineOffset = row.spineRelativePosition;
    return look;
}

// 按可视种类与配置 id 找到对应配置行；各组的配置 id 均已在生成时校验。
AvatarLook resolveLook(sim::VisualEntityKind kind, int32_t configId)
{
    const auto& config = conf::Config::instance();
    switch (kind)
    {
    case sim::VisualEntityKind::Role:
    {
        AvatarLook look     = lookFromRow(config.get<conf::battle::RoleDef>(configId));
        look.roleId         = configId;
        look.characterClass = character_class::fromRoleId(configId).value_or(CharacterClass::kUnknown);
        return look;
    }
    case sim::VisualEntityKind::Effect:
        return lookFromRow(config.get<conf::battle::EffectDef>(configId));
    case sim::VisualEntityKind::Obstacle:
        return lookFromRow(config.get<conf::ObstacleConfig>(configId));
    case sim::VisualEntityKind::Goods:
        return lookFromRow(config.get<conf::GoodsConfig>(configId));
    case sim::VisualEntityKind::Portal:
        return lookFromRow(config.get<conf::PortalConfig>(configId));
    }
    MG_LOG_E("AvatarPresenter: invalid visual entity kind {}", static_cast<int>(kind));
    MG_ASSERT(false && "Invalid visual entity kind for avatar");
    return {};
}

// 传送门拒绝动作取作者状态数组的第八行；缺失或无效时不猜测替代动作。
struct PortalDeniedAnimation
{
    std::string name;
    bool loop = true;
};

std::optional<PortalDeniedAnimation> resolvePortalDeniedAnimation(const conf::PortalConfig& row)
{
    constexpr size_t kPortalDeniedAnimationIndex = 7;
    if (row.spineAnimations.size() <= kPortalDeniedAnimationIndex ||
        row.spineAnimations[kPortalDeniedAnimationIndex].empty())
        return std::nullopt;

    const auto& authored = row.spineAnimations[kPortalDeniedAnimationIndex];
    std::string name;
    if (const auto* text = std::get_if<std::string>(&authored.front()))
        name = *text;
    else if (const auto* id = std::get_if<int32_t>(&authored.front()))
        name = std::to_string(*id);
    if (name.empty())
        return std::nullopt;

    bool loop = true;
    if (authored.size() >= 2)
    {
        const auto* flag = std::get_if<int32_t>(&authored[1]);
        if (!flag)
            return std::nullopt;
        loop = *flag != 0;
    }
    return PortalDeniedAnimation{std::move(name), loop};
}

// 身份已在入口校验，省略角色 id 和显式指定当前角色表示同一套装备。
bool sameOutfit(const FashionAppearance& lhs, const FashionAppearance& rhs)
{
    return lhs.baseFashion == rhs.baseFashion && lhs.equipFashion == rhs.equipFashion;
}

// 非时装身体使用逻辑侧绑定的动作文件与共享骨架。
Avatar* createSharedAvatar(const AvatarLook& look, const SpineInfo& spine, const std::string& motionFile)
{
    AvatarDesc desc;
    desc.skeleton       = spine.skeleton;
    desc.atlases        = {spine.atlas};
    desc.scale          = spine.scale;
    desc.motionFile     = motionFile;
    desc.characterClass = look.characterClass;
    return Avatar::create(desc, AvatarLoadMode::kSyncShared);
}

// 读取偏移分量，配置允许省略尾部分量。
float offsetAxis(const std::vector<int32_t>& offset, size_t index)
{
    return index < offset.size() ? static_cast<float>(offset[index]) : 0.0f;
}

// 循环动作时间差折到最短方向，避免过环时被当成跳转。
int wrappedDrift(int shownMs, int targetMs, int durationMs)
{
    int drift = targetMs - shownMs;
    if (durationMs <= 0)
        return drift;
    drift %= durationMs;
    if (drift > durationMs / 2)
        drift -= durationMs;
    else if (drift < -(durationMs / 2))
        drift += durationMs;
    return drift;
}

// 只在骨架材质倍率变化时更新 uniform；异步加入的挂件同样会收到当前倍率。
void applyIntensity(ax::Node& node, float value)
{
    if (auto* skeleton = dynamic_cast<MgSkeletonAnimation*>(&node))
    {
        skeleton->setIntensity(value);
        return;
    }
    for (auto* child : node.getChildren())
        applyIntensity(*child, value);
}

// 四角独立变换可覆盖身体镜像、缩放与 entity 层偏移。
ax::Rect projectRect(const ax::Rect& bounds, const ax::Node& coordinates, const ax::Node& layer)
{
    const std::array<ax::Vec2, 4> corners{
        ax::Vec2(bounds.getMinX(), bounds.getMinY()), ax::Vec2(bounds.getMaxX(), bounds.getMinY()),
        ax::Vec2(bounds.getMinX(), bounds.getMaxY()), ax::Vec2(bounds.getMaxX(), bounds.getMaxY())};
    ax::Vec2 minimum = layer.convertToNodeSpace(coordinates.convertToWorldSpace(corners.front()));
    ax::Vec2 maximum = minimum;
    for (const auto& corner : corners)
    {
        const ax::Vec2 point = layer.convertToNodeSpace(coordinates.convertToWorldSpace(corner));
        minimum.x = std::min(minimum.x, point.x);
        minimum.y = std::min(minimum.y, point.y);
        maximum.x = std::max(maximum.x, point.x);
        maximum.y = std::max(maximum.y, point.y);
    }
    return {minimum.x, minimum.y, maximum.x - minimum.x, maximum.y - minimum.y};
}

// 面积较小的一方决定遮挡比例，大体型角色不能稀释对小门的遮挡。
float overlapRatio(const ax::Rect& player, const ax::Rect& zone)
{
    const float area = std::min(player.size.width * player.size.height, zone.size.width * zone.size.height);
    if (area <= 0.0f)
        return 0.0f;
    const float width = std::max(0.0f, std::min(player.getMaxX(), zone.getMaxX()) -
                                      std::max(player.getMinX(), zone.getMinX()));
    const float height = std::max(0.0f, std::min(player.getMaxY(), zone.getMaxY()) -
                                       std::max(player.getMinY(), zone.getMinY()));
    return width * height / area;
}

// CastRejected 只能来自已映射的玩家键；保留单个技能键并拒绝保留键或位集。
bool isMappedSkillKey(sim::InputKey key)
{
    switch (key)
    {
    case sim::InputKey::Attack:
    case sim::InputKey::Jump:
    case sim::InputKey::Skill:
    case sim::InputKey::Dodge:
    case sim::InputKey::Crazy:
    case sim::InputKey::Hotbar1:
    case sim::InputKey::Hotbar2:
    case sim::InputKey::Hotbar3:
    case sim::InputKey::Hotbar4:
    case sim::InputKey::Hotbar5:
    case sim::InputKey::Hotbar6:
    case sim::InputKey::Hotbar7:
    case sim::InputKey::Hotbar8:
    case sim::InputKey::Hotbar9:
    case sim::InputKey::Hotbar10:
    case sim::InputKey::Hotbar11:
    case sim::InputKey::Hotbar12:
    case sim::InputKey::Hotbar13:
    case sim::InputKey::Hotbar14:
    case sim::InputKey::Hotbar15:
    case sim::InputKey::Hotbar16:
        return true;
    case sim::InputKey::None:
    case sim::InputKey::Awaken:
    case sim::InputKey::Artifact1:
    case sim::InputKey::Artifact2:
    case sim::InputKey::HotbarAll:
    case sim::InputKey::Any:
        return false;
    }
    return false;
}
}  // namespace

void AvatarPresenter::setViewerContext(sim::view::ViewerContext viewer)
{
    if (m_viewer == viewer)
        return;
    m_viewer = viewer;
    m_overheadHpRows.clear();
    for (auto& [entityValue, state] : m_avatars)
        invalidateEligibility(entityValue, state);
    // 首次呈现前的 eager 跟随器可能尚无 AvatarState，同样不能继续使用旧观察者资格。
    for (auto& [_, follower] : m_petFollowers)
        follower->clear();
    m_petFollowers.clear();
}

void AvatarPresenter::present(sim::World& world, float alpha, float renderDelta)
{
    m_overheadHpRows.clear();
    m_effects.update(renderDelta);
    const uint64_t frame = sim::view::worldFrame(world);
    if (m_hitFlashFrame && frame < *m_hitFlashFrame)
        for (auto& [_, state] : m_avatars)
            resetHitFlash(state);
    m_hitFlashFrame = frame;
    const Fixed worldDtMs = sim::view::worldDtMs(world);
    const Fixed logicDt = sim::view::logicDtMs();
    const auto warning = sim::view::readBossWarning(world);
    for (auto& [_, state] : m_avatars)
    {
        state.live = false;
        state.hitFlash.advance(renderDelta);
    }
    size_t hiddenCached = 0;
    sim::view::collectVisualEntities(world, m_visuals, m_viewer);
    for (const auto& v : m_visuals)
    {
        auto& state = m_avatars[v.entity.value];
        // 回滚恢复快照后同一句柄可能指向另一个实体：身份变化则整体重建显示。
        const LookIdentity identity{v.kind, v.configId, !v.motionFile.empty()};
        if ((state.resolved && state.identity != identity) ||
            (state.retainedIdentity && *state.retainedIdentity != identity))
            resetState(v.entity.value, state);
        state.live = true;
        state.currentEligible = false;
        state.waitingForAppearance = false;
        state.translucent = v.stealthActive && v.hostileToViewer.has_value() && !*v.hostileToViewer;
        const TownRemotePresentation presentation = presentationFor(v.entity.value);
        if (!state.resolved)
        {
            const bool remote = m_townRemotes.contains(v.entity.value);
            state.resolved        = true;
            state.identity        = identity;
            const AvatarLook look = resolveLook(v.kind, v.configId);
            const SpineInfo spine = AvatarPaths::resolveSpine(look.resSpineId);
            state.resSpineId = spine.valid ? look.resSpineId : 0;
            const bool roleEntity = v.kind == sim::VisualEntityKind::Role;
            state.creationFailed = roleEntity && !spine.valid;
            state.fashionAvatar   = roleEntity && look.characterClass != CharacterClass::kUnknown;
            // 变身组单独核对原形与跟随意图。
            state.useSessionFashion = roleEntity && v.transformOriginal.value == 0 && v.entity == m_followEntity;
            state.roleId            = look.roleId;
            // 首次观察才发现错配时保留原请求，换房或唤醒也不能用默认身体掩盖失败。
            if (state.overrideAppearance && state.overrideAppearance->roleId != 0 &&
                state.overrideAppearance->roleId != state.roleId)
            {
                MG_LOG_W("AvatarPresenter: initial appearance role {} mismatches entity {} role {}",
                         state.overrideAppearance->roleId, v.entity.value, state.roleId);
                state.creationFailed = true;
                state.appearanceDirty = false;
                invalidateEligibility(v.entity.value, state);
            }
            // 无显式换装且非职业角色的节点按外观键复用；时装角色实例私有，不入池。
            const bool poolable = !remote && (v.motionFile.empty() ||
                                  (!state.overrideAppearance && look.characterClass == CharacterClass::kUnknown));
            state.poolKey.clear();
            if (poolable)
                state.poolKey = v.motionFile.empty() ? fmt::format("s:{}", look.resSpineId)
                                                     : fmt::format("a:{}:{}", look.resSpineId, v.motionFile);
            state.spineOffset = look.spineOffset;
            state.tier        = look.tier;
            if (roleEntity)
            {
                const auto& role = conf::Config::instance().get<conf::battle::RoleDef>(v.configId);
                state.roleType = static_cast<EntityRoleType>(role.roleType);
                state.groundAuraScale = role.shadow.toFloatForRender();
            }
        }
        if (v.transformOriginal.value != 0 || state.transformed)
            reconcileTransformAppearance(v, state);
        state.towardX = v.towardX < 0 ? -1.0f : 1.0f;
        state.towardZ = v.vectorZ < Fixed{} ? -1.0f : 1.0f;
        if (presentation.detail == TownRemoteDetail::Hidden)
        {
            if (state.presentationActive)
                suspendTownRemote(v.entity.value, state);
            releaseGroundAura(state);
            state.hiddenSeconds += std::max(0.0f, renderDelta);
            if (displayNode(state) &&
                (state.hiddenSeconds >= kHiddenCacheSeconds || ++hiddenCached > kHiddenCacheMax))
                releaseDormantNode(state);
            continue;
        }

        state.hiddenSeconds = 0.0f;
    }

    const Entity remoteRequest = scheduleRemoteAppearance();
    for (const auto& v : m_visuals)
    {
        const auto presentation = presentationFor(v.entity.value);
        if (presentation.detail == TownRemoteDetail::Hidden)
            continue;
        auto& state = m_avatars.at(v.entity.value);
        const bool remote = m_townRemotes.contains(v.entity.value);
        const bool canRequest = !remote || v.entity == remoteRequest;
        if (!displayNode(state) && state.resSpineId != 0 && !state.creationFailed)
        {
            if (!canRequest)
            {
                state.waitingForAppearance = true;
                continue;
            }
            const AvatarLook look = resolveLook(v.kind, v.configId);
            const SpineInfo spine = AvatarPaths::resolveSpine(state.resSpineId);
            if (state.poolKey.empty() || !acquirePooled(state))
            {
                if (v.motionFile.empty())
                    state.skeleton = MgSkeletonAnimation::createFromCache(look.resSpineId);
                else if (state.fashionAvatar || state.overrideAppearance || state.inheritedAppearance)
                    state.avatar = Avatar::create(buildRoleAppearance(state), presentation.decorations, remote);
                else
                    state.avatar = createSharedAvatar(look, spine, v.motionFile);
            }
            ax::Node* node = displayNode(state);
            if (!node)
            {
                state.creationFailed = v.kind == sim::VisualEntityKind::Role;
                resetHitFlash(state);
                continue;
            }
            applyComposedOpacity(state);
            if (state.avatar || !state.overrideAppearance)
            {
                state.appearanceDirty = false;
                state.appearanceRejected = false;
            }
            state.needsResync = true;
            // Role Spine 也由 Presenter 手动推进，不能再与引擎调度各走一次。
            if (state.skeleton)
                state.skeleton->setAutoUpdate(!remote && v.kind != sim::VisualEntityKind::Role);
            tierLayer(look.tier).addChild(node);
        }
        ax::Node* node = displayNode(state);
        if (!node)
            continue;
        if (!state.presentationActive)
        {
            state.presentationActive = true;
            state.needsResync = true;
            state.poseElapsed = 0.0f;
            if (state.avatar)
                state.avatar->setPresentationActive(true);
            else
                node->setVisible(true);
        }
        if (state.avatar)
        {
            if (state.appearanceDirty && canRequest)
            {
                state.appearanceRejected = !state.avatar->setAppearance(buildRoleAppearance(state));
                state.appearanceDirty = false;
                state.needsResync = true;
            }
            state.avatar->setDecorationsEnabled(presentation.decorations);
        }
        else
            state.skeleton->setAutoUpdate(!remote && v.kind != sim::VisualEntityKind::Role);
        applyComposedOpacity(state);
        const auto layer = m_tierLayers.find(state.tier);
        const bool attached = state.presentationActive && layer != m_tierLayers.end() &&
                              node->getParent() == layer->second && node->isVisible();
        const bool failed = state.avatar ? state.avatar->hasSettledFailure()
                                         : !state.skeleton->isValid() || state.appearanceDirty;
        if (!attached || state.appearanceRejected || failed)
        {
            invalidateEligibility(v.entity.value, state);
            continue;
        }
        state.currentEligible = !state.appearanceDirty && (!state.avatar || state.avatar->currentAppearanceReady());
        if (!state.currentEligible)
        {
            waitForAppearance(v.entity.value, state);
            if (!state.avatar->isReady())
                continue;
        }
        // 已显示的旧身体仍随世界移动，只有新外观就绪后才对外提供轨迹和附着点。
        state.track.setProfile(v.entity == m_followEntity ? CorrectionProfile::Local : CorrectionProfile::Remote);
        state.track.sample(frame,
                           {renderValue(v.position.x), renderValue(v.position.y), renderValue(v.position.z)});
        state.track.advance(renderDelta);
        if (state.currentEligible)
        {
            if (v.kind == sim::VisualEntityKind::Role && (!state.buffFront || !state.buffBack))
                createBuffAnchors(state, state.tier);
            reconcileGhost(v, state, presentation);
            m_effects.setProtectionOutline(v.entity.value, presentation.decorations
                ? sim::view::readProtectionOutline(world, v.entity) : sim::ProtectionOutlineView{});
        }
        applyStateIntensity(state);

        state.poseElapsed += std::max(0.0f, renderDelta);
        const bool poseDue = state.currentEligible && (presentation.detail == TownRemoteDetail::Full ||
                             state.needsResync || state.poseElapsed + 0.000001f >= kReducedPoseInterval);
        const float poseDelta = state.poseElapsed;
        if (poseDue)
        {
            if (v.kind == sim::VisualEntityKind::Portal)
            {
                const AvatarState::MotionTriple baseMotion{v.motionName, v.entryId, v.loop};
                if (state.portalBaseMotion && *state.portalBaseMotion != baseMotion)
                    state.portalDeniedBaseMotion.reset();
                state.portalBaseMotion = baseMotion;
            }
            const bool portalDeniedActive = v.kind == sim::VisualEntityKind::Portal &&
                                            state.portalDeniedBaseMotion.has_value();
            const bool motionChanged = state.motionName != v.motionName || state.entryId != v.entryId ||
                                       state.loop != v.loop;
            if (motionChanged && !portalDeniedActive)
            {
                if (state.avatar)
                    state.avatar->setMotion(v.motionName, v.entryId, v.loop);
                else
                {
                    state.skeleton->setSlotsToSetupPose();
                    if (!state.skeleton->setAnimation(0, v.motionName, v.loop))
                        MG_LOG_W("AvatarPresenter: spine animation '{}' not found for entity {}", v.motionName,
                                 v.entity.value);
                    state.skeletonDurationSeconds = state.skeleton->findAnimation(v.motionName).duration();
                    if (v.kind == sim::VisualEntityKind::Role && !v.loop)
                        state.skeleton->keepCurrentTrackAlive();
                }
                state.motionName = v.motionName;
                state.entryId    = v.entryId;
                state.loop       = v.loop;
            }
            if (state.avatar || v.kind == sim::VisualEntityKind::Role)
            {
                driveBodyTime(state, v, warning, poseDelta, frame, worldDtMs, logicDt, motionChanged,
                              remote && presentation.detail == TownRemoteDetail::Reduced);
            }
            else if (remote)
            {
                if (presentation.detail == TownRemoteDetail::Reduced || state.needsResync || motionChanged)
                {
                    state.skeleton->seekCurrentTrack(0, v.timeMs.toFloatForRender() / 1000.0f);
                    state.skeleton->update(0.0f);
                }
                else if (poseDelta > 0.0f)
                    state.skeleton->update(poseDelta);
            }
            state.needsResync = false;
            state.poseElapsed = 0.0f;
        }
        const RenderPose pose = interpolatePose(state, alpha);
        if (state.currentEligible && v.kind == sim::VisualEntityKind::Role && v.showOverheadHp)
            m_overheadHpRows.push_back({v.entity, v.configId,
                {pose.x + renderValue(v.vertexPos.x), pose.y + pose.z + renderValue(v.vertexPos.y)},
                renderValue(v.hpRatio)});
        float shakeOffset = 0.0f;
        if (v.entity != m_followEntity || v.position.y != Fixed{} ||
            (v.roleActivity != sim::VisualRoleActivity::Idle && v.roleActivity != sim::VisualRoleActivity::Moving))
            state.bodyShakeActive = false;
        if (state.bodyShakeActive)
        {
            state.bodyShakeElapsed += std::max(0.0f, renderDelta);
            if (state.bodyShakeElapsed >= 0.12f)
                state.bodyShakeActive = false;
            else
            {
                const int step = static_cast<int>(state.bodyShakeElapsed / 0.02f);
                if (step > 0)
                    shakeOffset = step % 2 == 1 ? -4.0f : 4.0f;
            }
        }
        // Spine 偏移：x 随水平朝向翻转，z 随纵深朝向翻转；层内按偏移后的纵深排序。
        const float depth = pose.z + pose.towardZ * offsetAxis(state.spineOffset, 2);
        node->setPosition(pose.x + shakeOffset + pose.towardX * offsetAxis(state.spineOffset, 0),
                          pose.y + offsetAxis(state.spineOffset, 1) + depth);
        node->setLocalZOrder(-static_cast<int>(std::floor(depth)));
        node->setScaleX(pose.towardX);
        if (!state.currentEligible)
            continue;
        if (state.buffBack)
        {
            state.buffBack->setPosition(node->getPosition());
            state.buffBack->setScaleX(pose.towardX);
            state.buffBack->setLocalZOrder(node->getLocalZOrder() - 99);
        }
        if (state.buffFront)
        {
            state.buffFront->setPosition(node->getPosition());
            state.buffFront->setScaleX(pose.towardX);
            state.buffFront->setLocalZOrder(node->getLocalZOrder());
        }
        reconcileBuffSpines(world, v, state, presentation);
        const bool auraBudget = !remote || presentation.decorations;
        presentGroundAura(state, pose.x + shakeOffset + pose.towardX * offsetAxis(state.spineOffset, 0), depth,
                          poseDue ? poseDelta : 0.0f, auraBudget,
                          v.entity == m_followEntity && state.roleType == EntityRoleType::kHero);
        if (presentation.decorations && poseDue)
        {
            // 原始衣饰幻影只在角色 Run 状态（逻辑动作名 walk）期间产生地面影像。
            auto phantomActivity = v.roleActivity;
            if (phantomActivity == sim::VisualRoleActivity::Moving && v.motionName != "walk")
                phantomActivity = sim::VisualRoleActivity::Other;
            presentPhantom(state, phantomActivity, pose, poseDelta);
        }
        if (presentation.decorations && m_effects.active(v.entity.value))
        {
            const ax::Rect bounds = state.avatar ? state.avatar->localSkeletonBounds() : state.skeleton->getBoundingBox();
            const GhostPlacement ghost{{pose.x, pose.y + pose.z}, pose.z, pose.towardX};
            m_effects.present(v.entity.value, *node, bounds, ghost, v.ghostSamplingPaused, renderDelta);
        }
    }
    for (auto& [entityValue, state] : m_avatars)
        if (!state.live)
            deactivateFiltered(entityValue, state);

    for (const auto& [entityValue, intent] : m_petIntents)
    {
        const TownRemotePresentation presentation = presentationFor(entityValue);
        const auto state = m_avatars.find(entityValue);
        const bool remote = m_townRemotes.contains(entityValue);
        if (presentation.detail == TownRemoteDetail::Hidden || !presentation.decorations ||
            state == m_avatars.end() || !state->second.currentEligible)
        {
            releasePet(entityValue);
            continue;
        }
        RenderPose hero;
        if (samplePose(entityValue, alpha, &hero))
        {
            auto& follower = m_petFollowers[entityValue];
            if (!follower)
                follower = std::make_unique<PetFollower>(tierLayer(2), remote);
            follower->setPresentation(true, state->second.translucent ? 77 : 255);
            follower->setPet(intent.petId, intent.spineId);
            follower->present({hero.x, hero.y, hero.z, hero.towardX, hero.towardZ}, renderDelta,
                              presentation.detail == TownRemoteDetail::Reduced ? kReducedPoseInterval : 0.0f);
        }
        else
            releasePet(entityValue);
    }
    presentTownHotspots(renderDelta);
}

ax::Rect AvatarPresenter::projectedBounds(const AvatarState& state) const
{
    if (state.avatar)
        return projectRect(state.avatar->localSkeletonBounds(), *state.avatar, *m_entityLayer);
    return projectRect(state.skeleton->getBoundingBox(), *state.skeleton->getParent(), *m_entityLayer);
}

bool AvatarPresenter::drawnInFront(const AvatarState& player, const AvatarState& hotspot)
{
    if (player.tier != hotspot.tier)
        return player.tier > hotspot.tier;
    auto* playerNode = displayNode(player);
    auto* hotspotNode = displayNode(hotspot);
    if (playerNode->getLocalZOrder() != hotspotNode->getLocalZOrder())
        return playerNode->getLocalZOrder() > hotspotNode->getLocalZOrder();
    const auto& children = playerNode->getParent()->getChildren();
    return children.getIndex(playerNode) > children.getIndex(hotspotNode);
}

void AvatarPresenter::presentTownHotspots(float renderDelta)
{
    // 先采用本帧位置排序，确保同深度比较使用实际绘制顺序。
    if (!m_townHotspots.empty())
        for (const auto& [_, layer] : m_tierLayers)
            layer->sortAllChildren();
    struct Hotspot
    {
        const AvatarState* state;  // 已存在且可见的门身体。
        ax::Rect zone;             // 门中央六成宽、底部七成高的保护区。
    };
    std::vector<Hotspot> hotspots;
    hotspots.reserve(m_townHotspots.size());
    for (const auto entity : m_townHotspots)
    {
        const auto it = m_avatars.find(entity.value);
        if (it == m_avatars.end() || !it->second.currentEligible)
            continue;
        const auto& state = it->second;
        auto* node = displayNode(state);
        if (!node || !node->isVisible() || (state.avatar && !state.avatar->isReady()))
            continue;
        const ax::Rect bounds = projectedBounds(state);
        hotspots.push_back({&state, {bounds.origin.x + bounds.size.width * 0.2f, bounds.origin.y,
                                    bounds.size.width * 0.6f, bounds.size.height * 0.7f}});
    }
    const float delta = std::max(0.0f, renderDelta);
    for (const auto& [entityValue, _] : m_townRemotes)
    {
        const auto it = m_avatars.find(entityValue);
        if (it == m_avatars.end() || !it->second.currentEligible)
            continue;
        auto& state = it->second;
        auto* node = displayNode(state);
        if (!node || !node->isVisible() || (state.avatar && !state.avatar->isReady()))
            continue;
        if (entityValue == m_followEntity.value || entityValue == m_townImportantEntity.value)
        {
            state.hotspotFaded = false;
            state.opacity = state.opacityFrom = state.opacityTarget = 255.0f;
            state.hotspotClearSeconds = state.opacityElapsed = 0.0f;
            applyComposedOpacity(state);
            continue;
        }
        float ratio = 0.0f;
        const ax::Rect bounds = projectedBounds(state);
        for (const auto& hotspot : hotspots)
            if (drawnInFront(state, *hotspot.state))
                ratio = std::max(ratio, overlapRatio(bounds, hotspot.zone));
        if (ratio >= 0.15f)
        {
            state.hotspotFaded = true;
            state.hotspotClearSeconds = 0.0f;
        }
        else if (ratio < 0.05f)
        {
            state.hotspotClearSeconds = std::min(0.15f, state.hotspotClearSeconds + delta);
            if (state.hotspotClearSeconds >= 0.15f)
                state.hotspotFaded = false;
        }
        else
            state.hotspotClearSeconds = 0.0f;
        const float target = state.hotspotFaded ? 51.0f : 255.0f;
        if (target != state.opacityTarget)
        {
            state.opacityFrom = state.opacity;
            state.opacityTarget = target;
            state.opacityElapsed = 0.0f;
        }
        const float duration = state.hotspotFaded ? 0.12f : 0.22f;
        state.opacityElapsed = std::min(duration, state.opacityElapsed + delta);
        const float fraction = std::min(state.opacityElapsed / duration, 1.0f);
        state.opacity = state.opacityFrom + (state.opacityTarget - state.opacityFrom) * fraction;
        applyComposedOpacity(state);
    }
}

bool AvatarPresenter::presentationReady() const
{
    for (const auto& view : m_visuals)
    {
        if (view.kind != sim::VisualEntityKind::Role || m_townRemotes.contains(view.entity.value))
            continue;

        const auto it = m_avatars.find(view.entity.value);
        if (it == m_avatars.end() || !displayNode(it->second))
            return false;
        if (!it->second.currentEligible)
            return false;
    }
    return true;
}

void AvatarPresenter::driveBodyTime(AvatarState& state, const sim::VisualEntityView& view,
                                    const sim::BossWarningView& warning, float renderDelta, uint64_t frame,
                                    Fixed worldDtMs, Fixed logicDt, bool motionChanged, bool logicalPoseOnly)
{
    const int targetMs = static_cast<int>(view.timeMs.toInt());
    const bool roleWarning = view.kind == sim::VisualEntityKind::Role && warning.blocking;
    // 连续观察到的角色进入组暂停时沿用显示相位；解除阻塞或活动警告换发生身份才重新锚定。
    const bool warningReset = state.warningClockActive &&
                              (!roleWarning || state.warningRoomId != warning.roomId ||
                               state.warningStartFrame != warning.startFrame);
    const bool rewound = state.hasSimTime &&
                         (frame < state.lastLogicFrame ||
                          (view.kind == sim::VisualEntityKind::Role && !motionChanged &&
                           view.timeMs < state.lastViewTimeMs));
    const bool reset = !state.hasSimTime || state.needsResync || motionChanged || warningReset || rewound;
    if (!state.hasSimTime || state.lastLogicFrame != frame || reset)
    {
        state.simMoving      = !state.hasSimTime || targetMs != state.lastSimTimeMs;
        state.lastSimTimeMs  = targetMs;
        state.lastLogicFrame = frame;
        state.hasSimTime     = true;
    }
    state.lastViewTimeMs = view.timeMs;
    state.warningClockActive = roleWarning;
    state.warningRoomId = roleWarning ? warning.roomId : 0;
    state.warningStartFrame = roleWarning ? warning.startFrame : 0;

    const int shownMs = state.avatar ? state.avatar->getCurrentTimeMs()
                                     : static_cast<int>(std::lround(state.skeletonTimeSeconds * 1000.0f));
    const int durationMs = state.avatar ? state.avatar->durationMs()
                                        : static_cast<int>(std::lround(state.skeletonDurationSeconds * 1000.0f));
    const int driftMs    = view.loop ? wrappedDrift(shownMs, targetMs, durationMs) : targetMs - shownMs;
    // 允许偏差为一逻辑帧的该动作时间（含 actionScale），避免快动作每 tick 被当成跳转。
    const int driftLimit = std::max(
        1, static_cast<int>(std::lround((logicDt * view.actionScale).toFloatForRender())));
    // 公开视图没有出生或动作发生锚点。首次观察与回退只选逻辑姿态，不补算警告经过时间。
    const bool seek = reset || (!roleWarning && (logicalPoseOnly || std::abs(driftMs) > driftLimit));
    float advanceSeconds = 0.0f;
    if (seek)
    {
        if (state.avatar)
            state.avatar->seek(targetMs);
        else
        {
            state.skeletonTimeSeconds = view.timeMs.toFloatForRender() / 1000.0f;
            state.skeleton->seekCurrentTrack(0, state.skeletonTimeSeconds);
            state.skeleton->update(0.0f);
        }
        state.simMoving = false;
    }
    else if (roleWarning)
    {
        // 组暂停只停止逻辑更新，身体仍吃渲染 delta；actionScale 为零的顿帧不被解除。
        advanceSeconds = renderDelta * view.actionScale.toFloatForRender();
    }
    else if (state.simMoving)
    {
        const float worldScale = worldDtMs.toFloatForRender() / logicDt.toFloatForRender();
        const float speed      = view.actionScale.toFloatForRender() * worldScale;
        advanceSeconds = renderDelta * speed;
    }
    if (advanceSeconds > 0.0f)
    {
        if (state.avatar)
            state.avatar->advance(advanceSeconds);
        else
        {
            state.skeleton->update(advanceSeconds);
            state.skeletonTimeSeconds += advanceSeconds;
            if (state.skeletonDurationSeconds > 0.0f)
                state.skeletonTimeSeconds = view.loop
                    ? std::fmod(state.skeletonTimeSeconds, state.skeletonDurationSeconds)
                    : std::min(state.skeletonTimeSeconds, state.skeletonDurationSeconds);
        }
    }
    if (state.avatar)
        state.avatar->stepAccessories(renderDelta);
}

AvatarPresenter::RenderPose AvatarPresenter::interpolatePose(const AvatarState& state, float alpha)
{
    const VisualPos shown = state.track.display(alpha);
    RenderPose pose;
    pose.x       = shown.x;
    pose.y       = shown.y;
    pose.z       = shown.z;
    pose.towardX = state.towardX;
    pose.towardZ = state.towardZ;
    return pose;
}

void AvatarPresenter::presentGroundAura(AvatarState& state, float x, float floorDepth, float delta, bool visible,
                                        bool controlled)
{
    if (state.roleType == EntityRoleType::kNone || state.groundAuraScale <= 0.0f || !visible || !m_groundAuraLayer)
    {
        releaseGroundAura(state);
        return;
    }
    if (!state.groundAura)
    {
        state.groundAura = MgSkeletonAnimation::createFromCache(2203);
        if (!state.groundAura)
            return;
        state.groundAura->setAutoUpdate(false);
        state.groundAura->setTimeScale(1.0f);
        state.groundAura->setScale(state.groundAuraScale);
    }
    ax::Node* auraLayer = state.roleType == EntityRoleType::kHero ? m_heroGroundAuraLayer : m_groundAuraLayer;
    if (state.groundAura->getParent() != auraLayer)
        auraLayer->addChild(state.groundAura);

    const std::string motion = controlled ? "action" : (state.roleType == EntityRoleType::kBoss ? "boss" : "");
    if (state.groundAuraMotion != motion)
    {
        state.groundAura->clearTracks();
        state.groundAura->setSlotsToSetupPose();
        if (!motion.empty() && !state.groundAura->setAnimation(0, motion, true))
            MG_LOG_W("AvatarPresenter: ground aura animation '{}' is unavailable", motion);
        state.groundAuraMotion = motion;
        state.groundAura->update(0.0f);
    }
    state.groundAura->setVisible(visible);
    state.groundAura->setPosition(x, floorDepth);
    state.groundAura->setLocalZOrder(-static_cast<int>(std::floor(floorDepth)));
    if (delta > 0.0f)
        state.groundAura->update(delta);
}

void AvatarPresenter::releaseGroundAura(AvatarState& state)
{
    if (!state.groundAura)
        return;
    state.groundAura->removeFromParent();
    state.groundAura = nullptr;
    state.groundAuraMotion.clear();
}

void AvatarPresenter::presentPhantom(AvatarState& state, sim::VisualRoleActivity activity,
                                     const RenderPose& pose, float renderDelta)
{
    if (!state.avatar || !state.avatar->phantomDesc())
    {
        state.phantom.reset();
        return;
    }
    const auto& desc = *state.avatar->phantomDesc();
    const uint64_t revision = state.avatar->appearanceRevision();
    if (!state.phantom || state.phantomAppearanceRevision != revision)
    {
        state.phantom.reset();
        state.phantom = std::make_unique<AvatarPhantom>(desc);
        state.phantomAppearanceRevision = revision;
    }
    state.phantom->present(*state.avatar, *m_phantomGroundLayer, activity,
                          pose.x, pose.z, pose.towardX, renderDelta);
}

bool AvatarPresenter::renderOffset(uint32_t entityValue, float alpha, VisualPos* out) const
{
    const auto it = m_avatars.find(entityValue);
    if (it == m_avatars.end() || !it->second.currentEligible || !it->second.track.hasSample() || !out)
        return false;
    *out = it->second.track.displayOffset(alpha);
    return true;
}

bool AvatarPresenter::samplePose(uint32_t entityValue, float alpha, RenderPose* out) const
{
    const auto it = m_avatars.find(entityValue);
    if (it == m_avatars.end() || !it->second.currentEligible || !it->second.track.hasSample() || !out)
        return false;
    *out = interpolatePose(it->second, alpha);
    return true;
}

void AvatarPresenter::applyCorrection(Entity entity, const VisualPos& shift)
{
    const auto it = m_avatars.find(entity.value);
    if (it != m_avatars.end())
        it->second.track.applyCorrection(shift);
}

void AvatarPresenter::queueRemoteAppearance(uint32_t entityValue, AvatarState& state)
{
    // 轮转前可能已有旧图集或最后一个挂件回投。初建没有可回退的身体，继续原加载。
    if (state.avatar && state.avatar->isReady())
        state.avatar->cancelPendingAppearance();
    waitForAppearance(entityValue, state);
    state.appearanceDirty = true;
    state.appearanceRejected = false;
}

void AvatarPresenter::reconcileTransformAppearance(const sim::VisualEntityView& view, AvatarState& state)
{
    const bool wasTransformed = state.transformed;
    state.transformed = view.transformOriginal.value != 0;
    bool session = !state.transformed && view.entity == m_followEntity;
    std::shared_ptr<const FashionAppearance> inherited;
    state.appearanceSource = {};
    if (view.returnedToOriginalForm && !state.overrideAppearance)
    {
        state.appearanceSource = view.transformOriginal;
        session = view.transformOriginal == m_followEntity || view.entity == m_followEntity;
        const auto it = m_avatars.find(view.transformOriginal.value);
        if (it != m_avatars.end())
        {
            const auto& original = it->second;
            const auto& outfit = original.overrideAppearance;
            if (outfit && (!original.resolved || original.identity == state.identity) &&
                (!original.retainedIdentity || *original.retainedIdentity == state.identity) &&
                (outfit->roleId == 0 || outfit->roleId == state.roleId))
                inherited = outfit;
        }
    }
    if (state.inheritedAppearance == inherited && state.useSessionFashion == session &&
        (!session || wasTransformed == state.transformed))
        return;
    state.useSessionFashion = session;
    state.inheritedAppearance = std::move(inherited);
    if (state.overrideAppearance || !state.identity.hasMotionFile)
        return;
    if (!state.fashionAvatar)
    {
        // 显式时装与共享骨架不能在同一节点上互换。
        releaseDormantNode(state);
        state.poolKey.clear();
    }
    state.creationFailed = state.resSpineId == 0;
    if (m_townRemotes.contains(view.entity.value))
    {
        queueRemoteAppearance(view.entity.value, state);
        return;
    }
    state.appearanceDirty = true;
    state.appearanceRejected = false;
}

FashionAppearance AvatarPresenter::buildRoleAppearance(const AvatarState& state)
{
    FashionAppearance appearance;
    if (state.overrideAppearance)
        appearance = *state.overrideAppearance;
    else if (state.inheritedAppearance)
        appearance = *state.inheritedAppearance;
    else if (state.useSessionFashion)
    {
        appearance = gameui::buildSessionFashionAppearance();
        if (state.transformed && appearance.roleId != 0 && appearance.roleId != state.roleId)
            appearance = {};
    }
    if (appearance.roleId == 0)
        appearance.roleId = state.roleId;
    return appearance;
}

void AvatarPresenter::setPet(int32_t petId, int32_t spineId)
{
    setEntityPet(m_followEntity, petId, spineId);
}

void AvatarPresenter::clearPet()
{
    clearEntityPet(m_followEntity);
}

void AvatarPresenter::setEntityPet(Entity entity, int32_t petId, int32_t spineId)
{
    if (entity.value == 0 || petId == 0)
    {
        clearEntityPet(entity);
        return;
    }
    const auto previous = m_petIntents.find(entity.value);
    const bool changed = previous == m_petIntents.end() || previous->second.petId != petId ||
                          previous->second.spineId != spineId;
    m_petIntents[entity.value] = {petId, spineId};
    const auto state = m_avatars.find(entity.value);
    // 装备意图可以先于地图和身体。节点只属于当前有挂载层且合格的身体。
    if (!m_entityLayer || state == m_avatars.end() || !state->second.currentEligible)
    {
        releasePet(entity.value);
        return;
    }
    if (m_viewer.has_value())
    {
        if (changed)
            releasePet(entity.value);
        return;
    }
    // 远端的资源入口统一在 present 中，首个策略可先于身体与宠物意图登记。
    if (m_townRemotes.contains(entity.value))
    {
        const auto presentation = presentationFor(entity.value);
        if (presentation.detail == TownRemoteDetail::Hidden || !presentation.decorations)
            releasePet(entity.value);
        return;
    }
    auto& slot = m_petFollowers[entity.value];
    if (!slot)
        slot = std::make_unique<PetFollower>(tierLayer(2));
    slot->setPet(petId, spineId);
}

void AvatarPresenter::clearEntityPet(Entity entity)
{
    m_petIntents.erase(entity.value);
    releasePet(entity.value);
}

void AvatarPresenter::releasePet(uint32_t entityValue)
{
    const auto it = m_petFollowers.find(entityValue);
    if (it == m_petFollowers.end())
        return;
    it->second->clear();
    m_petFollowers.erase(it);
}

TownRemotePresentation AvatarPresenter::presentationFor(uint32_t entityValue) const
{
    const auto it = m_townRemotes.find(entityValue);
    return it == m_townRemotes.end() ? TownRemotePresentation{TownRemoteDetail::Full, true} : it->second;
}

Entity AvatarPresenter::scheduleRemoteAppearance()
{
    // 先选请求。同步工厂同时占用身体额度，异步初建和换装则可与回投并行。
    Entity request{};
    auto next = m_townRemotes.upper_bound(m_lastRemoteRequest.value);
    for (size_t remaining = m_townRemotes.size(); remaining > 0; --remaining)
    {
        if (next == m_townRemotes.end())
            next = m_townRemotes.begin();
        const auto& [value, policy] = *next++;
        const auto it = m_avatars.find(value);
        if (policy.detail == TownRemoteDetail::Hidden || it == m_avatars.end() || !it->second.live)
            continue;
        const auto& state = it->second;
        if (displayNode(state))
        {
            // 初建尚未落地时改图集会在实体化回调中另发请求，等身体落地后再统一提交。
            if (!state.avatar || !state.appearanceDirty ||
                (!state.avatar->isReady() && !state.avatar->hasSettledFailure()))
                continue;
        }
        else if (!state.resSpineId || state.creationFailed)
            continue;
        request = Entity{value};
        m_lastRemoteRequest = request;
        if (!displayNode(state) && (!state.identity.hasMotionFile ||
            (!state.fashionAvatar && !state.overrideAppearance && !state.inheritedAppearance)))
        {
            m_lastRemoteBody = request;
            return request;
        }
        break;
    }

    next = m_townRemotes.upper_bound(m_lastRemoteBody.value);
    for (size_t remaining = m_townRemotes.size(); remaining > 0; --remaining)
    {
        if (next == m_townRemotes.end())
            next = m_townRemotes.begin();
        const auto& [value, policy] = *next++;
        const auto it = m_avatars.find(value);
        if (policy.detail == TownRemoteDetail::Hidden || it == m_avatars.end() || !it->second.live)
            continue;
        auto& state = it->second;
        if (state.avatar && state.avatar->materializePendingBody())
        {
            state.needsResync = true;
            m_lastRemoteBody = Entity{value};
            break;
        }
    }
    return request;
}

void AvatarPresenter::eraseOverheadHpRow(Entity entity)
{
    std::erase_if(m_overheadHpRows, [entity](const OverheadHpRow& row) { return row.entity == entity; });
}

void AvatarPresenter::invalidateEligibility(uint32_t entityValue, AvatarState& state)
{
    clearBodyDependents(entityValue, state);
    state.waitingForAppearance = false;
    state.track = PoseTrack{};
    state.bodyShakeActive = false;
    resetHitFlash(state);
    // 已发出的残影仍由 update 逐帧消退。
    m_effects.erase(entityValue);
}

void AvatarPresenter::waitForAppearance(uint32_t entityValue, AvatarState& state)
{
    clearBodyDependents(entityValue, state);
    state.waitingForAppearance = state.live && state.resolved &&
                                 presentationFor(entityValue).detail != TownRemoteDetail::Hidden;
    // 候选树首次加载也会经过这里，保留交接的残影相位直到当前身体可采样。
    if (m_effects.active(entityValue))
        m_effects.setProtectionOutline(entityValue, {});
}

void AvatarPresenter::clearBodyDependents(uint32_t entityValue, AvatarState& state)
{
    state.currentEligible = false;
    eraseOverheadHpRow(Entity{entityValue});
    state.needsResync = true;
    state.poseElapsed = 0.0f;
    m_buffSpines.remove(entityValue);
    releaseBuffAnchors(state);
    releaseGroundAura(state);
    releasePet(entityValue);
    state.phantom.reset();
}

void AvatarPresenter::deactivateFiltered(uint32_t entityValue, AvatarState& state)
{
    invalidateEligibility(entityValue, state);
    releaseDormantNode(state);
}

void AvatarPresenter::retireEntity(Entity entity)
{
    eraseOverheadHpRow(entity);
    clearEntityPet(entity);
    m_buffSpines.remove(entity.value);
    m_effects.erase(entity.value);
    m_townRemotes.erase(entity.value);
    const auto state = m_avatars.find(entity.value);
    if (state != m_avatars.end())
    {
        releaseNode(state->second);
        m_avatars.erase(state);
    }
}

void AvatarPresenter::setTownRemotePresentation(Entity entity, TownRemotePresentation presentation)
{
    const auto previous = presentationFor(entity.value);
    m_townRemotes[entity.value] = presentation;
    const auto it = m_avatars.find(entity.value);
    if (it != m_avatars.end())
    {
        auto& state = it->second;
        if (previous.detail != presentation.detail || previous.decorations != presentation.decorations)
            invalidateEligibility(entity.value, state);
        // 显式登记后的身体不进入战斗共享池。
        state.poolKey.clear();
        if (previous.detail != presentation.detail)
            state.needsResync = true;
        if (presentation.detail == TownRemoteDetail::Hidden)
            suspendTownRemote(entity.value, state);
        else if (!presentation.decorations && state.avatar)
            state.avatar->setDecorationsEnabled(false);
    }
    if (presentation.detail == TownRemoteDetail::Hidden || !presentation.decorations)
    {
        m_buffSpines.remove(entity.value);
        releasePet(entity.value);
        m_effects.suppress(entity.value);
        if (it != m_avatars.end())
            it->second.phantom.reset();
    }
}

void AvatarPresenter::clearTownRemotePresentation(Entity entity)
{
    m_effects.suppress(entity.value);
    retireEntity(entity);
}

void AvatarPresenter::suspendTownRemote(uint32_t entityValue, AvatarState& state)
{
    invalidateEligibility(entityValue, state);
    state.presentationActive = false;
    state.needsResync = true;
    state.poseElapsed = 0.0f;
    m_effects.suppress(entityValue);
    if (state.avatar)
    {
        // 未完成的初始部件不进入缓存，令牌失效后回调不能再创建节点。
        if (!state.avatar->isReady())
            releaseDormantNode(state);
        else
        {
            state.avatar->setPresentationActive(false);
            state.avatar->setDecorationsEnabled(false);
        }
    }
    else if (state.skeleton)
    {
        state.skeleton->setAutoUpdate(false);
        state.skeleton->setVisible(false);
    }
}

void AvatarPresenter::releaseDormantNode(AvatarState& state)
{
    releaseNode(state);
    state.motionName.clear();
    state.entryId.clear();
    state.hasSimTime = false;
    state.presentationActive = false;
    state.needsResync = true;
    state.poseElapsed = 0.0f;
}

ax::Node* AvatarPresenter::displayNode(const AvatarState& state)
{
    if (state.avatar)
        return state.avatar;
    return state.skeleton;
}

void AvatarPresenter::applyComposedOpacity(AvatarState& state)
{
    if (auto* node = displayNode(state))
    {
        node->setCascadeOpacityEnabled(true);
        node->setOpacity(static_cast<uint8_t>(std::lround(state.opacity * (state.translucent ? 0.3f : 1.0f))));
    }
}

void AvatarPresenter::applyStateIntensity(AvatarState& state)
{
    if (state.hitFlashMaterial)
        state.hitFlashMaterial->restore();
    if (auto* node = displayNode(state))
        applyIntensity(*node, state.intensity);

    const float intensity = state.hitFlash.intensity(state.intensity);
    MgSkeletonAnimation* body = state.skeleton;
    if (state.avatar)
    {
        // SpineBody 使用固定身体层；光环、待机挂件与其它子节点不参与命中闪光。
        for (auto* child : state.avatar->getChildren())
            if (child->getLocalZOrder() == AvatarAccessoryRules::kBodyZOrder)
                if (auto* skeleton = dynamic_cast<MgSkeletonAnimation*>(child))
                {
                    body = skeleton;
                    break;
                }
    }
    if (!body || intensity == state.intensity)
    {
        state.hitFlashMaterial.reset();
        return;
    }
    if (!state.hitFlashMaterial)
        state.hitFlashMaterial = std::make_unique<HitFlashMaterial>();
    state.hitFlashMaterial->apply(*body, intensity, state.intensity);
}

void AvatarPresenter::resetHitFlash(AvatarState& state)
{
    state.hitFlash.reset();
    state.hitFlashMaterial.reset();
}

void AvatarPresenter::invalidateContinuousEffects()
{
    m_overheadHpRows.clear();
    m_effects.clear();
    for (auto& [_, state] : m_avatars)
    {
        state.currentEligible = false;
        state.waitingForAppearance = false;
        state.track = PoseTrack{};
        state.needsResync = true;
        resetHitFlash(state);
    }
    m_hitFlashFrame.reset();
}

void AvatarPresenter::createBuffAnchors(AvatarState& state, int32_t tier)
{
    releaseBuffAnchors(state);
    auto& layer = tierLayer(tier);
    state.buffBack = ax::Node::create();
    state.buffBack->setName("buff_back");
    layer.addChild(state.buffBack, -1);
    state.buffFront = ax::Node::create();
    state.buffFront->setName("buff_front");
    layer.addChild(state.buffFront, 1);
}

void AvatarPresenter::releaseBuffAnchors(AvatarState& state)
{
    if (state.buffFront)
    {
        state.buffFront->removeFromParent();
        state.buffFront = nullptr;
    }
    if (state.buffBack)
    {
        state.buffBack->removeFromParent();
        state.buffBack = nullptr;
    }
}

void AvatarPresenter::reconcileBuffSpines(const sim::World& world,
                                          const sim::VisualEntityView& view,
                                          const AvatarState& state,
                                          TownRemotePresentation presentation)
{
    if (view.kind != sim::VisualEntityKind::Role)
        return;
    if (!state.currentEligible || presentation.detail == TownRemoteDetail::Hidden || !presentation.decorations)
    {
        m_buffSpines.remove(view.entity.value);
        return;
    }
    if (!state.buffFront || !state.buffBack)
        return;

    sim::view::collectBuffPresentation(world, view.entity, m_buffPresentationViews);
    m_buffSpineFacts.clear();
    for (const auto& active : m_buffPresentationViews)
    {
        sim::BuffSpine fact;
        fact.serial = active.serial;
        fact.buffId = active.buffId;
        const auto* definition = conf::Config::instance().find<conf::battle::BuffDef>(active.buffId);
        if (!definition || definition->presentation.spineId <= 0)
        {
            fact.stage = 0;
        }
        else
        {
            fact.spineId = definition->presentation.spineId;
            if (active.removing)
            {
                const auto& step = definition->presentation.spineStep;
                fact.stage = step.size() >= 3 && step[2] == 1 ? 3 : 0;
            }
            else
            {
                const auto& step = definition->presentation.spineStep;
                fact.stage = !step.empty() && step[0] == 1 ? 1 : 2;
            }
        }
        m_buffSpineFacts.push_back(fact);
    }
    m_buffSpines.reconcileEntity(view.entity, state.roleId, state.buffFront, state.buffBack, m_buffSpineFacts);
}

void AvatarPresenter::reconcileGhost(const sim::VisualEntityView& view, const AvatarState& state,
                                    TownRemotePresentation presentation)
{
    const bool active = state.currentEligible && view.ghostActive && presentation.decorations &&
                        presentation.detail != TownRemoteDetail::Hidden;
    if (view.kind == sim::VisualEntityKind::Role)
    {
        const auto& role = conf::Config::instance().get<conf::battle::RoleDef>(view.configId);
        if (active && !role.ghostColor)
        {
            MG_LOG_E("AvatarPresenter: active Ghost role {} has no authored color", view.configId);
            MG_ASSERT(false && "Active Ghost role requires an authored color");
            m_effects.setGhostActive(view.entity.value, false);
            return;
        }
        if (role.ghostColor)
        {
            const auto& rgb = role.ghostColor->rgb;
            m_effects.setGhostColor(view.entity.value,
                state.overrideGhostColor.value_or(ax::Color3B(rgb.r, rgb.g, rgb.b)));
        }
    }
    else
        m_effects.setGhostColor(view.entity.value, ax::Color3B::WHITE);
    m_effects.setGhostActive(view.entity.value, active);
}


bool AvatarPresenter::acquirePooled(AvatarState& state)
{
    const auto it = m_pool.find(state.poolKey);
    if (it == m_pool.end() || it->second.empty())
        return false;
    const PooledNode pooled = it->second.back();
    it->second.pop_back();
    --m_poolCount;
    state.avatar   = pooled.avatar;
    state.skeleton = pooled.skeleton;
    // 池中节点仅剩入池时的那一份引用：改为 autorelease，保证节点存活到随后的 addChild 接管引用，
    // 直接 release 会让引用计数归零并立即析构。
    if (state.avatar)
        state.avatar->autorelease();
    else
        state.skeleton->autorelease();
    return true;
}

void AvatarPresenter::releaseNode(AvatarState& state)
{
    state.currentEligible = false;
    state.presentationActive = false;
    if (state.avatar)
        state.avatar->setPresentationActive(false);
    else if (state.skeleton)
        state.skeleton->setAutoUpdate(false);
    resetHitFlash(state);
    state.phantom.reset();
    releaseGroundAura(state);
    releaseBuffAnchors(state);
    ax::Node* node = displayNode(state);
    if (!node)
        return;
    const PooledNode released{state.avatar, state.skeleton};
    state.avatar = nullptr;
    state.skeleton = nullptr;
    if (state.poolKey.empty() || m_poolCount >= m_poolCapacity)
    {
        node->removeFromParent();
        return;
    }
    auto& bucket = m_pool[state.poolKey];
    const auto limit = m_poolLimits.find(state.poolKey);
    if (bucket.size() >= (limit == m_poolLimits.end() ? kPoolMaxPerKey : limit->second))
    {
        node->removeFromParent();
        return;
    }
    // 复位表现层改过的节点属性；动作与时间在复用时由 setMotion/seek 重新设置。
    node->retain();
    node->removeFromParent();
    node->setColor(ax::Color3B::WHITE);
    node->setOpacity(255);
    node->setScale(1.0f);
    node->setLocalZOrder(0);
    node->setVisible(true);
    applyIntensity(*node, 1.0f);
    if (released.skeleton)
    {
        released.skeleton->clearTracks();
        released.skeleton->setSlotsToSetupPose();
    }
    bucket.push_back(released);
    ++m_poolCount;
}

void AvatarPresenter::resetState(uint32_t entityValue, AvatarState& state)
{
    eraseOverheadHpRow(Entity{entityValue});
    m_effects.erase(entityValue);
    m_buffSpines.remove(entityValue);
    releaseNode(state);
    clearEntityPet(Entity{entityValue});
    state = AvatarState{};
}

void AvatarPresenter::clearPool()
{
    for (auto& [_, bucket] : m_pool)
        for (const PooledNode& pooled : bucket)
        {
            if (pooled.avatar)
                pooled.avatar->release();
            else
                pooled.skeleton->release();
        }
    m_pool.clear();
    m_poolCount = 0;
    m_poolLimits.clear();
    m_poolCapacity = kPoolMaxTotal;
}

size_t AvatarPresenter::ensurePrewarmLimit(const std::string& key, size_t requested)
{
    auto& limit = m_poolLimits[key];
    const size_t requiredLimit = std::max(kPoolMaxPerKey, requested);
    if (requiredLimit > limit)
    {
        m_poolCapacity += requiredLimit - limit;
        limit = requiredLimit;
    }
    return limit;
}

void AvatarPresenter::takePrewarmedEffectsFrom(AvatarPresenter& source)
{
    for (const auto& [key, limit] : source.m_poolLimits)
    {
        ensurePrewarmLimit(key, limit);
        auto& warmed = source.m_pool.at(key);
        auto& staged = m_pool[key];
        // 准备期间双方可能已预热同一外观。保留较满的一桶，另一桶随旧拥有者清理。
        if (warmed.size() < staged.size())
            continue;
        const size_t added = warmed.size() - staged.size();
        staged.swap(warmed);
        m_poolCount += added;
        source.m_poolCount -= added;
    }
}

void AvatarPresenter::prewarmEffects(const std::vector<int32_t>& effectIds)
{
    std::map<std::string, size_t> requestedByKey;
    for (const int32_t id : effectIds)
    {
        const auto& effect = conf::Config::instance().get<conf::battle::EffectDef>(id);
        if (effect.preloadCount <= 0)
            continue;
        const auto spine = AvatarPaths::resolveSpine(effect.resSpineId);
        if (!spine.valid)
            continue;
        const std::string motion = AvatarPaths::motionFileFromSpine(spine.skeleton);
        const std::string key = fmt::format("a:{}:{}", effect.resSpineId, motion);
        // 同外观特效共享池，预建数量按可达配置相加。
        const size_t requested = (requestedByKey[key] += static_cast<size_t>(effect.preloadCount));
        const size_t limit = ensurePrewarmLimit(key, requested);
        auto& bucket = m_pool[key];
        bucket.reserve(limit);
        const AvatarLook look = lookFromRow(effect);
        while (bucket.size() < requested)
        {
            Avatar* avatar = createSharedAvatar(look, spine, motion);
            if (!avatar)
            {
                MG_LOG_W("AvatarPresenter: prewarm effect {} failed", id);
                break;
            }
            avatar->retain();
            bucket.push_back({avatar, nullptr});
            ++m_poolCount;
        }
    }
}

void AvatarPresenter::setEntityLayer(ax::Node& layer)
{
    if (m_entityLayer == &layer)
        return;
    if (m_entityLayer)
        releaseMapNodes();
    m_entityLayer = &layer;
    m_groundAuraLayer = ax::Node::create();
    m_groundAuraLayer->setName("ground_shadow_1");
    m_entityLayer->addChild(m_groundAuraLayer, -1);
    m_heroGroundAuraLayer = ax::Node::create();
    m_heroGroundAuraLayer->setName("ground_shadow_2");
    m_entityLayer->addChild(m_heroGroundAuraLayer, 0);
    m_phantomGroundLayer = ax::Node::create();
    m_phantomGroundLayer->setName("phantom_ground");
    m_entityLayer->addChild(m_phantomGroundLayer, -2);
}

ax::Node& AvatarPresenter::ordinaryShadowLayer()
{
    MG_ASSERT(m_groundAuraLayer && "AvatarPresenter: map shadow layer is required");
    return *m_groundAuraLayer;
}

ax::Node& AvatarPresenter::tierLayer(int32_t tier)
{
    MG_ASSERT(m_entityLayer && "AvatarPresenter: map entity layer is required");
    auto& layer = m_tierLayers[tier];
    if (!layer)
    {
        layer = ax::Node::create();
        layer->setName(fmt::format("tier_{}", tier));
        m_entityLayer->addChild(layer, tier);
    }
    return *layer;
}

void AvatarPresenter::releaseMapNodes(bool preserveContinuousIntent)
{
    m_overheadHpRows.clear();
    // 捕获命令已持有到帧尾的源子树引用；先摘除画布和附着物，再释放身体与共同父层。
    m_effects.releaseMapNodes(preserveContinuousIntent);
    m_buffSpines.clear();
    for (auto& [_, state] : m_avatars)
    {
        resetHitFlash(state);
        state.phantom.reset();
        releaseGroundAura(state);
        releaseBuffAnchors(state);
        if (state.avatar)
            state.avatar->setPresentationActive(false);
        if (ax::Node* node = displayNode(state))
            node->removeFromParent();
        auto appearance = std::move(state.overrideAppearance);
        auto ghostColor = state.overrideGhostColor;
        auto identity = state.resolved ? std::optional<LookIdentity>(state.identity) : state.retainedIdentity;
        state = AvatarState{};
        state.overrideAppearance = std::move(appearance);
        state.overrideGhostColor = ghostColor;
        state.appearanceDirty = state.overrideAppearance != nullptr;
        state.retainedIdentity = identity;
    }
    for (auto& [_, pet] : m_petFollowers)
        pet->clear();
    // 跟随器内部持有不可重绑的 tier 引用，摘下节点后也必须销毁跟随器对象。
    m_petFollowers.clear();
    for (auto& [_, layer] : m_tierLayers)
        layer->removeFromParent();
    m_tierLayers.clear();
    if (m_groundAuraLayer)
        m_groundAuraLayer->removeFromParent();
    if (m_heroGroundAuraLayer)
        m_heroGroundAuraLayer->removeFromParent();
    if (m_phantomGroundLayer)
        m_phantomGroundLayer->removeFromParent();
    m_heroGroundAuraLayer = nullptr;
    m_groundAuraLayer = nullptr;
    m_phantomGroundLayer = nullptr;
    m_entityLayer = nullptr;
    m_visuals.clear();
    m_hitFlashFrame.reset();
    m_buffPresentationViews.clear();
    m_buffSpineFacts.clear();
}

void AvatarPresenter::clear()
{
    releaseMapNodes();
    m_avatars.clear();
    m_petIntents.clear();
    m_townRemotes.clear();
    m_lastRemoteRequest = {};
    m_lastRemoteBody = {};
    m_townHotspots.clear();
    m_townImportantEntity = {};
    m_followEntity = {};
    m_viewer.reset();
    clearPool();
}

bool AvatarPresenter::setEntityAppearance(uint32_t entityValue, const FashionAppearance& appearance)
{
    auto& state = m_avatars[entityValue];
    const auto identity = state.resolved ? std::optional<LookIdentity>(state.identity) : state.retainedIdentity;
    if (identity && (identity->kind != sim::VisualEntityKind::Role ||
                     (appearance.roleId != 0 && appearance.roleId != identity->configId)))
        return false;
    const bool remote = m_townRemotes.contains(entityValue);
    const auto previous = state.overrideAppearance ? state.overrideAppearance : state.inheritedAppearance;
    if (remote && previous && !state.creationFailed && !state.appearanceRejected &&
        (!state.avatar || !state.avatar->hasSettledFailure()) &&
        (previous->roleId == appearance.roleId ||
         (identity && (previous->roleId == 0 || previous->roleId == identity->configId))) &&
        sameOutfit(*previous, appearance))
    {
        // 从继承切到显式意图仍须解除来源绑定，相同装备的在途请求可继续完成。
        state.overrideAppearance = previous;
        state.appearanceSource = {};
        return true;
    }
    state.overrideAppearance = std::make_shared<const FashionAppearance>(appearance);
    state.appearanceSource = {};
    // 原形可能已被过滤。按上次核实的继承关系立即撤销旧回调，不等下一帧重读视图。
    for (const auto& [value, _] : m_townRemotes)
    {
        const auto it = m_avatars.find(value);
        if (it == m_avatars.end() || !entityValue || it->second.appearanceSource.value != entityValue)
            continue;
        auto& target = it->second;
        if (!target.live || !target.fashionAvatar || target.overrideAppearance ||
            (identity && *identity != target.identity) || (appearance.roleId && appearance.roleId != target.roleId))
            continue;
        const bool unchanged = target.inheritedAppearance && sameOutfit(*target.inheritedAppearance, appearance);
        target.inheritedAppearance = state.overrideAppearance;
        if (!unchanged || target.appearanceRejected || (target.avatar && target.avatar->hasSettledFailure()))
            queueRemoteAppearance(value, target);
    }
    // 通过身份校验的新请求可重试初建失败，重新解析前仍按已知身份拒绝过期换装。
    if (state.creationFailed && !displayNode(state))
    {
        state.retainedIdentity = identity;
        state.resolved = false;
    }
    state.creationFailed = false;
    if (remote)
    {
        queueRemoteAppearance(entityValue, state);
        return true;
    }
    waitForAppearance(entityValue, state);
    state.appearanceDirty = true;
    state.appearanceRejected = false;
    if (!state.avatar)
        return true;
    if (!state.avatar->setAppearance(buildRoleAppearance(state)))
    {
        state.appearanceDirty = false;
        state.appearanceRejected = true;
        invalidateEligibility(entityValue, state);
        return false;
    }
    state.appearanceDirty = false;
    state.phantom.reset();
    state.motionName.clear();
    state.entryId.clear();
    state.simMoving = false;
    applyStateIntensity(state);
    return true;
}

bool AvatarPresenter::setEntityIntensity(uint32_t entityValue, float intensity)
{
    auto it = m_avatars.find(entityValue);
    if (it == m_avatars.end())
        return false;
    it->second.intensity = intensity;
    applyStateIntensity(it->second);
    return true;
}

bool AvatarPresenter::setEntityGhostColor(uint32_t entityValue, std::optional<ax::Color3B> color)
{
    const auto it = m_avatars.find(entityValue);
    if (it == m_avatars.end())
        return false;
    auto& state = it->second;
    const auto identity = state.retainedIdentity ? state.retainedIdentity :
        (state.resolved && state.live ? std::optional<LookIdentity>(state.identity) : std::nullopt);
    if (!identity || identity->kind != sim::VisualEntityKind::Role)
        return false;
    state.overrideGhostColor = color;
    return true;
}

void AvatarPresenter::consumeVisualEffect(const sim::PresentationEvent& event)
{
    if (std::holds_alternative<sim::EntitySpawned>(event.payload))
    {
        const auto it = m_avatars.find(event.entity.value);
        if (it != m_avatars.end())
            resetHitFlash(it->second);
        return;
    }
    if (std::holds_alternative<sim::EntityDespawned>(event.payload))
    {
        retireEntity(event.entity);
        return;
    }
    if (const auto* rejected = std::get_if<sim::CastRejected>(&event.payload))
    {
        if (event.entity == m_followEntity && isMappedSkillKey(rejected->key))
        {
            auto it = m_avatars.find(event.entity.value);
            // 本人换装时仍可在已显示的旧身体上反馈拒绝，不等待远端请求或新图集。
            if (it != m_avatars.end() && (it->second.currentEligible ||
                (it->second.waitingForAppearance && it->second.avatar && it->second.avatar->isReady())))
            {
                it->second.bodyShakeActive = true;
                it->second.bodyShakeElapsed = 0.0f;
            }
        }
        return;
    }
    const auto avatar = m_avatars.find(event.entity.value);
    if (const auto* hit = std::get_if<sim::HitImpact>(&event.payload))
    {
        if (avatar != m_avatars.end() && (avatar->second.currentEligible || avatar->second.waitingForAppearance) &&
            presentationFor(event.entity.value).detail != TownRemoteDetail::Hidden)
        {
            auto& state = avatar->second;
            state.hitFlash.trigger(hit->critical);
            // present 已经消耗本帧 delta；新命中必须先显示峰值，下帧才开始衰减。
            applyStateIntensity(state);
        }
        return;
    }
    if (const auto* buff = std::get_if<sim::BuffSpine>(&event.payload))
    {
        const bool canPresent = avatar != m_avatars.end() && avatar->second.currentEligible &&
                                presentationFor(event.entity.value).detail != TownRemoteDetail::Hidden &&
                                presentationFor(event.entity.value).decorations;
        m_buffSpines.consume(event, canPresent ? avatar->second.roleId : 0,
                             canPresent ? avatar->second.buffFront : nullptr,
                             canPresent ? avatar->second.buffBack : nullptr);
        return;
    }
    // 反射事件仍是诊断事实；持续描边在捕获前从当前 Buff 所有权核对。
}

void AvatarPresenter::presentPortalDenied(Entity portalEntity)
{
    const auto view = std::find_if(m_visuals.begin(), m_visuals.end(), [portalEntity](const auto& candidate) {
        return candidate.entity == portalEntity;
    });
    if (view == m_visuals.end() || view->kind != sim::VisualEntityKind::Portal)
        return;

    const auto stateIt = m_avatars.find(portalEntity.value);
    if (stateIt == m_avatars.end() || !stateIt->second.currentEligible)
        return;
    auto& state = stateIt->second;
    if (state.portalDeniedBaseMotion)
        return;
    auto* node = displayNode(state);
    if (!node)
        return;

    const auto* config = conf::Config::instance().find<conf::PortalConfig>(view->configId);
    if (!config)
    {
        MG_LOG_W("AvatarPresenter: PortalDenied portal config {} is unavailable", view->configId);
        return;
    }
    const auto animation = resolvePortalDeniedAnimation(*config);
    if (!animation)
    {
        MG_LOG_W("AvatarPresenter: PortalDenied animation row is unavailable for portal config {}", view->configId);
        return;
    }

    const AvatarState::MotionTriple baseMotion{view->motionName, view->entryId, view->loop};
    bool started = false;
    if (state.avatar)
    {
        state.avatar->setMotion(animation->name, state.entryId, animation->loop);
        started = true;
    }
    else
    {
        state.skeleton->setSlotsToSetupPose();
        started = state.skeleton->setAnimation(0, animation->name, animation->loop).valid();
        if (!started)
            MG_LOG_W("AvatarPresenter: PortalDenied animation '{}' is unavailable for portal {}",
                     animation->name, portalEntity.value);
        else
            state.skeletonDurationSeconds = state.skeleton->findAnimation(animation->name).duration();
    }
    if (!started)
        return;

    state.portalDeniedBaseMotion = baseMotion;
    state.motionName = animation->name;
    state.loop = animation->loop;
}

void AvatarPresenter::clearPortalDeniedOverrides()
{
    for (auto& [_, state] : m_avatars)
        state.portalDeniedBaseMotion.reset();
}

bool AvatarPresenter::hasSettledFailure() const
{
    for (const auto& view : m_visuals)
    {
        if (view.kind != sim::VisualEntityKind::Role || m_townRemotes.contains(view.entity.value))
            continue;
        const auto it = m_avatars.find(view.entity.value);
        if (it == m_avatars.end())
            continue;
        if (it->second.appearanceRejected || it->second.creationFailed)
            return true;
        if (it->second.avatar && it->second.avatar->hasSettledFailure())
            return true;
    }
    return false;
}

void AvatarPresenter::copyGuardedIntentsFrom(const AvatarPresenter& source)
{
    m_viewer = source.m_viewer;
    m_followEntity = source.m_followEntity;
    m_petIntents = source.m_petIntents;
    m_townRemotes = source.m_townRemotes;
    m_townHotspots = source.m_townHotspots;
    m_townImportantEntity = source.m_townImportantEntity;
    for (const auto& [entityValue, src] : source.m_avatars)
    {
        auto& dst = m_avatars[entityValue];
        dst.overrideAppearance = src.overrideAppearance;
        dst.overrideGhostColor = src.overrideGhostColor;
        dst.appearanceDirty = src.overrideAppearance != nullptr;
        dst.retainedIdentity = src.resolved ? std::optional<LookIdentity>(src.identity) : src.retainedIdentity;
        dst.useSessionFashion = src.useSessionFashion;
        dst.roleId = src.roleId;
    }
}

void AvatarPresenter::takeContinuousClocksFrom(AvatarPresenter& source)
{
    for (auto& [entityValue, dst] : m_avatars)
    {
        const auto it = source.m_avatars.find(entityValue);
        if (it == source.m_avatars.end())
            continue;
        const auto& src = it->second;
        const auto dstIdentity = dst.resolved ? std::optional<LookIdentity>(dst.identity) : dst.retainedIdentity;
        const auto srcIdentity = src.resolved ? std::optional<LookIdentity>(src.identity) : src.retainedIdentity;
        if (!dstIdentity || !srcIdentity || *dstIdentity != *srcIdentity)
            continue;
        m_effects.takeGhostPhaseFrom(entityValue, source.m_effects);
        dst.track = src.track;
        dst.hitFlash = src.hitFlash;
        dst.intensity = src.intensity;
        dst.skeletonTimeSeconds = src.skeletonTimeSeconds;
        dst.skeletonDurationSeconds = src.skeletonDurationSeconds;
        dst.lastSimTimeMs = src.lastSimTimeMs;
        dst.lastViewTimeMs = src.lastViewTimeMs;
        dst.lastLogicFrame = src.lastLogicFrame;
        dst.hasSimTime = src.hasSimTime;
        dst.simMoving = src.simMoving;
        dst.warningClockActive = src.warningClockActive;
        dst.warningRoomId = src.warningRoomId;
        dst.warningStartFrame = src.warningStartFrame;
        dst.hiddenSeconds = src.hiddenSeconds;
        dst.poseElapsed = src.poseElapsed;
        dst.opacity = src.opacity;
        dst.opacityFrom = src.opacityFrom;
        dst.opacityTarget = src.opacityTarget;
        dst.opacityElapsed = src.opacityElapsed;
        dst.hotspotFaded = src.hotspotFaded;
        dst.hotspotClearSeconds = src.hotspotClearSeconds;
        dst.bodyShakeActive = src.bodyShakeActive;
        dst.bodyShakeElapsed = src.bodyShakeElapsed;
    }
    m_hitFlashFrame = source.m_hitFlashFrame;
}

void AvatarPresenter::rebindEntityLayer(ax::Node& layer)
{
    if (m_entityLayer == &layer)
        return;
    if (!m_entityLayer)
    {
        setEntityLayer(layer);
        return;
    }
    // 摘下会释放旧父层的引用；帧池可能早已排空，因此搬迁期间单独持有。
    // 宠物跟随器持有不可改绑的 tier 引用，必须随同一节点对象一起搬迁。
    const auto reparent = [](ax::Node* child, ax::Node& parent, int zOrder) {
        if (!child)
            return;
        child->retain();
        child->removeFromParentAndCleanup(false);
        parent.addChild(child, zOrder);
        child->release();
    };
    m_entityLayer = &layer;
    reparent(m_phantomGroundLayer, *m_entityLayer, -2);
    reparent(m_groundAuraLayer, *m_entityLayer, -1);
    reparent(m_heroGroundAuraLayer, *m_entityLayer, 0);
    for (auto& [tier, child] : m_tierLayers)
        reparent(child, *m_entityLayer, tier);
}

NS_MG_END

#endif
