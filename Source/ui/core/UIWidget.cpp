#include "UIWidget.h"
#include "FGUIPackageManager.h"

using namespace fairygui;

namespace
{
#ifdef _DEBUG
// 确保回调函数只被调用一次,debug 模式下如果被调用多次会触发断言,release 模式下则只会执行第一次调用
std::function<void()> onceCallback(std::function<void()> fn, const char* msg)
{
    auto called = std::make_shared<bool>(false);
    return [called, fn = std::move(fn), msg]() {
        AXASSERT(!*called, msg);
        *called = true;
        fn();
    };
}
#else
std::function<void()> onceCallback(std::function<void()> fn, const char* msg)
{
    AX_UNUSED_PARAM(msg);
    auto called = std::make_shared<bool>(false);
    return [called, fn = std::move(fn)]() {
        if (*called)
            return;
        *called = true;
        fn();
    };
}
#endif
}  // namespace

namespace gameui
{

UIWidget::UIWidget() {}

UIWidget::~UIWidget() {}

bool UIWidget::_create()
{
    const auto packages = getPackages();
    auto& manager = FGUIPackageManager::getInstance();
    if (!manager.load(packages))
        return false;
    if (const auto* component = requiredComponent())
    {
        auto* package = UIPackage::getByName(component->packageName);
        auto* item = package ? package->getItemByName(component->itemName) : nullptr;
        if (!item || item->type != PackageItemType::COMPONENT)
        {
            AXLOGE("UIWidget: missing or invalid component '{}/{}'", component->packageName, component->itemName);
            manager.unload(packages);
            return false;
        }
    }
    m_state = UIState::Hidden;

    m_root = GComponent::create();
    m_root->setSize(GRoot::getInstance()->getWidth(), GRoot::getInstance()->getHeight());
    m_root->addRelation(GRoot::getInstance(), RelationType::Size);

    if (m_options.hasBackground)
    {
        m_background = GGraph::create();
        m_background->setSize(m_root->getWidth(), m_root->getHeight());
        m_background->addRelation(m_root, RelationType::Size);

        if (m_options.backgroundOpacity > 0)
        {
            m_background->drawRect(m_background->getWidth(), m_background->getHeight(), 0, ax::Color4F::BLACK,
                                   ax::Color4F(0, 0, 0, m_options.backgroundOpacity / 255.0f));
        }

        if (m_options.closeOnClickBg)
        {
            addClickListener(m_background, [this](EventContext*) {
                if (m_manager->getTopRenderedWidget() == this && !m_manager->backBlocked())
                    close();
            });
        }
        m_root->addChild(m_background);
    }

    GComponent* content = onCreateContent();
    if (content)
    {
        m_content = content;
        m_content->setDraggable(m_options.draggable);
        m_root->addChild(m_content);
    }

    onCreate();
    return true;
}

void UIWidget::_deactivate()
{
    if (m_deactivated)
        return;
    m_deactivated = true;
    onDeactivate();
}

void UIWidget::_notifyHide()
{
    // 停用回调可能同步触发强制关闭，由先到的路径配对 onShow。
    if (!m_hidePending)
        return;
    m_hidePending = false;
    onHide();
}

void UIWidget::_destroy()
{
    if (m_destroying)
        return;
    m_destroying = true;
    _deactivate();

    // 让子类有机会停止动画，避免动画结束后回调访问已经销毁的对象
    onStopAnimations();

    _notifyHide();

    onDestroy();
    if (m_root)
    {
        if (m_root->getParent())
            m_root->getParent()->removeChild(m_root);
        m_root = nullptr;
    }
    m_content      = nullptr;
    m_background   = nullptr;
    m_state        = UIState::None;
    m_ownerScreen    = nullptr;
    m_zorder       = 0;
    m_stackVisible = true;
    FGUIPackageManager::getInstance().unload(getPackages());
}

void UIWidget::close()
{
    if (m_destroying || m_state != UIState::Visible)
        return;
    _doHide();
}

void UIWidget::_doShow()
{
    m_state = UIState::Showing;
    m_root->setVisible(true);
    std::weak_ptr<UIWidget> weak = weak_from_this();
    doShowAnimation(onceCallback([weak]() {
        auto self = weak.lock();
        if (!self || !self->m_manager || self->m_destroying || self->m_state != UIState::Showing)
            return;
        self->m_state = UIState::Visible;
        self->m_hidePending = true;
        self->onShow();
    }, "doShowAnimation: callback fired more than once"));
}

void UIWidget::_doHide()
{
    m_state                      = UIState::Hiding;
    std::weak_ptr<UIWidget> weak = weak_from_this();
    doHideAnimation(onceCallback([weak]() {
        auto self = weak.lock();
        if (!self || !self->m_manager || self->m_destroying || self->m_state != UIState::Hiding)
            return;
        self->m_state = UIState::Hidden;
        self->m_root->setVisible(false);
        self->_deactivate();
        self->_notifyHide();
        UIManager* mgr = self->m_manager;
        if (mgr)
            mgr->_onWidgetHidden(self.get());
    }, "doHideAnimation: callback fired more than once"));
}

bool UIWidget::isVisible() const
{
    return m_state == UIState::Visible || m_state == UIState::Showing;
}

void UIWidget::setBackgroundVisible(bool visible)
{
    if (m_background)
        m_background->setVisible(visible);
}

void UIWidget::addClickListener(UIEventDispatcher* dispatcher, const std::function<void(EventContext*)>& callback)
{
    if (dispatcher)
    {
        std::weak_ptr<UIWidget> weak = weak_from_this();
        dispatcher->addEventListener(UIEventType::Click, [weak, callback](EventContext* context) {
            auto self = weak.lock();
            if (!self || self->getUIManager() == nullptr)
                return;
            if (callback)
                callback(context);
        });
    }
}

GComponent* UIWidget::createCenteredComponent(const std::string& pkgName, const std::string& resName)
{
    GComponent* comp = UIPackage::createObject(pkgName, resName)->as<GComponent>();
    comp->setPivot(0.5f, 0.5f, true);
    comp->setPosition(m_root->getWidth() / 2, m_root->getHeight() / 2);
    comp->addRelation(m_root, RelationType::Center_Center);
    return comp;
}

void UIWidget::doShowAnimation(std::function<void()> done)
{
    if (done)
        done();
}

void UIWidget::doHideAnimation(std::function<void()> done)
{
    if (done)
        done();
}

}  // namespace gameui
