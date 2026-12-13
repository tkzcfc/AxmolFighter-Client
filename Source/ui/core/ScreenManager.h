#pragma once

#include "Navigation.h"
#include "axmol.h"
#include "FairyGUI.h"

#include <functional>
#include <memory>
#include <tuple>
#include <type_traits>
#include <typeindex>
#include <utility>
#include <vector>

namespace gameui
{
using namespace fairygui;

class Screen;
class UIManager;

class ScreenManager
{
public:
    ScreenManager();
    ~ScreenManager();
    void init(ax::Scene* scene);
    void update(float dt);

    // 仅启动和夹具可借用当前栈顶。页面回调显式传入原来的所有者。
    template <typename T, typename... Args>
    NavigationTicket switchScreen(Args&&... args)
    {
        return _queue<T>(Action::Switch, getCurrentScreen(), NavigationPriority::Page, {}, std::forward<Args>(args)...);
    }

    template <typename T, typename... Args>
    NavigationTicket pushScreen(Args&&... args)
    {
        return _queue<T>(Action::Push, getCurrentScreen(), NavigationPriority::Page, {}, std::forward<Args>(args)...);
    }

    NavigationTicket popScreen();

    template <typename T, typename... Args>
    NavigationTicket switchFrom(Screen& source, Args&&... args)
    {
        return _queue<T>(Action::Switch, &source, NavigationPriority::Page, {}, std::forward<Args>(args)...);
    }

    template <typename T, typename... Args>
    NavigationTicket pushFrom(Screen& source, Args&&... args)
    {
        return _queue<T>(Action::Push, &source, NavigationPriority::Page, {}, std::forward<Args>(args)...);
    }

    NavigationTicket popFrom(Screen& source);

    // 权威消息跨页面有效。校验函数只捕获身份值或弱引用，在交付前重验。
    template <typename T, typename... Args>
    NavigationTicket switchFor(NavigationPriority priority, std::function<bool()> stillValid, Args&&... args)
    {
        if (priority == NavigationPriority::Page || !stillValid)
            return NavigationTicket(m_nextId++, NavigationStatus::Rejected);
        return _queue<T>(Action::Switch, nullptr, priority, std::move(stillValid), std::forward<Args>(args)...);
    }

    bool requestBack();
    bool isLoading() const;
    bool canPop(const Screen& screen) const;
    bool isLeaving(const Screen& screen) const;
    Screen* getCurrentScreen() const { return m_screenStack.empty() ? nullptr : m_screenStack.back().get(); }
    UIManager* getUIManager() const { return m_uiManager.get(); }

private:
    enum class Action : uint8_t { Switch, Push, Pop };
    using Factory = std::function<std::unique_ptr<Screen>()>;
    struct Intent
    {
        NavigationTicket ticket;
        Action action;
        NavigationPriority priority;
        uint64_t generation;
        std::type_index target;
        std::function<bool()> stillValid;
        Factory create;
    };

    template <typename T, typename... Args>
    NavigationTicket _queue(Action action, Screen* source, NavigationPriority priority, std::function<bool()> stillValid,
                            Args&&... args)
    {
        // 只保存参数，避免未获选的候选页提前订阅网络消息。工厂只消费一次，也支持只移动的参数。
        auto values = std::make_shared<std::tuple<std::decay_t<Args>...>>(std::forward<Args>(args)...);
        return _enqueue(action, source, priority, typeid(T), std::move(stillValid), [values]() {
            return std::apply([](auto&&... params) { return std::make_unique<T>(std::move(params)...); }, std::move(*values));
        });
    }

    NavigationTicket _enqueue(Action action, Screen* source, NavigationPriority priority, std::type_index target,
                              std::function<bool()> stillValid, Factory create);
    bool _allowed(Action action, NavigationPriority priority) const;
    void _commit();
    bool _apply(Intent& intent);
    void _attachContent(Screen& screen);
    void _destroyTop();
    void _showScreen(Screen& screen, bool visible);

    GRoot* m_groot = nullptr;
    GComponent* m_screenLayer = nullptr;
    GComponent* m_uiLayer = nullptr;
    std::vector<std::unique_ptr<Screen>> m_screenStack;
    std::unique_ptr<UIManager> m_uiManager;
    std::vector<Intent> m_intents;
    uint64_t m_nextId = 1;
    uint64_t m_generation = 0;
    bool m_updating = false;
    bool m_dispatchingBack = false;
    bool m_destroying = false;
    bool m_departing = false;
    bool m_purgeSpineCachePending = false;
};

}  // namespace gameui
