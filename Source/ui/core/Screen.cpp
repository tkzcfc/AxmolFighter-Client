#include "Screen.h"
#include "FGUIPackageManager.h"
#include "ui/widgets/common/LoadingLayer.h"
#include "ui/widgets/common/MessageDialog.h"
#include "LoadingBack.h"

namespace gameui
{

Screen::Screen() {}

Screen::~Screen() {}

gameres::ResourceLoader& Screen::getResourceLoader()
{
    if (!m_resourceLoader)
        m_resourceLoader = std::make_shared<gameres::ResourceLoader>();
    return *m_resourceLoader;
}

void Screen::setResourceLoader(std::shared_ptr<gameres::ResourceLoader> loader)
{
    m_resourceLoader = std::move(loader);
}

void Screen::setLoadingMessage(const std::string& message)
{
    if (m_loadingMessage == message)
        return;
    m_loadingMessage = message;
    if (m_loadingLayer)
        m_loadingLayer->setMessage(message);
}

bool Screen::onResourceLoadFailed(const std::vector<gameres::ResourcePtr>& failedResources)
{
    for (const auto& res : failedResources)
    {
        AXLOGW("Screen: failed to load {} '{}': {}", gameres::toString(res->getType()), res->getKey(), res->getError());
    }
    // 默认不算致命：继续创建正式内容，运行时按老办法自行处理资源缺失
    return true;
}

bool Screen::_acquirePackages()
{
    auto packages = getPackages();
    if (!FGUIPackageManager::getInstance().load(packages))
        return false;
    m_acquiredPackages = std::move(packages);
    return true;
}

void Screen::_create()
{
    onPrepareLoad();

    if (!m_resourceLoader)
    {
        _createContent();
        return;
    }

    if (m_loadingMessage.empty())
        m_loadingMessage = "正在加载战斗资源…";
    m_loadingLayer = std::make_unique<LoadingLayer>();
    m_loadingLayer->setMessage(m_loadingMessage);
    m_loadingRoot  = m_loadingLayer->getRoot();
    m_state        = ScreenState::Loading;
    if (m_screenManager->canPop(*this) && allowsLoadingBack())
        installLoadingBack(*m_loadingRoot, *this);
}

void Screen::_createContent()
{
    // 准备或创建回调可能要求离场。若意图被撤回，下轮从停下的位置继续。
    if (m_screenManager->isLeaving(*this))
        return;
    if (!m_root)
    {
        GComponent* content = onCreateContent();
        m_root = content ? content : GComponent::create();
        m_root->setSize(GRoot::getInstance()->getWidth(), GRoot::getInstance()->getHeight());
        m_root->addRelation(GRoot::getInstance(), RelationType::Size);
    }
    if (m_screenManager->isLeaving(*this))
        return;
    m_state = ScreenState::Active;
    onEnter();
}

void Screen::_destroy()
{
    // 致命失败会提前清理，回调重入也不能再次离场。
    if (!m_clickLifetime)
        return;
    m_clickLifetime.reset();
    onDeactivate();

    // 只有执行过 onEnter 才能调用 onExit。准备、加载和创建中途离开也要归还已取得的引用。
    if (isActive())
        onExit();
    if (m_root)
    {
        m_root->removeFromParent();
        m_root = nullptr;
    }
    _removeLoading();
    FGUIPackageManager::getInstance().unload(m_acquiredPackages);
    m_acquiredPackages.clear();
    // 借用的加载器仍由其他持有者驱动，不能主动取消。
    m_resourceLoader.reset();
    m_state = ScreenState::None;
}

bool Screen::_updateLoading(float dt)
{
    AX_ASSERT(m_state == ScreenState::Loading);
    AX_ASSERT(m_resourceLoader);

    if (!m_resourcesDone)
    {
        if (!m_resourceLoader->isStarted())
            m_resourceLoader->start(nullptr, nullptr);

        m_loadingLayer->setTarget(m_resourceLoader->getProgress());

        if (!m_resourceLoader->isFinished())
        {
            m_loadingLayer->update(dt);
            return false;
        }

        m_resourcesDone = true;
        if (auto failed = m_resourceLoader->getFailedResources(); !failed.empty())
            m_resourceFailure = !onResourceLoadFailed(failed);
        if (m_screenManager->isLeaving(*this))
            return false;
    }
    if (m_resourceFailure)
    {
        if (!m_screenManager->canPop(*this))
            _failFatal("资源加载失败");
        else
            m_screenManager->popFrom(*this);
        return false;
    }

    m_loadingLayer->finish();
    m_loadingLayer->update(dt);
    return m_loadingLayer->isDone();
}

void Screen::_finishLoading()
{
    AX_ASSERT(m_state == ScreenState::Loading && m_loadingLayer != nullptr);

    // 正式内容先创建并挂到遮盖层下方；由 ScreenManager 在正常更新后揭盖。
    _createContent();
}

void Screen::_revealLoading()
{
    if (!m_loadingRoot)
        return;

    if (!m_revealNotified)
    {
        m_revealNotified = true;
        onLoadingRevealed();
    }
    if (m_screenManager->isLeaving(*this))
        return;
    _removeLoading();
}

void Screen::_removeLoading()
{
    if (!m_loadingRoot)
        return;
    // 外部可能还保留按钮，撤盖后迟到的点击不能再触达页面。
    if (auto* back = m_loadingRoot->getChild("loadingBack"))
        back->removeEventListener(UIEventType::Click);
    m_loadingRoot->removeFromParent();
    m_loadingRoot = nullptr;
    m_loadingLayer.reset();
}

void Screen::_setDisplayVisible(bool visible)
{
    if (m_root)
        m_root->setVisible(visible);
    if (m_loadingRoot)
        m_loadingRoot->setVisible(visible);
}

void Screen::_failFatal(std::string_view message)
{
    // 栈底没有可恢复的页面。只保留错误状态及随本页关闭的退出提示。
    _destroy();
    m_state = ScreenState::Failed;
    MessageDialog::show(message, []() { ax::Director::getInstance()->end(); });
}

void Screen::addClickListener(UIEventDispatcher* dispatcher, const std::function<void(EventContext*)>& callback)
{
    if (dispatcher == nullptr)
    {
        AXLOGW("Screen::addClickListener: dispatcher is null");
        return;
    }
    // 事件派发者可能由动画或测试继续持有，先确认页面仍存活且处于可操作的栈顶。
    const std::weak_ptr<const void> lifetime = m_clickLifetime;
    dispatcher->addEventListener(UIEventType::Click, [this, lifetime, callback](EventContext* event) {
        if (!lifetime.expired() && isActive() && !isLoadingCovered() && !m_screenManager->isLeaving(*this))
            callback(event);
    });
}

}  // namespace gameui
