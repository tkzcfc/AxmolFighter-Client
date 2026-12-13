#include "StartupView.h"

#include "axmol.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <utility>

namespace gameui
{
namespace
{
constexpr float kTrackWidth = 460.0f;
const ax::Color4B kInk{16, 21, 30, 255};
const ax::Color4B kGold{255, 204, 108, 255};

std::string_view statusText(const StartupViewState& state, bool english)
{
    switch (state.phase)
    {
    case StartupPhase::Preparing:
        return english ? "Preparing game files..." : "正在准备游戏资源…";
    case StartupPhase::Loading:
        return english ? "Loading game files..." : "正在加载游戏资源…";
    case StartupPhase::Leaving:
        return english ? "Exiting..." : "正在退出…";
    case StartupPhase::RetryableError:
    case StartupPhase::FatalError:
        break;
    }
    switch (state.failure)
    {
    case StartupFailure::Interface:
        return english ? "Cannot load the game interface" : "无法读取基础界面文件";
    case StartupFailure::GameConfig:
        return english ? "Cannot load game settings" : "游戏配置加载失败";
    case StartupFailure::Avatar:
        return english ? "Cannot load character files" : "角色资源加载失败";
    case StartupFailure::Resources:
    case StartupFailure::None:
        break;
    }
    return english ? "Cannot load game files" : "游戏资源加载失败";
}

ax::MenuItemSprite* makeButton(ax::Label* title, bool primary, const ax::ccMenuCallback& callback)
{
    const auto normal = primary ? kGold : ax::Color4B{49, 61, 79, 255};
    const auto pressed = primary ? ax::Color4B{224, 165, 69, 255} : ax::Color4B{35, 44, 59, 255};
    auto* item = ax::MenuItemSprite::create(ax::LayerColor::create(normal, 160, 52),
                                            ax::LayerColor::create(pressed, 160, 52), callback);
    if (primary)
        title->setTextColor(kInk);
    title->setPosition(80, 26);
    item->addChild(title);
    return item;
}
}  // namespace

StartupView::StartupView(ax::Scene& scene)
{
    auto* director = ax::Director::getInstance();
    const auto size = director->getVisibleSize();
    const auto center = size * 0.5f;
    m_root = ax::LayerColor::create(kInk, size.width, size.height);
    m_root->retain();
    m_root->setPosition(director->getVisibleOrigin());
    scene.addChild(m_root, 1000, "StartupView");
    // Menu 只接收命中按钮的触点，空白处也不能穿透到刚挂接的首屏。
    auto* shield = ax::EventListenerTouchOneByOne::create();
    shield->setSwallowTouches(true);
    shield->onTouchBegan = [](ax::Touch*, ax::Event*) { return true; };
    director->getEventDispatcher()->addEventListenerWithSceneGraphPriority(shield, m_root);

    // 用配置重载检查字体解码结果。系统字体只显示基本拉丁字符，避免缺字时看不到出口。
    const ax::TTFConfig heading("fonts/font-normal.ttf", 28, ax::GlyphCollection::DYNAMIC);
    const ax::TTFConfig body("fonts/font-normal.ttf", 22, ax::GlyphCollection::DYNAMIC);
    m_status = ax::Label::createWithTTF(heading, "正在准备游戏资源…");
    m_percent = ax::Label::createWithTTF(body, "0%");
    m_systemFont = !m_status || !m_percent;
    if (m_systemFont)
    {
        m_status = ax::Label::createWithSystemFont("Preparing game files...", "sans-serif", 28);
        m_percent = ax::Label::createWithSystemFont("0%", "sans-serif", 22);
    }
    m_root->addChild(m_status, 1, "status");
    m_percent->setTextColor(kGold);
    m_percent->setPosition(center.x + kTrackWidth / 2, center.y + 45);
    m_percent->setAnchorPoint({1, 0.5f});
    m_root->addChild(m_percent, 1, "percent");

    m_track = ax::LayerColor::create({49, 61, 79, 255}, kTrackWidth, 6);
    m_track->setPosition(center.x - kTrackWidth / 2, center.y + 6);
    m_fill = ax::LayerColor::create(kGold, kTrackWidth, 6);
    m_track->addChild(m_fill, 1, "fill");
    m_root->addChild(m_track, 1, "track");

    auto* retry = m_systemFont ? ax::Label::createWithSystemFont("Retry", "sans-serif", 22)
                               : ax::Label::createWithTTF(body, "重试");
    auto* exit = m_systemFont ? ax::Label::createWithSystemFont("Exit", "sans-serif", 22)
                              : ax::Label::createWithTTF(body, "退出");
    m_retry = makeButton(retry, true, [this](ax::Object*) { request(StartupAction::Retry); });
    m_exit = makeButton(exit, false, [this](ax::Object*) { request(StartupAction::Exit); });
    m_retry->setName("retry");
    m_exit->setName("exit");
    m_retry->setPosition(88, -66);
    auto* menu = ax::Menu::create(m_exit, m_retry, nullptr);
    menu->setPosition(center);
    m_root->addChild(menu, 2, "actions");

    m_keyboard = ax::EventListenerKeyboard::create();
    m_keyboard->retain();
    m_keyboard->onKeyPressed = [this](ax::EventKeyboard::KeyCode key, ax::Event* event) {
        if (key != ax::EventKeyboard::KeyCode::KEY_ESCAPE)
            return;
        event->stopPropagation();
        if (!static_cast<ax::EventKeyboard*>(event)->isRepeat())
            request(StartupAction::Exit);
    };
    // 上下文挂接与启动层移除可发生在同一帧，优先于普通页面的返回监听。
    director->getEventDispatcher()->addEventListenerWithFixedPriority(m_keyboard, -40);
    render(m_state);
}

StartupView::~StartupView()
{
    ax::Director::getInstance()->getEventDispatcher()->removeEventListener(m_keyboard);
    m_keyboard->release();
    m_retry->setCallback(nullptr);
    m_exit->setCallback(nullptr);
    m_root->removeFromParent();
    m_root->release();
}

void StartupView::render(const StartupViewState& state)
{
    if (state.attempt != m_state.attempt)
    {
        m_request.reset();
        m_submitted = false;
    }
    m_state = state;
    const bool retry = state.phase == StartupPhase::RetryableError;
    const bool leaving = state.phase == StartupPhase::Leaving;
    const bool progress = state.phase == StartupPhase::Loading && state.progress01 >= 0 &&
                          std::isfinite(state.progress01);
    const auto center = m_root->getContentSize() * 0.5f;
    m_status->setString(statusText(state, m_systemFont));
    m_status->setAnchorPoint({progress ? 0.0f : 0.5f, 0.5f});
    m_status->setPosition(center.x - (progress ? kTrackWidth / 2 : 0), center.y + (progress ? 45 : 24));
    m_percent->setVisible(progress);
    m_track->setVisible(progress);
    if (progress)
    {
        // 所有任务结束也可能有失败项，交付结果由启动流程判定。
        const float fraction = std::min(state.progress01, 0.99f);
        m_fill->changeWidth(kTrackWidth * fraction);
        m_percent->setString(std::to_string(static_cast<int>(fraction * 100)) + "%");
    }
    m_exit->setPosition(retry ? -88 : 0, -66);
    m_exit->setVisible(!leaving);
    m_retry->setVisible(retry);
    m_exit->setEnabled(!leaving && !m_submitted);
    m_retry->setEnabled(retry && !m_submitted);
}

void StartupView::request(StartupAction action)
{
    if (m_submitted || m_state.phase == StartupPhase::Leaving ||
        (action == StartupAction::Retry && m_state.phase != StartupPhase::RetryableError))
        return;
    m_submitted = true;
    m_request = StartupRequest{m_state.attempt, action};
    m_retry->setEnabled(false);
    m_exit->setEnabled(false);
}

std::optional<StartupRequest> StartupView::takeAction()
{
    return std::exchange(m_request, std::nullopt);
}

}  // namespace gameui
