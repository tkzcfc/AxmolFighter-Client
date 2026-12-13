#include "UIManager.h"
#include "UIWidget.h"
#include "Screen.h"
#include "ScreenManager.h"
#include <algorithm>
#include <limits>

namespace gameui
{

UIManager::UIManager() {}

UIManager::~UIManager()
{
    m_lifetime.reset();
    if (m_keyboard)
        ax::Director::getInstance()->getEventDispatcher()->removeEventListener(m_keyboard.get());
    closeAll();
}

void UIManager::init(ScreenManager* screenManager, GComponent* layer)
{
    m_screenManager = screenManager;
    m_layer       = layer;
    if (m_keyboard)
        return;

    // 先于城镇方向键和对话监听处理返回。松开事件仍交给原持有者。
    m_keyboard = ax::EventListenerKeyboard::create();
    const std::weak_ptr<const void> lifetime = m_lifetime;
    m_keyboard->onKeyPressed = [this, lifetime](ax::EventKeyboard::KeyCode key, ax::Event* event) {
        if (lifetime.expired() || key != ax::EventKeyboard::KeyCode::KEY_ESCAPE)
            return;
        if (static_cast<ax::EventKeyboard*>(event)->isRepeat() || requestBack())
            event->stopPropagation();
    };
    ax::Director::getInstance()->getEventDispatcher()->addEventListenerWithFixedPriority(m_keyboard.get(), -30);
}

void UIManager::update(float dt)
{
    auto snapshot = m_widgets;
    for (auto& w : snapshot)
    {
        if (_isActiveVisible(w.get()) && (!w->m_ownerScreen || !m_screenManager->isLeaving(*w->m_ownerScreen)))
            w->onUpdate(dt);
    }
}

void UIManager::_open(std::shared_ptr<UIWidget> widget, const UIOpenOptions& options)
{
    // 强制关闭时所属页面即将销毁，隐藏回调不能再为它挂接新控件。
    if (m_closing)
        return;
    AXASSERT(m_nextOpenOrder != std::numeric_limits<uint16_t>::max(), "UIManager open order overflow");

    if (!widget->_create())
        return;
    const uint16_t openOrder = m_nextOpenOrder++;
    const uint32_t zorder    = (static_cast<uint32_t>(options.layer) << 16) | openOrder;
    AXASSERT(zorder <= static_cast<uint32_t>(std::numeric_limits<int>::max()),
             "UI zorder exceeds FairyGUI sortingOrder range");

    UIWidget* ptr = widget.get();
    ptr->getRoot()->setSortingOrder(static_cast<int>(zorder));
    m_layer->addChild(ptr->getRoot());
    ptr->m_manager      = this;
    ptr->m_ownerScreen    = m_screenManager ? m_screenManager->getCurrentScreen() : nullptr;
    ptr->m_lifecycle    = options.lifecycle;
    ptr->m_zorder       = zorder;
    ptr->m_stackVisible = true;

    auto insertPos =
        std::upper_bound(m_widgets.begin(), m_widgets.end(), zorder,
                         [](uint32_t value, const std::shared_ptr<UIWidget>& item) { return value < item->m_zorder; });
    m_widgets.insert(insertPos, std::move(widget));

    ptr->_doShow();

    // 优化操作,如果打开的是全屏控件,则可以隐藏这个控件下面的所有控件,避免不必要的渲染
    _notifyFullscreenChange();

    // 更新背景状态,确保只有最上层的控件显示背景
    _updateBackgrounds();
}

void UIManager::close(UIWidget* widget)
{
    if (!widget)
        return;
    widget->close();
}

void UIManager::closeAll()
{
    if (m_closing)
        return;
    m_closing = true;
    // 先摘掉本批控件，避免隐藏回调修改正在遍历的列表。
    auto closing = std::exchange(m_widgets, {});
    m_nextOpenOrder = 0;
    for (auto& widget : closing)
    {
        widget->m_manager = nullptr;
        widget->m_ownerScreen = nullptr;
    }
    for (auto it = closing.rbegin(); it != closing.rend(); ++it)
        (*it)->_destroy();
    m_closing = false;
}

void UIManager::closeByOwner(Screen* owner)
{
    if (m_closing)
        return;
    m_closing = true;
    std::vector<std::shared_ptr<UIWidget>> closing;
    std::erase_if(m_widgets, [&](const auto& widget) {
        if (widget->m_ownerScreen != owner)
            return false;
        widget->m_ownerScreen = nullptr;
        if (widget->m_lifecycle == UIWidgetLifecycle::Independent)
            return false;
        widget->m_manager = nullptr;
        closing.push_back(widget);
        return true;
    });
    for (auto it = closing.rbegin(); it != closing.rend(); ++it)
        (*it)->_destroy();
    m_closing = false;
    _updateBackgrounds();
    _notifyFullscreenChange();
}

void UIManager::setVisibleByOwner(Screen* owner, bool visible)
{
    for (auto& w : m_widgets)
    {
        if (w->m_ownerScreen != owner)
            continue;

        w->m_stackVisible = visible;
        if (!visible && w->getRoot())
            w->getRoot()->setVisible(false);
    }
    _notifyFullscreenChange();
    _updateBackgrounds();
}

UIWidget* UIManager::getTopWidget() const
{
    for (auto it = m_widgets.rbegin(); it != m_widgets.rend(); ++it)
    {
        if (_isActiveVisible(it->get()))
            return it->get();
    }
    return nullptr;
}

bool UIManager::hasVisibleWidget() const
{
    for (auto& w : m_widgets)
    {
        if (_isActiveVisible(w.get()))
            return true;
    }
    return false;
}

bool UIManager::hasRenderedWidget(const UIWidget* excluded) const
{
    for (const auto& widget : m_widgets)
    {
        if (widget.get() != excluded && _isRenderedVisible(widget.get()))
            return true;
    }
    return false;
}

UIWidget* UIManager::getTopRenderedWidget() const
{
    for (auto it = m_widgets.rbegin(); it != m_widgets.rend(); ++it)
        if (_isRenderedVisible(it->get()))
            return it->get();
    return nullptr;
}

ScreenManager* UIManager::getScreenManager() const
{
    return m_screenManager;
}

bool UIManager::requestBack()
{
    if (m_backBlocked || m_dispatchingBack || m_closing)
        return true;
    m_dispatchingBack = true;
    bool handled = true;
    if (auto* top = getTopRenderedWidget())
    {
        // 开合动画仍遮挡下层。无动画的控件可能在回调内从管理器移除。
        if (top->getState() == UIState::Visible &&
            (!top->m_ownerScreen || !m_screenManager->isLeaving(*top->m_ownerScreen)))
        {
            auto keepAlive = top->shared_from_this();
            keepAlive->onBack();
        }
    }
    else
        handled = m_screenManager && m_screenManager->requestBack();
    m_dispatchingBack = false;
    return handled;
}

void UIManager::bindScreenBack(GButton& button)
{
    const std::weak_ptr<const void> lifetime = m_lifetime;
    button.addClickListener([this, lifetime](EventContext* event) {
        event->stopPropagation();
        if (lifetime.expired() || hasRenderedWidget())
            return;
        // 按下后可能已揭盖或切屏。旧按钮不应把返回转送给现在的页面。
        auto* parent = static_cast<GButton*>(event->getSender())->getParent();
        const auto* current = m_screenManager->getCurrentScreen();
        if (current && parent && current->getDisplayContent() == parent)
            requestBack();
    });
}

bool UIManager::_isActiveVisible(const UIWidget* widget) const
{
    return widget && widget->m_stackVisible && widget->isVisible();
}

bool UIManager::_isRenderedVisible(const UIWidget* widget) const
{
    const auto state = widget->getState();
    return widget->m_stackVisible &&
           (state == UIState::Showing || state == UIState::Visible || state == UIState::Hiding) &&
           widget->getRoot()->isVisible();
}

void UIManager::_updateBackgrounds()
{
    bool topFound = false;
    for (auto it = m_widgets.rbegin(); it != m_widgets.rend(); ++it)
    {
        UIWidget* w = it->get();
        if (!_isActiveVisible(w) || !w->hasBackground())
        {
            w->setBackgroundVisible(false);
            continue;
        }

        if (!topFound)
        {
            w->setBackgroundVisible(true);
            topFound = true;
        }
        else
        {
            w->setBackgroundVisible(false);
        }
    }
}

void UIManager::_notifyFullscreenChange()
{
    UIWidget* top = getTopWidget();
    if (top && top->isFullscreen())
    {
        top->getRoot()->setVisible(true);
        for (auto& w : m_widgets)
        {
            if (w.get() != top && _isActiveVisible(w.get()))
            {
                w->getRoot()->setVisible(false);
            }
        }
    }
    else
    {
        for (auto& w : m_widgets)
        {
            if (w->m_stackVisible && (w->getState() == UIState::Visible || w->getState() == UIState::Showing))
            {
                w->getRoot()->setVisible(true);
            }
        }
    }
}

// 由 UIWidget 在隐藏动画完成后调用
void UIManager::_onWidgetHidden(UIWidget* widget)
{
    _removeWidget(widget);
    _updateBackgrounds();
    // 如果之前是全屏控件由于优化操作将其他控件隐藏了，则需要通知其他控件恢复显示
    _notifyFullscreenChange();
}

void UIManager::_removeWidget(UIWidget* widget)
{
    auto it = std::find_if(m_widgets.begin(), m_widgets.end(),
                           [widget](const std::shared_ptr<UIWidget>& w) { return w.get() == widget; });
    if (it != m_widgets.end())
    {
        auto closing = std::move(*it);
        m_widgets.erase(it);
        closing->m_manager = nullptr;
        closing->m_ownerScreen = nullptr;
        closing->_destroy();
    }
}

}  // namespace gameui
