#pragma once

#include <cstdint>
#include <optional>

namespace ax
{
class Scene;
class LayerColor;
class Label;
class MenuItemSprite;
class EventListenerKeyboard;
}  // namespace ax

namespace gameui
{

enum class StartupAction { Retry, Exit };
enum class StartupPhase { Preparing, Loading, RetryableError, FatalError, Leaving };
enum class StartupFailure { None, Interface, GameConfig, Avatar, Resources };

struct StartupRequest
{
    std::uint64_t attempt;
    StartupAction action;
};

struct StartupViewState
{
    std::uint64_t attempt = 0;
    StartupPhase phase = StartupPhase::Preparing;
    float progress01 = -1.0f;
    StartupFailure failure = StartupFailure::None;
};

// 启动失败时可能尚无上下文、界面包和字体，按钮只向启动流程提交本次操作。
class StartupView final
{
public:
    explicit StartupView(ax::Scene& scene);
    ~StartupView();
    StartupView(const StartupView&) = delete;
    StartupView& operator=(const StartupView&) = delete;

    void render(const StartupViewState& state);
    std::optional<StartupRequest> takeAction();

private:
    void request(StartupAction action);

    ax::LayerColor* m_root;
    ax::Label* m_status;
    ax::Label* m_percent;
    ax::LayerColor* m_track;
    ax::LayerColor* m_fill;
    ax::MenuItemSprite* m_retry;
    ax::MenuItemSprite* m_exit;
    ax::EventListenerKeyboard* m_keyboard;
    bool m_systemFont = false;
    bool m_submitted = false;
    StartupViewState m_state;
    std::optional<StartupRequest> m_request;
};

}  // namespace gameui
