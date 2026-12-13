#pragma once

#include "ui/core/UIWidget.h"
#include "fairygui/GLoader3D.h"

#include <cstdint>
#include <functional>
#include <set>
#include <string>

namespace mugen
{
class MgSkeletonAnimation;
}

namespace gameui
{

struct NpcDialogueParams
{
    int32_t npcId = 0;
    std::string name;
    std::string text;
    int32_t portraitResourceId = 0;
    std::function<void(bool completed)> onClosed;
};

class NpcDialogue : public UIWidget
{
public:
    explicit NpcDialogue(NpcDialogueParams params);
    ~NpcDialogue() override;

    void reveal();
    void advance();
    void cancel();

protected:
    using PortraitCallback = std::function<void(mugen::MgSkeletonAnimation*)>;

    std::vector<std::string> getPackages() const override { return {"UI/Common_Base"}; }
    GComponent* onCreateContent() override;
    void onCreate() override;
    void onShow() override;
    void onBack() override;
    void onHide() override;
    void onDestroy() override;
    void onUpdate(float dt) override;
    void onStopAnimations() override;
    void doHideAnimation(std::function<void()> done) override;

    // 加载器只交付节点；关闭后的结果由本组件的弱生命周期令牌拒绝。
    virtual void requestPortrait(int32_t resourceId, PortraitCallback onLoaded);

private:
    void layout();
    void fitPortrait();
    void refreshText(bool followEnd);
    void loadPortrait();
    void watchOwner();
    void notifyClosed(bool completed);
    void stopKeyboard();
    bool ownsInput() const;

    NpcDialogueParams m_params;
    std::string m_text;
    std::vector<size_t> m_codepointEnds;
    size_t m_revealed = 0;
    double m_revealSeconds = 0.0;
    bool m_validUtf8 = true;
    bool m_completed = false;
    bool m_notified = false;
    bool m_destroying = false;
    GComponent* m_panel = nullptr;
    GGraph* m_shadow = nullptr;
    GGraph* m_panelBackground = nullptr;
    GGraph* m_accent = nullptr;
    GTextField* m_name = nullptr;
    GLabel* m_scroll = nullptr;
    GTextField* m_body = nullptr;
    GTextField* m_hint = nullptr;
    GComponent* m_next = nullptr;
    GComponent* m_close = nullptr;
    GLoader3D* m_portrait = nullptr;
    mugen::MgSkeletonAnimation* m_skeleton = nullptr;
    ax::Rect m_portraitBounds;
    std::shared_ptr<const void> m_portraitLifetime;
    ax::EventListenerKeyboard* m_keyboard = nullptr;
    std::set<ax::EventKeyboard::KeyCode> m_heldKeys;
};

}  // namespace gameui
