#pragma once

#include "AppContext.h"
#include "doctest/doctest.h"
#include "fairygui/tween/TweenManager.h"

#include <chrono>
#include <functional>
#include <memory>
#include <thread>
#include <utility>

namespace mugen
{
class MgSkeletonAnimation;
}

namespace gameui::test
{
// 在夹具中最先声明；所有控件、输入根和渲染拥有者先析构，再释放常驻包与骨架缓存。
class WidgetTestContext
{
public:
    using PortraitCallback = std::function<void(mugen::MgSkeletonAnimation*)>;

    void create()
    {
        AppContext::create();
        m_created = true;
    }

    ~WidgetTestContext()
    {
        if (!m_created)
            return;
        // 关闭已使生产弱令牌失效，仍等真实 IO 交付完成，避免把在途加载留给下一夹具。
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (m_portraits->pending != 0 && std::chrono::steady_clock::now() < deadline)
        {
            ax::Director::getInstance()->getScheduler()->update(1.0f / 60.0f);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK_MESSAGE(m_portraits->pending == 0, "Portrait callbacks must finish before AppContext teardown");
        clearAutoreleasedObjects();
        AppContext::destroy();
    }

    PortraitCallback trackPortrait(PortraitCallback callback)
    {
        ++m_portraits->pending;
        return [pending = m_portraits, callback = std::move(callback)](mugen::MgSkeletonAnimation* skeleton) {
            callback(skeleton);
            --pending->pending;
        };
    }

    void clearAutoreleasedObjects()
    {
        // kill 只标记 tween；正式更新释放其目标和回调后再清空节点的自动释放引用。
        fairygui::TweenManager::update(0.0f);
        m_pool.clear();
    }

private:
    struct PortraitLoads
    {
        size_t pending = 0;
    };

    ax::AutoreleasePool m_pool;
    std::shared_ptr<PortraitLoads> m_portraits = std::make_shared<PortraitLoads>();
    bool m_created = false;
};
}  // namespace gameui::test
