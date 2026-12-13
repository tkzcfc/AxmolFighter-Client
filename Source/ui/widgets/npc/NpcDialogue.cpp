#include "NpcDialogue.h"

#include "mugen/render/battle/TownNpcPresenter.h"
#include "mugen/render/spine/MgSkeletonAnimation.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace gameui
{
namespace
{
constexpr double kSecondsPerCodepoint = 0.05;
constexpr float kHideSeconds = 0.10f;
constexpr const char* kOwnerWatch = "NpcDialogue.owner";
const ax::Color3B kInk(231, 238, 241);
const ax::Color3B kGold(240, 199, 127);
const ax::Color3B kMuted(159, 181, 194);

// 索引只记录完整 Unicode 码点的字节末尾；无效输入保留原文并停止逐字切分。
bool codepointEnds(const std::string& text, std::vector<size_t>& ends)
{
    for (size_t offset = 0; offset < text.size();)
    {
        const auto first = static_cast<unsigned char>(text[offset]);
        size_t length = 0;
        uint32_t value = 0;
        uint32_t minimum = 0;
        if (first <= 0x7F)
        {
            length = 1;
            value = first;
        }
        else if (first >= 0xC2 && first <= 0xDF)
        {
            length = 2;
            value = first & 0x1F;
            minimum = 0x80;
        }
        else if (first >= 0xE0 && first <= 0xEF)
        {
            length = 3;
            value = first & 0x0F;
            minimum = 0x800;
        }
        else if (first >= 0xF0 && first <= 0xF4)
        {
            length = 4;
            value = first & 0x07;
            minimum = 0x10000;
        }
        else
            return false;
        if (length > text.size() - offset)
            return false;
        for (size_t index = 1; index < length; ++index)
        {
            const auto next = static_cast<unsigned char>(text[offset + index]);
            if ((next & 0xC0) != 0x80)
                return false;
            value = (value << 6) | (next & 0x3F);
        }
        if (value < minimum || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF))
            return false;
        offset += length;
        ends.push_back(offset);
    }
    return true;
}

GTextField* makeText(GComponent& parent, const char* name, float size, const ax::Color3B& color,
                     bool title = false)
{
    auto* text = GBasicTextField::create();
    text->name = name;
    text->setTouchable(false);
    text->setAutoSize(AutoSizeType::NONE);
    auto* format = text->getTextFormat();
    format->face = title ? "fonts/font-title.ttf" : "fonts/font-normal.ttf";
    format->fontSize = size;
    format->color = color;
    format->verticalAlign = ax::TextVAlignment::CENTER;
    text->applyTextFormat();
    parent.addChild(text);
    return text;
}

GGraph* makeRect(GComponent& parent, const char* name, const ax::Color4F& fill,
                 const ax::Color4F& border = ax::Color4F(0, 0, 0, 0))
{
    auto* graph = GGraph::create();
    graph->name = name;
    graph->setTouchable(false);
    graph->drawRect(1, 1, border.a > 0 ? 1 : 0, border, fill);
    parent.addChild(graph);
    return graph;
}

GComponent* makeButton(GComponent& parent, const char* name, const std::string& title, bool primary)
{
    auto* button = GComponent::create();
    button->name = name;
    button->setSize(primary ? 156.0f : 92.0f, 44);
    button->setOpaque(true);
    auto* background = makeRect(*button, "background",
                                primary ? ax::Color4F(0.87f, 0.70f, 0.43f, 1)
                                        : ax::Color4F(0.08f, 0.14f, 0.20f, 0.90f),
                                ax::Color4F(0.73f, 0.62f, 0.43f, primary ? 1.0f : 0.45f));
    background->setSize(button->getWidth(), button->getHeight());
    background->addRelation(button, RelationType::Size);
    auto* label = makeText(*button, "title", 19, primary ? ax::Color3B(29, 39, 48) : kInk);
    label->setSize(button->getWidth(), button->getHeight());
    label->addRelation(button, RelationType::Size);
    label->getTextFormat()->align = ax::TextHAlignment::CENTER;
    label->applyTextFormat();
    label->setText(title);
    button->addEventListener(UIEventType::RollOver, [background](EventContext*) { background->setAlpha(0.8f); });
    button->addEventListener(UIEventType::RollOut, [background](EventContext*) { background->setAlpha(1.0f); });
    parent.addChild(button);
    return button;
}
}  // namespace

NpcDialogue::NpcDialogue(NpcDialogueParams params) : m_params(std::move(params))
{
    m_options.hasBackground = true;
    m_options.backgroundOpacity = 88;
    m_options.fullscreen = false;
    m_options.closeOnClickBg = false;
    m_text = mugen::TownNpcPresenter::normalizeSpeechText(m_params.text);
    m_validUtf8 = codepointEnds(m_text, m_codepointEnds);
    if (!m_validUtf8)
        AXLOGE("NpcDialogue: invalid UTF-8 text for NPC {}", m_params.npcId);
}

NpcDialogue::~NpcDialogue()
{
    m_params.onClosed = {};
    m_portraitLifetime.reset();
    stopKeyboard();
}

GComponent* NpcDialogue::onCreateContent()
{
    auto* content = GComponent::create();
    content->name = "npcDialogue";
    content->setSize(m_root->getWidth(), m_root->getHeight());
    content->addRelation(m_root, RelationType::Size);
    content->setOpaque(true);
    m_root->setOpaque(true);

    m_portrait = GLoader3D::create();
    m_portrait->name = "portrait";
    m_portrait->setTouchable(false);
    m_portrait->setVerticalAlign(ax::TextVAlignment::BOTTOM);
    m_portrait->setVisible(false);
    content->addChild(m_portrait);
    m_shadow = makeRect(*content, "shadow", ax::Color4F(0.015f, 0.025f, 0.04f, 0.35f));
    m_panel = GComponent::create();
    m_panel->name = "panel";
    m_panel->setOpaque(true);
    content->addChild(m_panel);
    m_panelBackground = makeRect(*m_panel, "background", ax::Color4F(0.055f, 0.10f, 0.15f, 0.97f),
                                 ax::Color4F(0.46f, 0.56f, 0.62f, 0.65f));
    m_accent = makeRect(*m_panel, "accent", ax::Color4F(0.94f, 0.78f, 0.50f, 1));
    m_name = makeText(*m_panel, "name", 25, kGold, true);
    m_name->setText(m_params.name);
    m_name->setVisible(!m_params.name.empty());

    // 复用现有滚动正文，长对话仍是一段完整文本，拖动不会被当作继续。
    m_scroll = UIPackage::createObject("Common_Base", "ScrollText")->as<GLabel>();
    m_scroll->name = "body";
    m_scroll->setOpaque(true);
    m_panel->addChild(m_scroll);
    m_body = m_scroll->getTextField();
    m_body->name = "text";
    m_body->setPivot(0, 0, false);
    m_body->setPosition(0, 0);
    m_body->setUBBEnabled(false);
    m_body->setAutoSize(AutoSizeType::HEIGHT);
    auto* format = m_body->getTextFormat();
    format->face = "fonts/font-normal.ttf";
    format->fontSize = 23;
    format->lineSpacing = 8;
    format->color = kInk;
    format->align = ax::TextHAlignment::LEFT;
    format->verticalAlign = ax::TextVAlignment::TOP;
    m_body->applyTextFormat();
    m_body->setText("");
    m_scroll->getScrollPane()->setBouncebackEffect(false);
    m_hint = makeText(*m_panel, "hint", 15, kMuted);
    m_next = makeButton(*m_panel, "next", "显示全部", true);
    m_close = makeButton(*content, "close", "关闭", false);
    return content;
}

void NpcDialogue::onCreate()
{
    const std::weak_ptr<UIWidget> weak = weak_from_this();
    m_root->addEventListener(UIEventType::SizeChange, [weak](EventContext*) {
        if (auto widget = weak.lock())
            static_cast<NpcDialogue&>(*widget).layout();
    });
    for (int type : {UIEventType::TouchBegin, UIEventType::TouchMove, UIEventType::TouchEnd,
                     UIEventType::MouseWheel, UIEventType::RightClick, UIEventType::MiddleClick})
        m_content->addEventListener(type, [](EventContext* context) { context->stopPropagation(); });

    addClickListener(m_content, [weak](EventContext* context) {
        context->stopPropagation();
        if (auto widget = weak.lock())
            static_cast<NpcDialogue&>(*widget).advance();
    });
    addClickListener(m_next, [weak](EventContext* context) {
        context->stopPropagation();
        if (auto widget = weak.lock())
            static_cast<NpcDialogue&>(*widget).advance();
    });
    addClickListener(m_close, [weak](EventContext* context) {
        context->stopPropagation();
        if (auto widget = weak.lock(); widget && widget->getUIManager()->getTopRenderedWidget() == widget.get())
            widget->getUIManager()->requestBack();
    });

    // UIManager 不更新被所属界面隐藏的控件，因此独立观察所属界面的可见性。
    m_root->displayObject()->schedule([weak](float) {
        if (auto widget = weak.lock())
            static_cast<NpcDialogue&>(*widget).watchOwner();
    }, kOwnerWatch);
    layout();
    refreshText(false);
    loadPortrait();
}

void NpcDialogue::onShow()
{
    const std::weak_ptr<UIWidget> weak = weak_from_this();
    m_keyboard = ax::EventListenerKeyboard::create();
    m_keyboard->onKeyPressed = [weak](ax::EventKeyboard::KeyCode key, ax::Event* event) {
        auto widget = weak.lock();
        if (!widget)
            return;
        auto& dialogue = static_cast<NpcDialogue&>(*widget);
        if (!dialogue.ownsInput())
            return;
        event->stopPropagation();
        if (!dialogue.m_heldKeys.insert(key).second)
            return;
        using Key = ax::EventKeyboard::KeyCode;
        if (key == Key::KEY_BACKSPACE)
            dialogue.getUIManager()->requestBack();
        else if (key == Key::KEY_RETURN || key == Key::KEY_ENTER || key == Key::KEY_KP_ENTER || key == Key::KEY_SPACE)
            dialogue.advance();
    };
    // 释放事件仍交给先前持有物理按键的监听器，避免对话关闭后留下按住状态。
    m_keyboard->onKeyReleased = [weak](ax::EventKeyboard::KeyCode key, ax::Event*) {
        if (auto widget = weak.lock())
        {
            auto& dialogue = static_cast<NpcDialogue&>(*widget);
            dialogue.m_heldKeys.erase(key);
        }
    };
    ax::Director::getInstance()->getEventDispatcher()->addEventListenerWithFixedPriority(m_keyboard, -10);
}

void NpcDialogue::onBack()
{
    cancel();
}

bool NpcDialogue::ownsInput() const
{
    if (m_destroying || !m_stackVisible || !m_root || !m_root->isVisible())
        return false;
    if (m_state != UIState::Visible && m_state != UIState::Showing && m_state != UIState::Hiding)
        return false;
    const auto* top = m_manager ? m_manager->getTopRenderedWidget() : nullptr;
    return !top || top == this || top->getRoot()->getSortingOrder() < m_root->getSortingOrder();
}

void NpcDialogue::onUpdate(float dt)
{
    if (m_state != UIState::Visible || !m_validUtf8 || m_revealed == m_codepointEnds.size() ||
        !std::isfinite(dt) || dt <= 0)
        return;
    m_revealSeconds += static_cast<double>(dt);
    const size_t count = static_cast<size_t>(std::min(static_cast<double>(m_codepointEnds.size()),
                                                      m_revealSeconds / kSecondsPerCodepoint + 0.000001));
    if (count != m_revealed)
    {
        m_revealed = count;
        refreshText(true);
    }
}

void NpcDialogue::reveal()
{
    if (m_state != UIState::Visible)
        return;
    m_revealed = m_codepointEnds.size();
    refreshText(false);
    m_scroll->getScrollPane()->scrollTop();
}

void NpcDialogue::advance()
{
    if (m_state != UIState::Visible || !m_stackVisible)
        return;
    if (m_validUtf8 && m_revealed < m_codepointEnds.size())
    {
        reveal();
        return;
    }
    m_completed = true;
    close();
}

void NpcDialogue::cancel()
{
    if (m_state != UIState::Visible)
        return;
    m_completed = false;
    close();
}

void NpcDialogue::refreshText(bool followEnd)
{
    const bool typing = m_validUtf8 && m_revealed < m_codepointEnds.size();
    const size_t bytes = !m_validUtf8 ? m_text.size() : (m_revealed == 0 ? 0 : m_codepointEnds[m_revealed - 1]);
    m_body->setText(m_text.substr(0, bytes));
    m_scroll->ensureBoundsCorrect();
    m_next->getChild("title")->setText(typing ? "显示全部" : "结束对话");
    m_hint->setText(typing ? "点击显示全部" :
                    (m_body->getHeight() > m_scroll->getHeight() ? "上下滑动阅读" : "点击继续"));
    if (followEnd)
        m_scroll->getScrollPane()->scrollBottom();
}

void NpcDialogue::layout()
{
    const float width = m_root->getWidth();
    const float height = m_root->getHeight();
    const float margin = std::clamp(width * 0.025f, 12.0f, 32.0f);
    const float panelWidth = std::max(1.0f, std::min(width - margin * 2, 1200.0f));
    const float panelHeight = std::max(1.0f, std::min(std::clamp(height * 0.36f, 220.0f, 280.0f),
                                                    height - margin * 2));
    const float pad = std::min(30.0f, panelWidth * 0.065f);
    m_panel->setSize(panelWidth, panelHeight);
    m_panel->setPosition((width - panelWidth) * 0.5f, height - margin - panelHeight);
    m_shadow->setSize(panelWidth, panelHeight);
    m_shadow->setPosition(m_panel->getX() + 5, m_panel->getY() + 6);
    m_panelBackground->setSize(panelWidth, panelHeight);
    m_accent->setSize(56, 3);
    m_accent->setPosition(pad, 0);
    m_name->setSize(std::max(1.0f, panelWidth - pad * 2), 42);
    m_name->setPosition(pad, 12);
    m_scroll->setSize(std::max(1.0f, panelWidth - pad * 2), std::max(1.0f, panelHeight - 126));
    m_scroll->setPosition(pad, 63);
    m_body->setWidth(m_scroll->getWidth());
    m_body->setPosition(0, 0);
    const float nextWidth = std::min(156.0f, panelWidth * 0.48f);
    m_next->setSize(nextWidth, 44);
    m_next->setPosition(panelWidth - pad - nextWidth, panelHeight - 56);
    m_hint->setSize(std::max(1.0f, panelWidth - pad * 2 - nextWidth - 12), 44);
    m_hint->setPosition(pad, panelHeight - 56);
    m_close->setPosition(std::max(0.0f, width - margin - m_close->getWidth()), margin);
    const float portraitHeight = std::max(1.0f, m_panel->getY() + 44 - margin);
    m_portrait->setSize(std::min(400.0f, width * 0.46f), portraitHeight);
    m_portrait->setPosition(m_panel->getX() + pad, margin);
    fitPortrait();
    refreshText(false);
}

void NpcDialogue::requestPortrait(int32_t resourceId, PortraitCallback onLoaded)
{
    mugen::MgSkeletonAnimation::createFromCacheAsync(resourceId, std::move(onLoaded));
}

void NpcDialogue::loadPortrait()
{
    if (m_params.portraitResourceId <= 0)
    {
        AXLOGD("NpcDialogue: NPC {} has no portrait resource", m_params.npcId);
        return;
    }
    m_portraitLifetime = std::make_shared<const uint8_t>(0);
    const std::weak_ptr<const void> lifetime = m_portraitLifetime;
    const std::weak_ptr<UIWidget> weak = weak_from_this();
    requestPortrait(m_params.portraitResourceId, [weak, lifetime](mugen::MgSkeletonAnimation* skeleton) {
        if (lifetime.expired())
            return;
        auto widget = weak.lock();
        if (!widget)
            return;
        auto& dialogue = static_cast<NpcDialogue&>(*widget);
        if (dialogue.m_destroying || !dialogue.m_stackVisible || dialogue.m_state == UIState::Hiding ||
            dialogue.m_state == UIState::None)
            return;
        if (!skeleton)
        {
            AXLOGW("NpcDialogue: portrait {} failed for NPC {}", dialogue.m_params.portraitResourceId,
                   dialogue.m_params.npcId);
            return;
        }
        if (!skeleton->setAnimation(0, "normal", true))
        {
            AXLOGW("NpcDialogue: portrait {} has no normal animation for NPC {}",
                   dialogue.m_params.portraitResourceId, dialogue.m_params.npcId);
            return;
        }
        skeleton->setAutoUpdate(false);
        skeleton->update(0);
        dialogue.m_portraitBounds = skeleton->getBoundingBox();
        const auto& bounds = dialogue.m_portraitBounds;
        if (!std::isfinite(bounds.origin.x) || !std::isfinite(bounds.origin.y) ||
            !std::isfinite(bounds.size.width) || !std::isfinite(bounds.size.height) ||
            bounds.size.width <= 0 || bounds.size.height <= 0)
        {
            AXLOGW("NpcDialogue: portrait {} has invalid bounds for NPC {}",
                   dialogue.m_params.portraitResourceId, dialogue.m_params.npcId);
            return;
        }
        dialogue.m_skeleton = skeleton;
        dialogue.m_portrait->setContent(skeleton);
        dialogue.fitPortrait();
        dialogue.m_portrait->setVisible(true);
        skeleton->setAutoUpdate(true);
    });
}

void NpcDialogue::fitPortrait()
{
    if (!m_skeleton)
        return;
    const float scale = std::min(m_portrait->getWidth() / m_portraitBounds.size.width,
                                 m_portrait->getHeight() / m_portraitBounds.size.height);
    m_skeleton->setScale(scale);
    m_skeleton->setPosition(m_portrait->getWidth() * 0.5f - m_portraitBounds.getMidX() * scale,
                            -m_portraitBounds.getMinY() * scale);
}

void NpcDialogue::watchOwner()
{
    if (m_stackVisible || m_destroying || m_state == UIState::None || m_state == UIState::Hidden)
        return;
    m_completed = false;
    if (m_state == UIState::Hiding)
        GTween::kill(m_content, TweenPropType::Alpha, true);
    else
        cancel();
}

void NpcDialogue::doHideAnimation(std::function<void()> done)
{
    m_portraitLifetime.reset();
    if (!m_root->isVisible())
    {
        done();
        return;
    }
    GTween::toFloat(m_content->getAlpha(), 0.0f, kHideSeconds)
        ->setEase(EaseType::QuadOut)
        ->setTarget(m_content, TweenPropType::Alpha)
        ->onComplete(std::move(done));
}

void NpcDialogue::notifyClosed(bool completed)
{
    if (m_notified)
        return;
    m_notified = true;
    auto callback = std::move(m_params.onClosed);
    m_params.onClosed = {};
    if (callback)
        callback(completed);
}

void NpcDialogue::stopKeyboard()
{
    if (m_keyboard)
    {
        ax::Director::getInstance()->getEventDispatcher()->removeEventListener(m_keyboard);
        m_keyboard = nullptr;
    }
    m_heldKeys.clear();
}

void NpcDialogue::onHide()
{
    m_portraitLifetime.reset();
    stopKeyboard();
    if (m_skeleton)
        m_skeleton->setAutoUpdate(false);
    notifyClosed(m_completed && m_state == UIState::Hidden && !m_destroying && m_stackVisible);
}

void NpcDialogue::onStopAnimations()
{
    m_destroying = true;
    m_portraitLifetime.reset();
    GTween::kill(m_content, TweenPropType::None, false);
}

void NpcDialogue::onDestroy()
{
    stopKeyboard();
    m_root->removeEventListener(UIEventType::SizeChange);
    m_root->displayObject()->unschedule(kOwnerWatch);
    m_portraitLifetime.reset();
    notifyClosed(false);
    if (m_skeleton)
        m_skeleton->setAutoUpdate(false);
    m_portrait->setContent(nullptr);
    m_skeleton = nullptr;
    m_panel = nullptr;
    m_shadow = nullptr;
    m_panelBackground = nullptr;
    m_accent = nullptr;
    m_name = nullptr;
    m_scroll = nullptr;
    m_body = nullptr;
    m_hint = nullptr;
    m_next = nullptr;
    m_close = nullptr;
    m_portrait = nullptr;
}

}  // namespace gameui
