#include "ui/widgets/settings/ClickRunModePanel.h"

#include "AppContext.h"
#include "core/audio/AudioManager.h"
#include "ui/input/ClickRunModeStore.h"
#include "ui/input/InputFocus.h"
#include "ui/widgets/common/MessageDialog.h"

#include <utility>

namespace gameui
{
ClickRunModePanel::ClickRunModePanel(std::int64_t characterId) : m_characterId(characterId)
{
    m_options.hasBackground = true;
    m_options.backgroundOpacity = 153;
    m_options.fullscreen = false;
    m_options.draggable = false;
    m_options.closeOnClickBg = false;
}

std::weak_ptr<ClickRunModePanel> ClickRunModePanel::show()
{
    auto& context = AppContext::get();
    auto* manager = context.uiManager();
    if (!manager)
    {
        AXLOGE("ClickRunModePanel: cannot open without a UI manager");
        return {};
    }
    const auto* session = context.gameSession();
    const std::int64_t characterId = session ? session->selectedCharacter.characterID : 0;
    if (characterId <= 0)
    {
        AXLOGE("ClickRunModePanel: cannot open without a positive selected character identity");
        MessageDialog::show("请先选择角色，再打开设置。");
        return {};
    }
    return manager->open<ClickRunModePanel>(characterId);
}

std::vector<std::string> ClickRunModePanel::getPackages() const
{
    return {"UI/Common_Base", "UI/Screen_Town"};
}

GComponent* ClickRunModePanel::onCreateContent()
{
    m_root->setOpaque(true);
    auto* content = createCenteredComponent("Screen_Town", "ClickRunModePanel");
    content->addRelation(m_root, RelationType::Middle_Middle);
    content->setOpaque(true);
    return content;
}

void ClickRunModePanel::onCreate()
{
    m_mode = m_content->getController("mode");
    AXASSERT(m_mode, "ClickRunModePanel requires the mode controller");
    m_runChoice = getChild<GButton>("runChoice");
    m_walkThenRunChoice = getChild<GButton>("walkThenRunChoice");
    m_bgmButton = getChild<GButton>("bgmButton");
    m_sfxButton = getChild<GButton>("sfxButton");
    m_bgmStatusText = getChild<GTextField>("bgmStatusText");
    m_sfxStatusText = getChild<GTextField>("sfxStatusText");
    m_saveButton = getChild<GButton>("saveButton");
    m_cancelButton = getChild<GButton>("cancelButton");
    m_closeButton = getChild<GButton>("closeButton");
    m_statusText = getChild<GTextField>("statusText");

    addClickListener(m_runChoice, [this](EventContext*) { chooseMode(mugen::sim::ClickRunMode::Run); });
    addClickListener(m_walkThenRunChoice, [this](EventContext*) { chooseMode(mugen::sim::ClickRunMode::WalkThenRun); });
    addClickListener(m_bgmButton, [this](EventContext*) { toggleBGM(); });
    addClickListener(m_sfxButton, [this](EventContext*) { toggleSFX(); });
    addClickListener(m_saveButton, [this](EventContext*) { saveDraft(); });
    addClickListener(m_cancelButton, [this](EventContext*) { discardAndClose(); });
    addClickListener(m_closeButton, [this](EventContext*) { discardAndClose(); });

    // 创建阶段尚未注册到管理器；只读取一次存储并绘制，不在此查询管理器或关闭控件。
    m_draft = loadClickRunModeForCharacter(m_characterId);
    paintDraft();
    paintAudio();
    if (m_characterId <= 0)
        setStatus("无法读取角色信息，请关闭后重试。", true);
    else if (!m_draft)
        setStatus("读取设置失败，请重新选择后保存。", true);
    else
        setStatus("", false);
    setAcceptsInput(false);
}

bool ClickRunModePanel::canAcceptInput() const
{
    const auto* manager = getUIManager();
    return getState() == UIState::Visible && m_acceptsInput && m_stackVisible && m_root->isVisible() && manager &&
           manager->getTopRenderedWidget() == this;
}

void ClickRunModePanel::setAcceptsInput(bool acceptsInput)
{
    m_acceptsInput = acceptsInput;
    m_bgmButton->setTouchable(acceptsInput);
    m_sfxButton->setTouchable(acceptsInput);
    const bool canChoose = acceptsInput && m_characterId > 0;
    m_runChoice->setTouchable(canChoose);
    m_walkThenRunChoice->setTouchable(canChoose);
    const bool canSave = canChoose && m_draft.has_value();
    m_saveButton->setTouchable(canSave);
    m_saveButton->setGrayed(!canSave);
}

void ClickRunModePanel::paintDraft()
{
    if (!m_draft)
    {
        m_mode->setSelectedPage("unselected");
        return;
    }
    // 发布页名与模拟枚举各自独立，不把控制器页下标作为存储值。
    switch (*m_draft)
    {
    case mugen::sim::ClickRunMode::Run:
        m_mode->setSelectedPage("run");
        break;
    case mugen::sim::ClickRunMode::WalkThenRun:
        m_mode->setSelectedPage("walkThenRun");
        break;
    }
}

void ClickRunModePanel::setStatus(const std::string& text, bool error)
{
    m_statusText->setText(text);
    m_statusText->setColor(error ? ax::Color3B(255, 183, 169) : ax::Color3B(230, 214, 170));
}

void ClickRunModePanel::paintAudio()
{
    const auto* audio = game::AudioManager::getInstance();
    const auto paint = [](GButton* button, GTextField* status, bool enabled, const char* enableText, const char* disableText)
    {
        button->setTitle(enabled ? disableText : enableText);
        status->setText(enabled ? "已开启" : "已关闭");
        status->setColor(enabled ? ax::Color3B(230, 214, 170) : ax::Color3B(166, 177, 190));
    };
    paint(m_bgmButton, m_bgmStatusText, audio->musicEnabled(), "开启音乐", "关闭音乐");
    paint(m_sfxButton, m_sfxStatusText, audio->effectsEnabled(), "开启音效", "关闭音效");
}

void ClickRunModePanel::toggleBGM()
{
    if (!canAcceptInput())
        return;
    auto* audio = game::AudioManager::getInstance();
    audio->setMusicEnabled(!audio->musicEnabled());
    paintAudio();
}

void ClickRunModePanel::toggleSFX()
{
    if (!canAcceptInput())
        return;
    auto* audio = game::AudioManager::getInstance();
    audio->setEffectsEnabled(!audio->effectsEnabled());
    paintAudio();
}

void ClickRunModePanel::chooseMode(mugen::sim::ClickRunMode mode)
{
    if (!canAcceptInput() || m_characterId <= 0)
        return;
    m_draft = mode;
    paintDraft();
    setStatus("", false);
    setAcceptsInput(true);
}

void ClickRunModePanel::saveDraft()
{
    if (!canAcceptInput() || m_characterId <= 0 || !m_draft)
        return;
    // 同步存储期间也不再准入第二次操作；失败后恢复原草稿供显式重试。
    setAcceptsInput(false);
    if (!saveClickRunModeForCharacter(m_characterId, *m_draft))
    {
        setStatus("未能保存，请重试。", true);
        setAcceptsInput(true);
        return;
    }
    close();
}

void ClickRunModePanel::discardAndClose()
{
    if (!canAcceptInput())
        return;
    setAcceptsInput(false);
    close();
}

void ClickRunModePanel::onShow()
{
    InputFocus::releaseHeld();
    paintAudio();
    setAcceptsInput(true);
}

void ClickRunModePanel::doHideAnimation(std::function<void()> done)
{
    setAcceptsInput(false);
    Dialog::doHideAnimation(std::move(done));
}

void ClickRunModePanel::onHide()
{
    setAcceptsInput(false);
}

void ClickRunModePanel::onStopAnimations()
{
    setAcceptsInput(false);
    Dialog::onStopAnimations();
}

void ClickRunModePanel::onDestroy()
{
    setAcceptsInput(false);
    for (auto* button : {m_runChoice, m_walkThenRunChoice, m_bgmButton, m_sfxButton, m_saveButton, m_cancelButton, m_closeButton})
        button->removeEventListener(UIEventType::Click);
    m_draft.reset();
    m_mode = nullptr;
    m_runChoice = nullptr;
    m_walkThenRunChoice = nullptr;
    m_bgmButton = nullptr;
    m_sfxButton = nullptr;
    m_bgmStatusText = nullptr;
    m_sfxStatusText = nullptr;
    m_saveButton = nullptr;
    m_cancelButton = nullptr;
    m_closeButton = nullptr;
    m_statusText = nullptr;
}
}  // namespace gameui
