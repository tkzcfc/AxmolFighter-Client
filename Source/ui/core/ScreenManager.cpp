#include "ScreenManager.h"

#include "AppContext.h"
#include "Screen.h"
#include "UIManager.h"
#include "mugen/render/spine/SpineSkeletonCache.h"

#include <algorithm>
#include <exception>

using namespace fairygui;

namespace gameui
{

ScreenManager::ScreenManager() = default;

ScreenManager::~ScreenManager()
{
    m_destroying = true;
    for (auto& intent : m_intents)
        intent.ticket.finish(NavigationStatus::Expired);
    m_intents.clear();

    if (m_uiManager)
        m_uiManager->closeAll();
    while (!m_screenStack.empty())
        _destroyTop();

    if (m_groot)
    {
        if (auto* display = m_groot->displayObject())
            display->removeFromParent();
        m_screenLayer = nullptr;
        m_uiLayer = nullptr;
        m_groot->release();
        m_groot = nullptr;
    }
    m_uiManager.reset();
}

void ScreenManager::init(ax::Scene* scene)
{
    m_groot = GRoot::create(scene);
    m_groot->retain();
    m_screenLayer = GComponent::create();
    m_screenLayer->setSize(m_groot->getWidth(), m_groot->getHeight());
    m_screenLayer->addRelation(m_groot, RelationType::Size);
    m_groot->addChild(m_screenLayer);
    m_uiLayer = GComponent::create();
    m_uiLayer->setSize(m_groot->getWidth(), m_groot->getHeight());
    m_uiLayer->addRelation(m_groot, RelationType::Size);
    m_groot->addChild(m_uiLayer);
    m_uiManager = std::make_unique<UIManager>();
    m_uiManager->init(this, m_uiLayer);
}

NavigationTicket ScreenManager::_enqueue(Action action, Screen* source, NavigationPriority priority,
                                         std::type_index target, std::function<bool()> stillValid, Factory create)
{
    if (m_destroying)
        return NavigationTicket(m_nextId++, NavigationStatus::Rejected);
    if (priority == NavigationPriority::Page && source != getCurrentScreen())
        return NavigationTicket(m_nextId++, NavigationStatus::Expired);
    if (!_allowed(action, priority))
        return NavigationTicket(m_nextId++, NavigationStatus::Rejected);

    // 同一轮栈顶只接受一种页面操作。同动作同目标的连点沿用首份参数和结果。
    // 权威消息各自有独立的身份校验和取消权，不能按目标类型合并不同场次。
    if (priority == NavigationPriority::Page)
    {
        for (const auto& existing : m_intents)
        {
            if (!existing.ticket.pending() || existing.priority != priority || existing.generation != m_generation)
                continue;
            if (existing.stillValid && !existing.stillValid())
            {
                existing.ticket.finish(NavigationStatus::Expired);
                continue;
            }
            if (existing.action == action && existing.target == target)
                return existing.ticket;
            return NavigationTicket(m_nextId++, NavigationStatus::Rejected);
        }
        // 登录、选角成功后才登记切页。保留登记时的新身份，防止同一帧再次换角或重新登录。
        if (source)
        {
            const auto& session = *AppContext::get().gameSession();
            stillValid = [identity = session.party.identity(), player = session.account.playerID,
                          character = session.selectedCharacterID] {
                const auto& current = *AppContext::get().gameSession();
                return current.party.identity() == identity && current.account.playerID == player &&
                       current.selectedCharacterID == character;
            };
        }
    }

    NavigationTicket ticket(m_nextId++, NavigationStatus::Pending);
    m_intents.push_back(Intent{ticket, action, priority, m_generation, target, std::move(stillValid),
                               std::move(create)});
    return ticket;
}

NavigationTicket ScreenManager::popScreen()
{
    return _enqueue(Action::Pop, getCurrentScreen(), NavigationPriority::Page, typeid(void), {}, {});
}

NavigationTicket ScreenManager::popFrom(Screen& source)
{
    return _enqueue(Action::Pop, &source, NavigationPriority::Page, typeid(void), {}, {});
}

bool ScreenManager::requestBack()
{
    Screen* current = getCurrentScreen();
    if (!current)
        return false;
    if (m_dispatchingBack || isLeaving(*current) || m_uiManager->backBlocked() || m_uiManager->hasRenderedWidget())
        return true;
    auto* display = current->getDisplayContent();
    if (!display || !display->isVisible())
        return false;
    m_dispatchingBack = true;
    if (current->isLoadingCovered())
    {
        if (canPop(*current) && current->allowsLoadingBack())
            popFrom(*current);
    }
    else if (current->isActive())
    {
        current->onBack();
    }
    m_dispatchingBack = false;
    return true;
}

bool ScreenManager::isLoading() const
{
    const auto* current = getCurrentScreen();
    return current && current->isLoading();
}

bool ScreenManager::canPop(const Screen& screen) const
{
    return getCurrentScreen() == &screen && m_screenStack.size() > 1 && !isLeaving(screen);
}

bool ScreenManager::isLeaving(const Screen& screen) const
{
    if (m_destroying || m_departing || getCurrentScreen() != &screen)
        return true;
    return std::any_of(m_intents.begin(), m_intents.end(), [this](const Intent& intent) {
        return intent.ticket.pending() && (intent.priority != NavigationPriority::Page || intent.generation == m_generation);
    });
}

bool ScreenManager::_allowed(Action action, NavigationPriority priority) const
{
    if (action == Action::Pop && m_screenStack.size() <= 1)
        return false;
    // 加载期间只允许退回原页或已核验的权威切换。需要等待加载的组队入场由会话保留。
    return !isLoading() || action == Action::Pop || priority != NavigationPriority::Page;
}

void ScreenManager::_commit()
{
    if (m_intents.empty())
        return;
    // 先取走本轮的意图。校验、关闭控件、销毁和挂接中产生的请求只进入下一轮。
    std::vector<Intent> ready;
    ready.swap(m_intents);
    std::stable_sort(ready.begin(), ready.end(), [](const Intent& a, const Intent& b) { return a.priority > b.priority; });
    for (auto& intent : ready)
    {
        if (!intent.ticket.pending())
            continue;
        if ((intent.priority == NavigationPriority::Page && intent.generation != m_generation) ||
            (intent.stillValid && !intent.stillValid()))
        {
            intent.ticket.finish(NavigationStatus::Expired);
            continue;
        }
        if (!intent.ticket.pending())
            continue;
        if (!_allowed(intent.action, intent.priority))
        {
            intent.ticket.finish(NavigationStatus::Rejected);
            continue;
        }
        // 进入构造后已可能产生副作用，关闭回调不能再撤销正在提交的票。
        intent.ticket.m_result->committing = true;
        intent.ticket.finish(_apply(intent) ? NavigationStatus::Committed : NavigationStatus::Rejected);
        break;
    }
    for (auto& intent : ready)
        intent.ticket.finish(NavigationStatus::Expired);
}

bool ScreenManager::_apply(Intent& intent)
{
    if (intent.action == Action::Pop)
    {
        m_departing = true;
        m_uiManager->closeByOwner(getCurrentScreen());
        _destroyTop();
        ++m_generation;
        m_departing = false;
        _showScreen(*getCurrentScreen(), true);
        return true;
    }

    // 先确认包已整批取得，再关闭旧页。失败不触碰旧页控件、可见性或栈顶代次。
    std::unique_ptr<Screen> candidate;
    bool packagesAcquired = false;
    try
    {
        candidate = intent.create();
        packagesAcquired = candidate->_acquirePackages();
    }
    catch (const std::exception& error)
    {
        AXLOGE("ScreenManager: navigation candidate failed: {}", error.what());
    }
    if (!packagesAcquired)
    {
        // 构造成功后即使未入栈，也要在派生类析构前停用候选页。
        if (candidate)
            candidate->_destroy();
        return false;
    }

    m_departing = true;
    if (intent.action == Action::Switch)
    {
        for (auto it = m_screenStack.rbegin(); it != m_screenStack.rend(); ++it)
            m_uiManager->closeByOwner(it->get());
        while (!m_screenStack.empty())
            _destroyTop();
        m_purgeSpineCachePending = true;
    }
    else if (auto* covered = getCurrentScreen())
        _showScreen(*covered, false);

    // 每次换顶都换代，包含同一底页再次露出的情况。新页准备和进入回调属于新代次。
    m_screenStack.push_back(std::move(candidate));
    ++m_generation;
    m_departing = false;
    auto& current = *getCurrentScreen();
    current.m_screenManager = this;
    current._create();
    _attachContent(current);
    if (current.m_loadingRoot)
        m_screenLayer->addChild(current.m_loadingRoot);
    return true;
}

void ScreenManager::_attachContent(Screen& screen)
{
    if (auto* content = screen.getContent(); content && !content->getParent())
        m_screenLayer->addChildAt(content, 0);
}

void ScreenManager::update(float dt)
{
    if (m_updating || m_dispatchingBack || m_destroying)
        return;
    m_updating = true;
    bool updated = false;
    if (auto* current = getCurrentScreen(); current && !isLeaving(*current))
    {
        if (current->isLoading())
        {
            if (current->_updateLoading(dt) && !isLeaving(*current))
            {
                current->_finishLoading();
                _attachContent(*current);
            }
        }
        else if (current->m_state == Screen::ScreenState::None)
        {
            current->_createContent();
            _attachContent(*current);
        }
        else if (current->isActive())
        {
            current->onUpdate(dt);
            updated = true;
        }
    }
    if (m_uiManager && (!getCurrentScreen() || !isLeaving(*getCurrentScreen())))
        m_uiManager->update(dt);

    // 控件更新也能触发返回。所有回调退出后再判断揭盖，最后提交一次，之后不访问旧页。
    if (auto* current = getCurrentScreen(); updated && !isLeaving(*current))
    {
        if (current->isLoadingCovered() && current->isReadyToReveal() && !isLeaving(*current))
            current->_revealLoading();
        // 等新页第一次正常更新占用预热数据，且旧节点延迟释放后再清理共享骨架。
        if (m_purgeSpineCachePending && !isLeaving(*current))
        {
            m_purgeSpineCachePending = false;
            ax::Director::getInstance()->getScheduler()->runOnAxmolThread(
                []() { mugen::SpineSkeletonCache::getInstance()->purgeUnused(); });
        }
    }
    _commit();
    m_updating = false;
}

void ScreenManager::_destroyTop()
{
    // 退出回调仍以原页为栈顶，不能把新意图冒记在即将露出的页面上。
    auto* screen = getCurrentScreen();
    if (screen->m_state != Screen::ScreenState::Failed)
        screen->_destroy();
    screen->m_screenManager = nullptr;
    auto retired = std::move(m_screenStack.back());
    m_screenStack.pop_back();
}

void ScreenManager::_showScreen(Screen& screen, bool visible)
{
    screen._setDisplayVisible(visible);
    if (m_uiManager)
        m_uiManager->setVisibleByOwner(&screen, visible);
}

}  // namespace gameui
