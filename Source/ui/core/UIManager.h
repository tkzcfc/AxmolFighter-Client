#pragma once

#include "FairyGUI.h"
#include "UITypes.h"
#include "axmol.h"
#include <memory>
#include <utility>
#include <vector>

namespace gameui
{

using namespace fairygui;

class Screen;
class ScreenManager;
class UIWidget;

class UIManager
{
public:
    UIManager();
    ~UIManager();
    UIManager(const UIManager&) = delete;
    UIManager& operator=(const UIManager&) = delete;

    void init(ScreenManager* screenManager, GComponent* layer);
    void update(float dt);

    template <typename T, typename... Args>
    std::weak_ptr<T> open(Args&&... args)
    {
        return openWithOptions<T>(UIOpenOptions{}, std::forward<Args>(args)...);
    }

    template <typename T, typename... Args>
    std::weak_ptr<T> openWithOptions(const UIOpenOptions& options, Args&&... args)
    {
        auto widget = std::make_shared<T>(std::forward<Args>(args)...);
        _open(widget, options);
        return widget;
    }

    void close(UIWidget* widget);
    void closeAll();
    void closeByOwner(Screen* owner);
    void setVisibleByOwner(Screen* owner, bool visible);
    bool requestBack();
    void bindScreenBack(GButton& button);
    void setBackBlocked(bool blocked) { m_backBlocked = blocked; }
    bool backBlocked() const { return m_backBlocked; }

    UIWidget* getTopWidget() const;
    bool hasVisibleWidget() const;
    // 世界输入在关闭动画期间仍受实际显示的根节点阻挡。
    bool hasRenderedWidget(const UIWidget* excluded = nullptr) const;
    UIWidget* getTopRenderedWidget() const;
    // 同一管理器生命周期内的打开序号，用于取消被其他界面打断的回调。
    uint16_t openSequence() const { return m_nextOpenOrder; }

    ScreenManager* getScreenManager() const;

private:
    void _open(std::shared_ptr<UIWidget> widget, const UIOpenOptions& options);
    bool _isActiveVisible(const UIWidget* widget) const;
    bool _isRenderedVisible(const UIWidget* widget) const;
    void _updateBackgrounds();
    void _onWidgetHidden(UIWidget* widget);
    void _notifyFullscreenChange();
    void _removeWidget(UIWidget* widget);

    friend class UIWidget;

    ScreenManager* m_screenManager = nullptr;
    GComponent* m_layer        = nullptr;
    std::vector<std::shared_ptr<UIWidget>> m_widgets;
    uint16_t m_nextOpenOrder = 0;
    ax::RefPtr<ax::EventListenerKeyboard> m_keyboard;
    std::shared_ptr<const void> m_lifetime = std::make_shared<int>(0);
    bool m_backBlocked = false;
    bool m_dispatchingBack = false;
    bool m_closing = false;
};

}  // namespace gameui
