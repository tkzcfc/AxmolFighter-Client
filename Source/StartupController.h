#pragma once

#include "ui/core/Navigation.h"
#include "ui/widgets/common/StartupView.h"

#include <memory>

// 仅在场景更新中交付结果。返回 Running 后，场景接管上下文的更新和销毁。
class StartupController final
{
public:
    enum class Result { Waiting, Running, Exit };

    explicit StartupController(ax::Scene& scene);
    ~StartupController();
    Result update(float delta);
    const gameui::StartupViewState& state() const { return m_state; }

private:
    class Batch;
    void prepare();
    void checkResources();
    void openFirstScreen(float delta);
    void fail(gameui::StartupFailure failure);
    void release();

    ax::Scene& m_scene;
    gameui::StartupView m_view;
    gameui::StartupViewState m_state{1, gameui::StartupPhase::Preparing, -1.0f, gameui::StartupFailure::None};
    std::unique_ptr<Batch> m_batch;
    gameui::NavigationTicket m_initial;
    bool m_holdsLoginPackage = false;
    bool m_ownsContext = false;
    Result m_result = Result::Waiting;
};
