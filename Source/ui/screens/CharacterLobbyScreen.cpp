#include "CharacterLobbyScreen.h"

#include "AppContext.h"
#include "mugen/avatar/render/Avatar.h"
#include "mugen/conf/CharacterClassRules.h"
#include "ui/progress/SessionFashionAppearance.h"
#include "ui/widgets/character_lobby/CharacterCreationPanel.h"
#include "ui/widgets/common/MessageDialog.h"
#include "core/audio/AudioManager.h"
#include "fairygui/GLoader3D.h"
#include <net/client_game.pb.h>

namespace gameui
{

struct CharacterLobbyScreen::CallbackSource
{
    CallbackSource(CharacterLobbyScreen& screen, int64_t account, PartySessionIdentity sessionIdentity)
        : lobby(screen), playerId(account), identity(sessionIdentity)
    {
    }

    CharacterLobbyScreen& lobby;
    int64_t playerId;
    PartySessionIdentity identity;

    bool currentAccount() const
    {
        const auto& app = AppContext::get();
        auto* screens = lobby.getScreenManager();
        return screens->getCurrentScreen() == &lobby && !screens->isLeaving(lobby) &&
               app.gatewayAuthenticated() && playerId > 0 && app.gameSession()->account.playerID == playerId;
    }

    bool current() const
    {
        return currentAccount() && AppContext::get().gameSession()->party.identity() == identity;
    }

    bool confirmed(PartySessionIdentity selected, int64_t characterId) const
    {
        const auto& model = *AppContext::get().gameSession();
        return currentAccount() && model.party.matches(selected) && selected.playerId.value == playerId &&
               selected.characterId == characterId && model.selectedCharacterID == characterId &&
               model.selectedCharacter.characterID == characterId;
    }
};

void CharacterLobbyScreen::onEnter()
{
    const auto& session = *AppContext::get().gameSession();
    m_source = std::make_shared<CallbackSource>(*this, session.account.playerID, session.party.identity());
    auto startGameBtn    = this->getChild<GButton>("startGameBtn");
    auto createPlayerBtn = this->getChild<GButton>("createPlayerBtn");

    m_startGameBtn = startGameBtn;

    const std::weak_ptr<CallbackSource> weak = m_source;
    addClickListener(startGameBtn, [weak](EventContext* event) {
        if (const auto source = weak.lock())
            source->lobby.onClickStartGameButton(event);
    });
    addClickListener(createPlayerBtn, [weak](EventContext* event) {
        if (const auto source = weak.lock())
            source->lobby.onClickCreatePlayerButton(event);
    });

    requestCharacterList();
}

void CharacterLobbyScreen::onDeactivate()
{
    m_network.detach();
}

void CharacterLobbyScreen::onExit()
{
    m_source.reset();
    cancelSelection();
    m_startGameBtn->getTransition("t_click")->stop(false, false);
    if (m_entering)
        game::AudioManager::getInstance()->stopBGM();
}

void CharacterLobbyScreen::cancelSelection()
{
    if (!m_selecting.expired())
    {
        m_selecting.reset();
        AppContext::get().cancelSessionRequest();
    }
}

void CharacterLobbyScreen::onBack()
{
    cancelSelection();
}

void CharacterLobbyScreen::onUpdate(float)
{
    // 入场票由会话处理。仍能更新说明本页没有离场，不能因提交被拒而永久锁住列表。
    m_entering = false;
    if (m_selecting.expired() && !m_startGameBtn->getTransition("t_click")->isPlaying())
        getContent()->setTouchable(m_listReady);
    // 创角结果未知或面板被强制关闭时，等提示退场后再查询，避免重复提交或叠加弹窗。
    if (!m_listReady && m_listPending.expired() && m_source->current() &&
        !getScreenManager()->getUIManager()->hasRenderedWidget())
        requestCharacterList();
}

void CharacterLobbyScreen::requestCharacterList()
{
    if (!m_source->current() || !m_listPending.expired() || !m_selecting.expired())
        return;
    m_listReady = false;
    const std::weak_ptr<CallbackSource> weak = m_source;
    const auto attempt = std::make_shared<int>(0);
    m_listPending = attempt;
    PB::Game::FetchCharacterListReq req;
    m_network.call(req, [weak, attempt, identity = m_source->identity](const PB::Game::FetchCharacterListResp* resp,
                                                                      std::string_view) {
        const auto source = weak.lock();
        if (!source || source->lobby.m_listPending.lock() != attempt)
            return;
        source->lobby.m_listPending.reset();
        if (source->identity != identity || !source->current())
            return;
        if (!resp || !AppContext::get().gameSession()->setCharacterListFromResp(*resp))
        {
            MessageDialog::show("获取角色列表失败，是否重试？取消将返回登录。", [weak, identity]() {
                if (const auto retry = weak.lock(); retry && retry->identity == identity && retry->current())
                    retry->lobby.requestCharacterList();
            }, [weak, identity]() {
                if (const auto failed = weak.lock(); failed && failed->identity == identity && failed->current())
                    AppContext::get().returnToLogin();
            });
            return;
        }

        source->lobby.m_listReady = true;
        source->lobby.updateCharacterList();
    });
}

void CharacterLobbyScreen::updateCharacterList()
{
    auto* session = AppContext::get().gameSession();
    if (!session)
    {
        return;
    }

    const int characterCount  = static_cast<int>(session->characters.size());
    auto charactorList        = this->getChild<GLoader>("charactorList")->getComponent()->getChild("list")->as<GList>();
    auto currentSelectedIndex = charactorList->getSelectedIndex();

    charactorList->setNumItems(characterCount);

    for (int i = 0; i < characterCount; ++i)
    {
        auto item         = charactorList->getChildAt(i)->as<GButton>();
        auto nameText     = item->getChild("nameText")->as<GTextField>();
        auto avatarLoader = item->getChild("avatarLoader")->as<GLoader3D>();

        if (i >= static_cast<int>(session->characters.size()))
        {
            item->setTouchable(false);
            item->setSelected(false);
            nameText->setText("");
            avatarLoader->setContent(nullptr);
            continue;
        }

        const auto& c = session->characters[static_cast<size_t>(i)];
        item->setTouchable(true);
        item->setSelected(i == currentSelectedIndex);

        nameText->setText(fmt::format("Lv{} {}", c.level, c.name));

        const auto cls = mugen::character_class::fromId(c.classID);
        if (!cls)
        {
            AXLOGE("CharacterLobbyScreen: character {} has invalid class {}", c.characterID, c.classID);
            avatarLoader->setContent(nullptr);
            continue;
        }
        mugen::FashionAppearance appearance;
        const auto roleId = mugen::character_class::defaultRoleId(*cls);
        if (!roleId)
        {
            AXLOGE("CharacterLobbyScreen: character {} has no default role", c.characterID);
            avatarLoader->setContent(nullptr);
            continue;
        }
        appearance.roleId = *roleId;
        for (const auto& skin : c.defaultSkins)
        {
            if (skin.resFashionId <= 0)
                continue;
            appearance.baseFashion[static_cast<mugen::FashionPosition>(skin.position)] = skin.resFashionId;
        }
        for (const auto& f : c.fashions)
        {
            if (f.worn && f.configID > 0)
                appearance.equipFashion[static_cast<mugen::FashionPosition>(f.position)] = f.configID;
        }
        // 与城镇 / 副本相同：武装外观覆盖职业默认武器挂件。
        const int32_t weapon = armamentWeaponSpineId(c.armamentAppearanceId, *cls);
        if (weapon > 0)
            appearance.baseFashion[mugen::FashionPosition::kWeapon] = weapon;

        // 外观驱动创建（骨架异步装配，就绪自动浮现）
        auto* previewAvatar = mugen::Avatar::create(appearance);
        avatarLoader->setContent(nullptr);
        if (!previewAvatar)
        {
            AXLOGW("CharacterLobbyScreen: preview avatar failed classId={}", c.classID);
            continue;
        }

        previewAvatar->setMotion("stand", "", true);
        previewAvatar->setAutoPlay(true);
        previewAvatar->setPosition(avatarLoader->getWidth() * 0.5f, -avatarLoader->getHeight());
        avatarLoader->setContent(previewAvatar);
    }

    if (charactorList->getNumItems() && charactorList->getSelectedIndex() < 0)
    {
        charactorList->setSelectedIndex(0);
    }
}

bool CharacterLobbyScreen::isCurrentSession() const
{
    return m_source && m_source->current();
}

bool CharacterLobbyScreen::beginCreation()
{
    if (!isCurrentSession() || !m_listReady || !m_selecting.expired() || m_entering ||
        m_startGameBtn->getTransition("t_click")->isPlaying())
        return false;
    // 发出请求后服务端可能已经落库。只有明确拒绝或模型接纳新角色才能复用本地列表。
    m_listReady = false;
    return true;
}

void CharacterLobbyScreen::finishCreation(bool characterAdded)
{
    if (!isCurrentSession() || !m_listPending.expired())
        return;
    m_listReady = true;
    if (characterAdded)
        updateCharacterList();
}

bool CharacterLobbyScreen::canChoose() const
{
    auto* ui = getScreenManager()->getUIManager();
    return m_listReady && m_source->current() && m_selecting.expired() && !m_entering &&
           !m_startGameBtn->getTransition("t_click")->isPlaying() && !ui->backBlocked() && !ui->hasRenderedWidget();
}

void CharacterLobbyScreen::onClickStartGameButton(EventContext*)
{
    if (!canChoose())
        return;

    auto* session       = AppContext::get().gameSession();
    auto charactorList  = this->getChild<GLoader>("charactorList")->getComponent()->getChild("list")->as<GList>();
    int selectedIndex   = charactorList->getSelectedIndex();

    if (!session || selectedIndex < 0 || selectedIndex >= static_cast<int>(session->characters.size()))
    {
        MessageDialog::show("请先选择角色");
        return;
    }

    const auto characterId = session->characters[static_cast<size_t>(selectedIndex)].characterID;
    const std::weak_ptr<CallbackSource> weak = m_source;
    const auto attempt = std::make_shared<int>(0);
    m_selecting = attempt;
    // 等待确认和播放按钮动画时冻结列表，避免高亮移到另一个角色。
    getContent()->setTouchable(false);
    const bool started = AppContext::get().selectCharacter(characterId, [weak, attempt, characterId,
                                                                        identity = m_source->identity](std::string error) {
        const auto source = weak.lock();
        if (!source || source->identity != identity || source->lobby.m_selecting.lock() != attempt)
            return;
        auto& lobby = source->lobby;
        lobby.m_selecting.reset();
        if (!source->currentAccount())
            return;
        if (!error.empty())
        {
            if (source->current())
                MessageDialog::show(error);
            return;
        }

        // 选角确认会推进会话代次，动画只能使用确认后的身份。
        const auto selected = AppContext::get().gameSession()->party.identity();
        if (selected.generation <= identity.generation || !source->confirmed(selected, characterId))
        {
            AXLOGE("CharacterLobbyScreen: selected character mismatch, expected {}", characterId);
            MessageDialog::show("角色信息已变更，请重新登录", [weak, selected] {
                if (const auto failed = weak.lock(); failed && failed->currentAccount() &&
                    AppContext::get().gameSession()->party.identity() == selected)
                    AppContext::get().returnToLogin();
            });
            return;
        }
        source->identity = selected;
        auto* transition = lobby.m_startGameBtn->getTransition("t_click");
        transition->play([weak, selected, characterId]() {
            const auto confirmed = weak.lock();
            if (!confirmed || confirmed->identity != selected || !confirmed->confirmed(selected, characterId))
                return;
            confirmed->lobby.m_entering = true;
            AppContext::get().enterSelectedCharacter();
        });
    });
    if (!started && m_selecting.lock() == attempt)
    {
        m_selecting.reset();
        if (m_source->current())
            MessageDialog::show("暂时无法进入游戏，请稍后重试");
    }
}

void CharacterLobbyScreen::onClickCreatePlayerButton(EventContext* context)
{
    if (!canChoose())
    {
        return;
    }
    auto session = AppContext::get().gameSession();
    if (!session)
    {
        return;
    }
    auto characterCount    = session->characters.size();
    auto maxCharacterCount = session->serverConfig.maxCharacterCount;
    if (characterCount >= maxCharacterCount)
    {
        MessageDialog::show("已达到最大角色数量");
        return;
    }
    getScreenManager()->getUIManager()->open<CharacterCreationPanel>();
}

}  // namespace gameui
