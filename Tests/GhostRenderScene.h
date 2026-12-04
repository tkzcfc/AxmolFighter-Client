#pragma once

#include "doctest/doctest.h"
#include "axmol.h"

#include <utility>
#include <vector>

namespace ghost_render_test
{
// Sprite 的离屏访问也需要 Director 默认相机；角色树仍独立于这个空场景。
class SceneScope
{
public:
    SceneScope()
    {
        auto* director = ax::Director::getInstance();
        REQUIRE(director->isValid());
        REQUIRE(director->getRenderView());
        REQUIRE(director->getNextScene() == nullptr);
        REQUIRE(director->getNotificationNode() == nullptr);
        m_nextDeltaTimeZero = director->isNextDeltaTimeZero();
        // 公共 API 无法恢复到空栈而不触发 end/reset；空根场景由 Director 保留到进程退出。
        ax::AutoreleasePool setupPool("GhostRenderScene.setup");
        if (!director->getRunningScene())
        {
            auto* baseline = ax::Scene::create();
            REQUIRE(baseline);
            baseline->setName("ghost_test_baseline");
            director->runWithScene(baseline);
            finishSceneChange(*baseline);
        }
        m_previous = director->getRunningScene();
        m_scene = ax::Scene::create();
        REQUIRE(m_scene);
        m_scene->setName("ghost_test_offscreen");
        REQUIRE(m_scene->getDefaultCamera());
        director->pushScene(m_scene);
        finishSceneChange(*m_scene);
        REQUIRE(director->getRunningScene() == m_scene);
        REQUIRE(ax::Camera::getDefaultCamera() == m_scene->getDefaultCamera());
        director->setNextDeltaTimeZero(m_nextDeltaTimeZero);
    }

    ~SceneScope()
    {
        auto* director = ax::Director::getInstance();
        CHECK(director->getRunningScene() == m_scene);
        CHECK(director->getNextScene() == nullptr);
        // 栈下始终有 previous，绝不弹出最后一层并清理共享设备、配置或纹理缓存。
        director->popScene();
        finishSceneChange(*m_previous);
        CHECK(director->getRunningScene() == m_previous);
        CHECK(director->getNextScene() == nullptr);
        director->setNextDeltaTimeZero(m_nextDeltaTimeZero);
    }

    SceneScope(const SceneScope&) = delete;
    SceneScope& operator=(const SceneScope&) = delete;

private:
    // 退出栈中的场景会暂时撤销相机登记，按公开子树保存并恢复原可见性。
    static void suspendCameras(ax::Node& root, std::vector<std::pair<ax::Camera*, bool>>& visibility)
    {
        if (auto* camera = dynamic_cast<ax::Camera*>(&root))
        {
            visibility.emplace_back(camera, camera->isVisible());
            camera->setVisible(false);
        }
        for (auto* child : root.getChildren())
            suspendCameras(*child, visibility);
    }

    // 只提交场景切换，不运行 Scheduler，也不绘制恢复场景中的任何相机或背景。
    static void finishSceneChange(ax::Scene& incoming)
    {
        auto* director = ax::Director::getInstance();
        const bool paused = director->isPaused();
        const bool stats = director->isStatsDisplay();
        const bool nextZero = director->isNextDeltaTimeZero();
        std::vector<std::pair<ax::Camera*, bool>> visibility;
        suspendCameras(incoming, visibility);
        ax::AutoreleasePool transitionPool("GhostRenderScene.transition");
        if (!paused)
            director->pause();
        director->setStatsDisplay(false);
        director->getRenderer()->clearDrawStats();
        director->mainLoop(0.0f);
        for (const auto& [camera, visible] : visibility)
            camera->setVisible(visible);
        if (!paused)
            director->resume();
        director->setStatsDisplay(stats);
        director->setNextDeltaTimeZero(nextZero);
        CHECK_EQ(director->getRenderer()->getDrawnBatches(), 0U);
        CHECK_EQ(director->getRenderer()->getDrawnVertices(), 0U);
    }

    ax::Scene* m_previous = nullptr;  // 由 Director 下层场景栈持有。
    ax::Scene* m_scene = nullptr;     // 由 Director 当前层持有，在恢复 previous 时释放。
    bool m_nextDeltaTimeZero = false;  // runWithScene/startAnimation 的一次性时钟标记。
};
}  // namespace ghost_render_test
