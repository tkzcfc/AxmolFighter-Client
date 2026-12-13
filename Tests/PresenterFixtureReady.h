#pragma once

#include "axmol.h"
#include "mugen/avatar/render/Avatar.h"
#include "mugen/render/spine/MgSkeletonAnimation.h"

#include <chrono>
#include <thread>

namespace presenter_fixture
{
// 未就绪的身体壳尚无最终坐标；只观察显示树中的真实资源状态。
inline bool appearancesReady(ax::Node& root, size_t& bodies)
{
    if (auto* avatar = dynamic_cast<mugen::Avatar*>(&root))
    {
        ++bodies;
        return avatar->currentAppearanceReady();
    }
    if (auto* skeleton = dynamic_cast<mugen::MgSkeletonAnimation*>(&root))
    {
        ++bodies;
        return skeleton->isValid();
    }
    bool ready = true;
    for (auto* child : root.getChildren())
        ready = appearancesReady(*child, bodies) && ready;
    return ready;
}

// 等待期间不推进表现时间；每次 present 后重新读取壳，允许延迟创建和替换。
template <class Present>
bool waitForAppearances(ax::Node& root, Present present)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do
    {
        ax::Director::getInstance()->getScheduler()->update(0.0f);
        present();
        size_t bodies = 0;
        if (appearancesReady(root, bodies) && bodies != 0)
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

// 取消节点后有限推进已回投的回调；公共接口不能证明后台任务已全部退出。
inline void pumpCancelledCallbacks()
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
    do
    {
        ax::AutoreleasePool callbacks("PresenterFixtureReady.cleanup");
        ax::Director::getInstance()->getScheduler()->update(0.0f);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < deadline);
}
}  // namespace presenter_fixture
