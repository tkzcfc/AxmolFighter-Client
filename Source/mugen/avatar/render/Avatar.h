#pragma once

#include "mugen/core/StdC.h"
#include "mugen/avatar/AvatarDesc.h"
#include "mugen/avatar/FashionResolver.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/avatar/render/AvatarAccessory.h"
#    include "mugen/avatar/render/SpineBody.h"

#    include <array>
#    include <memory>

NS_MG_BEGIN

// 角色渲染节点：一个身体骨架（SpineBody）+ 若干挂件（AvatarAccessory）。
//
// 时间模型：Avatar 持有当前 Motion 与绝对时间，时长取 Motion 时长（与逻辑侧 MotionPlayer 同源），
// step/seek 只更新时间并按绝对时间给身体摆 pose；身体未就绪时时间照常推进，就绪后对齐当前时间。
// 挂件的循环动画独立推进，不跟随动作时间。
class Avatar final : public ax::Node
{
public:
    // 按资源描述创建（战斗单位/特效用 kSyncShared）
    static Avatar* create(const AvatarDesc& desc, AvatarLoadMode mode);
    // 按外观创建（异步 + 实例私有数据，可 setAppearance 换装）
    static Avatar* create(const FashionAppearance& appearance, bool decorations = true, bool deferredBody = false);

    // 整体更新外观（仅 kAsyncExclusive）：与当前外观对比，身体 atlas/皮肤走换装，挂件按 id 增删；
    // 骨架变化（换角色）则整体重建
    bool setAppearance(const FashionAppearance& appearance);
    // 废弃已显示角色尚未提交的换装，不重新加载或重建当前外观。
    void cancelPendingAppearance();
    // 关闭动态装饰时释放光环，武器与翅膀仍按完整外观保留。
    void setDecorationsEnabled(bool enabled);
    // 休眠时禁止身体求姿态和异步就绪后的浮现。
    void setPresentationActive(bool active);
    // 受预算控制的身体只在显式调用时创建骨架节点；返回是否消费一次创建。
    bool materializePendingBody();

    // 切换动作（entryId 为空从首段起播）
    void setMotion(const std::string& motionName, const std::string& entryId, bool loop);

    // 步进身体动作时间并推进挂件（整数毫秒）
    void step(int dtMs);

    // 按渲染帧推进身体动作时间（秒，内部累积余量到整毫秒）。不推进挂件。
    void advance(float dtSec);

    // 跳跃到绝对时间点（动作切换、首次显示、换装、偏差超过一逻辑帧）
    void seek(int timeMs);

    // 推进独立挂件的循环动画（身体时间由 advance/seek 驱动，挂件按渲染帧推进）
    void stepAccessories(float dtSec);

    // UI 自动播放：等就绪后按 delta 步进身体与挂件
    void update(float delta) override;

    // 身体与初始挂件均已加载并浮现
    bool isReady() const { return m_revealed; }
    // 当前请求的身体与策略要求的挂件均已实际就绪，不以可见性或休眠状态判定。
    bool currentAppearanceReady() const;
    // 身体/当前外观或必需挂件已结算失败；在途异步不算失败。
    bool hasSettledFailure() const;

    // 换装期间仍使用已显示外观的幻影。
    const std::optional<AvatarPhantomDesc>& phantomDesc() const { return m_desc.phantom; }
    // 相同幻影描述也可能经历一次整体换装，表现层据此清理旧实例。
    uint64_t appearanceRevision() const { return m_appearanceRevision; }

    // 骨骼包围盒（Avatar 本地，脚底原点）；未就绪时为空
    ax::Rect localSkeletonBounds() const;
    // 仅访问当前身体（含嫁接）；矩阵从 Avatar 本地到画布，调用方持有 Avatar 至渲染结束。
    void visitBodyForCapture(ax::Renderer& renderer, const ax::Mat4& avatarToCapture);

    // 当前动作时长
    int durationMs() const { return m_motion ? m_motion->durationMs() : 0; }

    // 非循环且已播完
    bool isFinished() const;

    // 当前时间
    MG_SYNTHESIZE_READONLY(int, m_timeMs, CurrentTimeMs)
    // 当前动作名
    MG_SYNTHESIZE_READONLY_BY_REF(std::string, m_motionName, CurrentMotionName)
    // 当前 entryId
    MG_SYNTHESIZE_READONLY_BY_REF(std::string, m_entryId, CurrentEntryId)
    // 是否循环
    MG_SYNTHESIZE_IS_READONLY(bool, m_loop, Loop)
    // 是否自动播放（UI 预览；战斗中保持 false，由 AvatarRenderSystem 驱动）
    MG_SYNTHESIZE_WRITEONLY(bool, m_autoPlay, AutoPlay)

private:
    // 创建空的角色渲染节点。
    Avatar();
    // 释放身体、挂件和异步加载状态。
    ~Avatar() override;

    // 使用资源描述初始化节点。
    bool initWithDesc(const AvatarDesc& desc, AvatarLoadMode mode);

    // 按 desc 重建身体与全部挂件（隐藏直到就绪）；.motion 不存在时失败且保持原状
    bool rebuild(const AvatarDesc& desc);
    // 先准备全部槽位，再按更新来源启动身体与挂件加载。
    enum class AppearanceUpdate { Rebuild, Outfit, Decorations };
    void syncAccessories(AppearanceUpdate update);
    // 复核本批挂件和身体，全部可用才替换已显示的部件。
    void tryCommitAppearance();
    // 装饰策略过滤后的挂件资源，原始外观描述保持完整。
    int32_t accessoryId(AvatarAccessorySlot slot) const;

    // 处理身体和挂件的加载完成通知。
    void onBodyLoaded();
    // 把武器/翅膀的数据嫁接到身体（仅 exclusive）
    void syncGrafts();
    // 在初始资源全部完成后显示节点。
    void tryReveal();
    void refreshVisibility();

    // 规范当前时间并将其应用到身体动作。
    void normalizeTime();
    void applyTime();

    // 当前资源描述和加载方式。
    AvatarDesc m_desc;
    std::optional<AvatarDesc> m_pendingDesc;  // 已浮现后才暂存候选，整套就绪前保留原描述。
    AvatarLoadMode m_mode = AvatarLoadMode::kSyncShared;
    // 每次成功提交外观递增，包括重建以及幻影资源未变的换装。
    uint64_t m_appearanceRevision = 0;
    // 城镇预算只控制显示资源，不修改完整外观描述。
    bool m_decorationsEnabled = true;
    bool m_presentationActive = true;
    bool m_deferredBody = false;

    // 已绑定的动作图和当前动作。
    const MotionMap* m_motionMap = nullptr;
    const Motion* m_motion       = nullptr;

    // 身体骨架和各挂件控制对象。
    std::unique_ptr<SpineBody> m_body;
    using Accessories = std::array<std::unique_ptr<AvatarAccessory>, static_cast<size_t>(AvatarAccessorySlot::kCount)>;
    Accessories m_accessories;         // 当前显示或首次加载的挂件。
    Accessories m_pendingAccessories;  // 仅暂存换装时发生变化的非空槽位。

    // 初始资源是否已显示，以及自动播放的余量。
    bool m_revealed       = false;
    float m_autoPlayCarry = 0.0f;
};

NS_MG_END

#endif  // RUNTIME_IN_AXMOL
