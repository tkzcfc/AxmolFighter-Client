#pragma once

#include "FairyGUI.h"
#include "mugen/render/battle/TownNpcPresenter.h"
#include "mugen/sim/input/InputSampler.h"
#include "mugen/sim/view/WorldView.h"
#include "ui/core/FeatureId.h"
#include "ui/town/NpcInteractionData.h"
#include "ui/town/TownNpcApproach.h"
#include "ui/widgets/npc/NpcDialogue.h"
#include "fairygui/utils/WeakPtr.h"

#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace gameui
{
// 非任务对话只从已解析的有效作者候选中选择一条。
std::optional<NpcDialogueParams> makeTownNpcDialogue(
    const mugen::conf::NpcConfig& npc, const NpcInteractionData& data,
    const std::function<int32_t(int32_t, int32_t)>& random);

// 界面拥有的依赖；查询返回值拷贝，打开入口可由宿主提供。
struct TownNpcInteractionServices
{
    std::function<bool()> townActive;
    std::function<bool(const UIWidget* excluded)> overlayPresent;
    std::function<uint16_t()> uiSequence;
    std::function<uint64_t()> logicFrame;
    TownGroundPoint maxLogicStep;
    std::function<std::optional<mugen::TownNpcTarget>(const ax::Vec2&)> pick;
    std::function<std::optional<mugen::TownNpcTarget>(const mugen::TownNpcHandle&)> query;
    std::function<std::vector<mugen::TownNpcTarget>()> targets;
    std::function<bool(const mugen::TownNpcHandle&, const mugen::sim::VisualEntityView&)> touching;
    std::function<void(std::optional<mugen::TownNpcHandle>)> setPressed;
    std::function<std::optional<NpcDialogueParams>(int32_t)> dialogue;
    std::function<bool(int32_t)> levelGateBeforeDialogue;
    std::function<NpcFunctionResolution(int32_t)> feature;
    std::function<std::weak_ptr<NpcDialogue>(NpcDialogueParams)> openDialogue;
    std::function<void(FeatureId)> openFeature;
    std::function<void(std::string)> feedback;
    std::function<int32_t(int32_t minimum, int32_t maximum)> random;
};

// 点击、接近和对话共享一次发生身份；只输出普通玩家输入，不改写世界。
class TownNpcInteraction : public std::enable_shared_from_this<TownNpcInteraction>
{
public:
    explicit TownNpcInteraction(TownNpcInteractionServices services);
    ~TownNpcInteraction();

    // 背景必须位于摇杆与菜单下面；真实 FairyGUI 命中目标决定所有权。
    void bindPointer(fairygui::GComponent& background);
    // 隐藏屏幕仍由节点调度检查边界，防止栈恢复后旧路径继续。
    void refreshBoundary();
    // 30 Hz 逻辑帧前组合物理采样与接近方向，保持原有输入协议。
    std::optional<mugen::sim::PlayerInput> sample(const mugen::sim::VisualEntityView& hero,
                                                mugen::sim::InputSampler& sampler, bool inputReady);
    // 逻辑帧后立即记录接触，下一帧必须显式停止。
    void observeContacts(const mugen::sim::VisualEntityView& hero);
    void initializeContacts(const mugen::sim::VisualEntityView& hero);
    void manualInput();
    void cancel();
    void shutdown();
    bool worldInputBlocked() const;

private:
    struct PointerOwner
    {
        int32_t pointerId = 0;
        mugen::TownNpcTarget target;
    };
    struct ContactLatch
    {
        mugen::TownNpcHandle handle;
        bool inside = false;
    };

    void pointerBegin(fairygui::EventContext* context);
    void pointerEnd(fairygui::EventContext* context);
    void cancelPointer();
    void select(const mugen::TownNpcTarget& target);
    void openDialogue();
    void dialogueClosed(uint64_t occurrence, bool completed);
    void dispatchFunction(const NpcFunctionResolution& resolution);
    bool validTarget(const mugen::TownNpcTarget& target) const;
    bool validSelection() const;
    TownNpcIdentity selectedIdentity() const;
    void updateApproach(const mugen::sim::VisualEntityView& hero);

    TownNpcInteractionServices m_services;
    std::unique_ptr<TownNpcApproach> m_approach;
    fairygui::WeakPtr m_background;
    std::optional<PointerOwner> m_pointer;
    std::optional<mugen::TownNpcTarget> m_selected;
    std::optional<mugen::sim::VisualEntityView> m_hero;
    std::vector<ContactLatch> m_contacts;
    std::weak_ptr<NpcDialogue> m_dialogue;
    mugen::sim::InputDirection m_lastDirection = mugen::sim::InputDirection::Neutral;
    mugen::sim::InputDirection m_autoDirection = mugen::sim::InputDirection::Neutral;
    uint64_t m_occurrence = 0;
    uint16_t m_dialogueSequence = 0;
    bool m_dialoguePending = false;
    bool m_boundaryBlocked = true;
    bool m_forceNeutral = true;
    bool m_shutdown = false;
};
}  // namespace gameui
