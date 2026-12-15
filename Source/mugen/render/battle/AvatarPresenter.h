#pragma once

#include "mugen/core/StdC.h"
#include "mugen/sim/World.h"
#include "mugen/sim/present/PresentationEvent.h"
#include "mugen/sim/view/WorldView.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/avatar/render/Avatar.h"
#    include "mugen/render/battle/AvatarPhantom.h"
#    include "mugen/render/battle/PetFollower.h"
#    include "mugen/render/battle/PoseTrack.h"
#    include "mugen/render/battle/AvatarVisualEffects.h"
#    include "mugen/render/battle/BuffSpinePresenter.h"
#    include "mugen/render/battle/HitFlashEnvelope.h"
#    include "mugen/render/battle/HitFlashMaterial.h"
#    include "mugen/render/battle/TownPresentation.h"
#    include "mugen/render/spine/MgSkeletonAnimation.h"

#    include <map>
#    include <memory>
#    include <optional>
#    include <span>
#    include <string>
#    include <vector>

NS_MG_BEGIN

// 本次呈现中可立即借用的头顶生命事实，不持有模拟或显示节点。
struct OverheadHpRow
{
    // 完整代际角色句柄。
    Entity entity{};
    // 当前角色配置身份。
    int32_t configId = 0;
    // 已纠正并插值的身体坐标加配置顶点偏移。
    ax::Vec2 anchor{};
    // 公开视图给出的规范生命比例。
    float hpRatio = 0.0f;
};

class AvatarPresenter
{
public:
    void present(sim::World& world, float alpha, float renderDelta);
    // 仅控制公开视图的观察者投影，与镜头跟随和装备拥有者独立。
    void setViewerContext(sim::view::ViewerContext viewer);
    // 借用至下一次呈现、修改、释放或生命周期消费；消费事件后必须重新取得。
    std::span<const OverheadHpRow> overheadHpRows() const noexcept { return m_overheadHpRows; }
    // 检查主角与普通 Role 的初始资源；登记的城镇远端不阻塞入场加载。
    bool presentationReady() const;
    // 普通 Role 的身体或换装已结算失败；城镇远端与在途异步不算。
    bool hasSettledFailure() const;
    // 复制身份校验的外观、宠物、观察者与城镇预算意图，不移动节点或时钟。
    void copyGuardedIntentsFrom(const AvatarPresenter& source);
    // 仅对实体句柄与外观身份都匹配的条目搬迁连续时钟。
    void takeContinuousClocksFrom(AvatarPresenter& source);
    // 把已有层级改挂到新 entity 层，临时持有节点并保留后代、调度器和宠物层引用。
    void rebindEntityLayer(ax::Node& layer);
    void setFollowEntity(Entity entity) { m_followEntity = entity; }
    void setPet(int32_t petId, int32_t spineId);
    void clearPet();
    // 回滚把实体当前帧的模拟位置改写了 shift（新 - 旧，渲染单位）：平移其插值轨迹并平滑消化这次跳变。
    void applyCorrection(Entity entity, const VisualPos& shift);
    // 为任意实体绑定/清除宠物（城镇远端玩家或本地玩家）。
    void setEntityPet(Entity entity, int32_t petId, int32_t spineId);
    void clearEntityPet(Entity entity);
    // 城镇名单在第一次下发外观或宠物前登记预算。
    void setTownRemotePresentation(Entity entity, TownRemotePresentation presentation);
    // 实体移除时同时清理登记、外观意图和独立装饰节点。
    void clearTownRemotePresentation(Entity entity);
    // 仅登记真实生成的门；重要交互对象不参与遮挡淡化。
    void setTownHotspots(const std::vector<Entity>& entities) { m_townHotspots = entities; }
    void setTownImportantEntity(Entity entity) { m_townImportantEntity = entity; }
    void clear();
    // 先由调用方清理共享层上的 NPC，再释放地图节点；保留身份校验的外观、宠物与城镇策略意图。
    void releaseMapNodes(bool preserveContinuousIntent = false);
    // 回退时丢弃旧画布和命中提亮；持续效果在下次 present 从公开视图恢复。
    void invalidateContinuousEffects();
    // 地图 entity 层：角色/特效/宠物的显示节点与 tier 子层挂在此节点下。
    void setEntityLayer(ax::Node& layer);
    // 城镇人口与角色共用同一 tier，保证同层按真实纵深交错。
    ax::Node& sharedTierLayer(int32_t tier) { return tierLayer(tier); }
    // 非角色人口也使用普通脚底阴影层，不依赖 Role 类型。
    ax::Node& ordinaryShadowLayer();
    // Re-apply fashion on an already-created exclusive Avatar (town/battle local player).
    bool setEntityAppearance(uint32_t entityValue, const FashionAppearance& appearance);
    // 为已有角色身份覆盖残影颜色；nullopt 恢复角色配置，身份变化会清除此意图。
    bool setEntityGhostColor(uint32_t entityValue, std::optional<ax::Color3B> color);
    // 清空节点复用池（换图时调用，池内骨架按外观分组，跨图基本不会再命中）。
    void clearPool();
    // 战斗加载时按可达特效的配置预建同外观节点。
    void prewarmEffects(const std::vector<int32_t>& effectIds);
    // 首次提交时接管预加载拥有者的空闲特效与容量，不触碰已挂载的节点。
    void takePrewarmedEffectsFrom(AvatarPresenter& source);
    // 应用受击亮度到实体显示节点；返回是否命中已有实体。
    bool setEntityIntensity(uint32_t entityValue, float intensity);
    // 消费瞬态外观事件；持续残影和描边只由当前公开事实决定。
    void consumeVisualEffect(const sim::PresentationEvent& event);
    // 在当前筛选出的同一代传送门上触发一次作者动作；重复事件不重播。
    void presentPortalDenied(Entity portalEntity);
    // 清除传送门拒绝的渲染覆盖，下一次呈现重新采用当前基础动作。
    void clearPortalDeniedOverrides();
    // 在消费完本帧事件后推进 Buff Spine 阶段动画。
    void presentBuffSpines(float renderDelta) { m_buffSpines.present(renderDelta); }
    // 显示位置相对最新逻辑位置的偏移。调试框加上它后与插值后的角色一起移动。
    bool renderOffset(uint32_t entityValue, float alpha, VisualPos* out) const;

private:
    // 实体外观身份：回滚后同一句柄可能指向另一个实体，靠它判断是否需要重建显示节点。
    struct LookIdentity
    {
        // 可视实体种类。
        sim::VisualEntityKind kind = static_cast<sim::VisualEntityKind>(255);
        // 该组配置表中的行 id（角色 id、特效 id 等）。
        int32_t configId = 0;
        // 逻辑侧是否绑定了动作文件（决定走 Avatar 还是直接播放 Spine 动画）。
        bool hasMotionFile = false;

        bool operator==(const LookIdentity&) const = default;
    };

    // 单个实体的渲染状态：外观在首次出现时解析，身份变化（回滚后句柄复用）时重新解析。
    struct AvatarState
    {
        // 传送门基础动作三元组，拒绝覆盖只绑定到这次观察到的三元组。
        struct MotionTriple
        {
            std::string motionName;
            std::string entryId;
            bool loop = true;

            bool operator==(const MotionTriple&) const = default;
        };

        // 绑定动作文件的实体由 Avatar 按渲染帧推进、必要时 seek。
        Avatar* avatar = nullptr;
        // 逻辑侧未绑定动作文件的实体直接按动作名播放 Spine 动画。
        MgSkeletonAnimation* skeleton = nullptr;
        // 装备幻影时才创建；实体状态销毁时同时释放全部随身和地面实例。
        std::unique_ptr<AvatarPhantom> phantom;
        // 幻影绑定的外观版本，保证同资源换装也不会保留旧地面实例。
        uint64_t phantomAppearanceRevision = 0;
        // 地面幻影与实体使用相同配置 tier，独立按生成位置的纵深排序。
        int32_t tier = 0;
        // 外观已解析；无 Spine 资源的实体两者均为空，身份不变时不再重试。
        bool resolved = false;
        // 已解析的身体资源 id；休眠释放节点后仍可按原身份恢复。
        int32_t resSpineId = 0;
        // 已解析外观对应的实体身份。
        LookIdentity identity;
        // 地图节点释放后仍保留身份，防止回滚复用句柄继承另一实体的外观或持续意图。
        std::optional<LookIdentity> retainedIdentity;
        // 显示节点的复用池键；空串表示节点为实例私有（时装角色），销毁时不入池。
        std::string poolKey;
        // 角色专属的地面光圈节点，位于身体层之外并忽略跳跃高度。
        MgSkeletonAnimation* groundAura = nullptr;
        // 地面光圈按角色源表缩放。
        float groundAuraScale = 0.0f;
        // 角色类型用于选择光圈动画。
        EntityRoleType roleType = EntityRoleType::kNone;
        // 当前地面光圈动画，避免每帧重设轨道。
        std::string groundAuraMotion;
        // 冷却拒绝时的渲染层横向抖动，不进入模拟坐标。
        bool bodyShakeActive = false;
        float bodyShakeElapsed = 0.0f;
        // 配置的 Spine 相对偏移（x 随水平朝向、y 向上、z 随纵深朝向）。
        std::vector<int32_t> spineOffset;
        // 位置插值轨迹：previous 为上一逻辑帧，current 为最新逻辑帧，并带回滚纠正偏移。
        PoseTrack track;
        // 最新逻辑帧的水平朝向与纵深朝向（±1）。
        float towardX = 1.0f;
        float towardZ = 1.0f;
        // 是否使用时装外观 Avatar（可热切换骨架与图集）。
        bool fashionAvatar = false;
        // 角色外观是否来自本地会话（使用会话时装与武器）。
        bool useSessionFashion = false;
        // 角色配置 id（用于重建/重算外观）。
        int32_t roleId = 0;
        // 显式下发的外观（远端玩家换装），优先于会话/默认外观。
        std::shared_ptr<const FashionAppearance> overrideAppearance;
        // 仅缓存本次还原使用的不可变外观，原实体换装或回滚后重新核对。
        std::shared_ptr<const FashionAppearance> inheritedAppearance;
        // 原形首次下发装备时可能尚无共享外观，用完整句柄定位正在继承的角色。
        Entity appearanceSource{};
        // 上次呈现是否属于变身后的新形态，回滚脱离组时需撤销会话继承。
        bool transformed = false;
        // 仅属于当前角色身份的颜色覆盖，不改写已发出的残影。
        std::optional<ax::Color3B> overrideGhostColor;
        // 隐藏和排队期间只记录最新完整外观，唤醒后再提交资源更新。
        bool appearanceDirty = false;
        // 最近一次外观提交失败；新请求或身份重置前不能把旧身体视为当前资源。
        bool appearanceRejected = false;
        // 同步工厂返回空或初始资源身份无效；没有身体对象也必须公开结算失败。
        bool creationFailed = false;
        // 本次投影中的当前根已附着、可见、活动且资源就绪，不能由旧轨迹推断。
        bool currentEligible = false;
        // 同身份仍在排队或加载，可接收命中时钟，但不能提供当前外观的姿态。
        bool waitingForAppearance = false;
        // 公开视图决定的可见非敌对隐身，只在根节点合成一次透明度。
        bool translucent = false;
        // 是否正在呈现，以及下次求姿态是否必须直接定位到最新模拟时间。
        bool presentationActive = false;
        bool needsResync = true;
        // 休眠节点缓存年龄和降低精度后的求姿态累积时间，单位秒。
        float hiddenSeconds = 0.0f;
        float poseElapsed = 0.0f;
        // 传送门遮挡的迟滞状态与逐渲染帧透明度过渡。
        bool hotspotFaded = false;
        float hotspotClearSeconds = 0.0f;
        float opacity = 255.0f;
        float opacityFrom = 255.0f;
        float opacityTarget = 255.0f;
        float opacityElapsed = 0.0f;
        std::string motionName;
        std::string entryId;
        // 当前动作是否循环。
        bool loop = true;
        // 上一逻辑帧采样到的 sim 动作时间（毫秒）。
        int lastSimTimeMs = 0;
        // 上次求姿态读取的完整公开时间；同帧的亚毫秒回退也必须重新锚定。
        Fixed lastViewTimeMs;
        // 上一采样对应的逻辑帧号。
        uint64_t lastLogicFrame = 0;
        // 是否已采样过 sim 动作时间。
        bool hasSimTime = false;
        // 最近一个逻辑帧 sim 动作时间是否在推进（顿帧/暂停时为 false）。
        bool simMoving = false;
        // 角色警告期间改用渲染时钟；解除阻塞时必须回到逻辑姿态一次。
        bool warningClockActive = false;
        // 警告所属房间，避免新一轮警告继承上一轮的显示相位。
        int32_t warningRoomId = 0;
        // 警告发生帧，与房间组成发生身份。
        uint64_t warningStartFrame = 0;
        // 手动驱动的原始 Role Spine 时间，单位秒；非角色沿用原调度策略。
        float skeletonTimeSeconds = 0.0f;
        // 原始 Spine 动作时长，用于普通逻辑纠偏的过环比较。
        float skeletonDurationSeconds = 0.0f;
        // 本次遍历是否仍存在，避免每帧创建树形存活集合。
        bool live = false;
        // RoleIntensity 的持久状态亮度，与短暂命中提亮分别保存。
        float intensity = 1.0f;
        // 仅由渲染帧推进的命中亮度包络，独立于动作和模拟顿帧。
        HitFlashEnvelope hitFlash;
        // 只覆盖身体骨架；结束或换装时归还原材质。
        std::unique_ptr<HitFlashMaterial> hitFlashMaterial;
        // Buff Spine 的前后附着锚点，与身体节点保持同一世界变换。
        ax::Node* buffFront = nullptr;
        ax::Node* buffBack = nullptr;
        // 当前传送门基础动作；基础三元组变化会撤销拒绝覆盖。
        std::optional<MotionTriple> portalBaseMotion;
        // 非空表示当前节点仍处于一次拒绝动作覆盖中。
        std::optional<MotionTriple> portalDeniedBaseMotion;
    };

    // 池中等待复用的显示节点，avatar 与 skeleton 恰有其一非空。
    struct PooledNode
    {
        Avatar* avatar                = nullptr;
        MgSkeletonAnimation* skeleton = nullptr;
    };
    // 每个外观键最多缓存的节点数。
    static constexpr size_t kPoolMaxPerKey = 8;
    // 全部外观键合计最多缓存的节点数。
    static constexpr size_t kPoolMaxTotal = 64;
    // 短暂离开预算的角色最多保留十二个身体，且最多保留 2.5 秒。
    static constexpr size_t kHiddenCacheMax = 12;
    static constexpr float kHiddenCacheSeconds = 2.5f;
    // Reduced 的身体和独立挂件每秒求姿态二十次。
    static constexpr float kReducedPoseInterval = 0.05f;

    // 未登记实体保留原有完整表现。
    TownRemotePresentation presentationFor(uint32_t entityValue) const;
    // 在本帧已核对身份的远端中轮转请求和实体化，返回获准提交请求的句柄。
    Entity scheduleRemoteAppearance();
    // 同身份等待只撤销依赖就绪身体的表现，保留位置和命中时钟。
    void waitForAppearance(uint32_t entityValue, AvatarState& state);
    // 撤销依赖当前身体的行和附属节点。
    void clearBodyDependents(uint32_t entityValue, AvatarState& state);
    // 撤销当前资格及其附属资源，但不修改显式装备意图或身体加载策略。
    void invalidateEligibility(uint32_t entityValue, AvatarState& state);
    // 过滤遗漏只停止并释放本轮显示，保留身份绑定的外观和宠物意图。
    void deactivateFiltered(uint32_t entityValue, AvatarState& state);
    // 精确生命周期退休同时清除无显示状态的装备意图。
    void retireEntity(Entity entity);
    // 局部修改或生命周期使借用行立即失效。
    void eraseOverheadHpRow(Entity entity);
    // 停止身体及独立父层装饰；保留完整外观与宠物意图。
    void suspendTownRemote(uint32_t entityValue, AvatarState& state);
    // 仅释放显示资源，保留休眠身份和外观意图。
    void releaseDormantNode(AvatarState& state);
    // 释放真实宠物节点，不修改最新宠物意图。
    void releasePet(uint32_t entityValue);
    // 在所有身体位置更新后按真实绘制顺序计算遮挡并推进透明度。
    void presentTownHotspots(float renderDelta);
    // 将身体边界投影到地图 entity 层，直接 Spine 的边界已包含自身变换。
    ax::Rect projectedBounds(const AvatarState& state) const;
    // 同一 tier 内按已排序的同级节点顺序判断前后。
    static bool drawnInFront(const AvatarState& player, const AvatarState& hotspot);

    // 返回实体当前的显示节点；未创建时为空。
    static ax::Node* displayNode(const AvatarState& state);
    // Town 基础透明度与隐身投影只在身体根合成，不反读已合成结果。
    static void applyComposedOpacity(AvatarState& state);
    // 状态亮度沿用现有部件策略，命中包络仅合成到身体及其嫁接内容。
    static void applyStateIntensity(AvatarState& state);
    // 立即归还原材质并清理瞬态，隐藏、销毁及恢复时共用。
    static void resetHitFlash(AvatarState& state);
    // 创建或释放角色节点层级中的 Buff 附着锚点。
    void createBuffAnchors(AvatarState& state, int32_t tier);
    static void releaseBuffAnchors(AvatarState& state);
    // 用公开的世界视图事实恢复或核对角色 Buff Spine。
    void reconcileBuffSpines(const sim::World& world,
                             const sim::VisualEntityView& view,
                             const AvatarState& state,
                             TownRemotePresentation presentation);
    // 在采样之前核对当前权威开关和颜色，事件历史不参与恢复。
    void reconcileGhost(const sim::VisualEntityView& view, const AvatarState& state,
                        TownRemotePresentation presentation);
    // 从复用池取出同外观键的节点并复位，池空返回 false。
    bool acquirePooled(AvatarState& state);
    // 同一外观重复预热或交接时只增加超出现有上限的容量。
    size_t ensurePrewarmLimit(const std::string& key, size_t requested);
    // 摘下实体的显示节点：可复用的入池，否则直接销毁。
    void releaseNode(AvatarState& state);
    // 摘下实体显示节点、清理其宠物并把渲染状态重置为未解析。
    void resetState(uint32_t entityValue, AvatarState& state);
    // 渲染插值采样姿态。
    struct RenderPose
    {
        float x       = 0.0f;
        float y       = 0.0f;
        float z       = 0.0f;
        float towardX = 1.0f;
        float towardZ = 1.0f;
    };
    // 用 previous/current 与 alpha 计算显示姿态。
    static RenderPose interpolatePose(const AvatarState& state, float alpha);
    // 更新角色的地面光圈，其位置不使用身体高度。
    void presentGroundAura(AvatarState& state, float x, float floorDepth, float delta, bool visible, bool controlled);
    // 摘除独立地面光圈，避免句柄复用时遗留节点。
    static void releaseGroundAura(AvatarState& state);
    // 消费 Avatar 当前描述和权威活动，管理该实体的独立幻影生命周期。
    void presentPhantom(AvatarState& state, sim::VisualRoleActivity activity, const RenderPose& pose,
                        float renderDelta);
    // 读取实体当前插值姿态，失败时返回 false。
    bool samplePose(uint32_t entityValue, float alpha, RenderPose* out) const;
    // 仅原形可借用原始实体的换装或会话意图。
    void reconcileTransformAppearance(const sim::VisualEntityView& view, AvatarState& state);
    // 立即撤销过期换装的提交权，新意图仍在普通调度入口申请资源。
    void queueRemoteAppearance(uint32_t entityValue, AvatarState& state);
    // 按缓存角色信息构造当前应应用的外观。
    static FashionAppearance buildRoleAppearance(const AvatarState& state);
    // 身体只由一个时钟驱动；角色警告不向冻结的逻辑时间纠偏，重建或回退则重新锚定。
    void driveBodyTime(AvatarState& state, const sim::VisualEntityView& view, const sim::BossWarningView& warning,
                       float renderDelta, uint64_t frame, Fixed worldDtMs, Fixed logicDt, bool motionChanged,
                       bool logicalPoseOnly);
    // 返回配置层级对应的绘制层，首次使用时按层级值作为 z 序创建。
    ax::Node& tierLayer(int32_t tier);

    ax::Node* m_entityLayer = nullptr;
    // 非英雄脚底光圈使用低于英雄光圈的独立阴影层。
    ax::Node* m_groundAuraLayer = nullptr;
    // 英雄阴影层位于普通角色层之后、地表实体之前。
    ax::Node* m_heroGroundAuraLayer = nullptr;
    // 时装幻影的移动残影使用地图基础层，不跟随角色身体 tier。
    ax::Node* m_phantomGroundLayer = nullptr;
    std::map<uint32_t, AvatarState> m_avatars;
    // 本帧可视实体快照，避免每帧重新分配。
    std::vector<sim::VisualEntityView> m_visuals;
    // 与跟随句柄独立；空值保持原有不按观察者过滤的行为。
    sim::view::ViewerContext m_viewer;
    // 每次呈现重新建立，生命周期消费可立即删除其中的行。
    std::vector<OverheadHpRow> m_overheadHpRows;
    // 帧号回退时丢弃旧命中瞬态；同帧空事件仍按渲染 delta 衰减。
    std::optional<uint64_t> m_hitFlashFrame;
    // 当前角色 Buff 的公开只读事实及其 Spine 表现映射。
    std::vector<sim::BuffPresentationView> m_buffPresentationViews;
    std::vector<sim::BuffSpine> m_buffSpineFacts;
    // 外观键 → 已摘下待复用的节点（池内节点由本类持有一份引用）。
    std::map<std::string, std::vector<PooledNode>> m_pool;
    size_t m_poolCount = 0;
    // 配置预建的容量优先于普通回收池上限。
    std::map<std::string, size_t> m_poolLimits;
    size_t m_poolCapacity = kPoolMaxTotal;
    // 实体 → 宠物跟随器（一个实体可有自己的宠物，城镇远端玩家与本地玩家都走这里）。
    std::map<uint32_t, std::unique_ptr<PetFollower>> m_petFollowers;
    // 宠物意图与场景节点分离，预算撤回不等于取消装备。
    struct PetIntent
    {
        int32_t petId = 0;    // 当前装备宠物。
        int32_t spineId = 0;  // 已校验的骨架资源。
    };
    std::map<uint32_t, PetIntent> m_petIntents;
    // 只有显式登记的远端实体才使用城镇表现预算。
    std::map<uint32_t, TownRemotePresentation> m_townRemotes;
    // 两个额度各自从上次成功调度的句柄之后继续，删除实体不影响轮转。
    Entity m_lastRemoteRequest{};
    // 异步资源返回顺序与请求顺序无关。
    Entity m_lastRemoteBody{};
    // 真实传送门句柄与当前重要交互对象，均由城镇名单入口维护。
    std::vector<Entity> m_townHotspots;
    Entity m_townImportantEntity{};
    Entity m_followEntity{};
    // 配置层级 → 绘制层；层间按层级值排序，层内按纵深排序。
    std::map<int32_t, ax::Node*> m_tierLayers;
    // 脱离模拟生命周期的残影与持续描边。
    AvatarVisualEffects m_effects;
    // 角色节点下的 Buff Spine 表现。
    BuffSpinePresenter m_buffSpines;
};

NS_MG_END

#endif
