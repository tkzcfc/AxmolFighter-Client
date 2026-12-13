#include "CharacterLobbyScreen.h"

#include "AppContext.h"
#include "GameScreen.h"
#include "TownScreen.h"
#include "mugen/avatar/render/Avatar.h"
#include "mugen/conf/CharacterClassRules.h"
#include "ui/battle/LocalRoleUtils.h"
#include "ui/progress/SessionFashionAppearance.h"
#include "ui/widgets/character_lobby/CharacterCreationPanel.h"
#include "ui/widgets/common/MessageDialog.h"
#include "core/audio/AudioManager.h"
#include "fairygui/GLoader3D.h"
#include <net/client_game.pb.h>

#include <optional>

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

    bool current() const
    {
        const auto& session = *AppContext::get().gameSession();
        auto* screens = lobby.getScreenManager();
        return screens->getCurrentScreen() == &lobby && !screens->isLeaving(lobby) &&
               session.account.playerID == playerId && session.party.identity() == identity;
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

void CharacterLobbyScreen::onExit()
{
    m_source.reset();
    m_startGameBtn->getTransition("t_click")->stop(false, false);
    if (m_entry)
        game::AudioManager::getInstance()->stopBGM();
}

void CharacterLobbyScreen::requestCharacterList()
{
    if (!m_source->current())
        return;
    const std::weak_ptr<CallbackSource> weak = m_source;
    PB::Game::FetchCharacterListReq req;
    call(req, [weak, identity = m_source->identity](const PB::Game::FetchCharacterListResp* resp, std::string_view error) {
        const auto source = weak.lock();
        if (!source || source->identity != identity || !source->current())
            return;
        if (!resp)
        {
            MessageDialog::showNetErr(error, [weak, identity]() {
                if (const auto retry = weak.lock(); retry && retry->identity == identity && retry->current())
                    retry->lobby.requestCharacterList();
            });
            return;
        }

        if (resp->code() != 0)
        {
            const std::string msg = resp->message().empty() ? "获取角色列表失败" : resp->message();
            MessageDialog::show(msg, [weak, identity]() {
                if (const auto failed = weak.lock(); failed && failed->identity == identity && failed->current())
                    ax::Director::getInstance()->end();
            });
            return;
        }

        AppContext::get().gameSession()->setCharacterListFromResp(*resp);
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

void CharacterLobbyScreen::refreshCharacterList()
{
    if (m_source->current())
        updateCharacterList();
}

void CharacterLobbyScreen::onClickStartGameButton(EventContext* context)
{
    if (!m_source->current() || m_selecting || m_startGameBtn->getTransition("t_click")->isPlaying())
    {
        return;
    }

    auto* session       = AppContext::get().gameSession();
    auto charactorList  = this->getChild<GLoader>("charactorList")->getComponent()->getChild("list")->as<GList>();
    int selectedIndex   = charactorList->getSelectedIndex();

    if (!session || selectedIndex < 0 || selectedIndex >= static_cast<int>(session->characters.size()))
    {
        MessageDialog::show("请先选择角色");
        return;
    }

    const auto characterId = session->characters[static_cast<size_t>(selectedIndex)].characterID;
    session->selectedCharacterID = characterId;

    PB::Game::SelectCharacterReq req;
    req.set_character_id(characterId);

    m_selecting = true;
    const std::weak_ptr<CallbackSource> weak = m_source;
    const auto requestId = call(req, [weak, characterId, identity = m_source->identity](
                                         const PB::Game::SelectCharacterResp* resp, std::string_view error) {
        const auto source = weak.lock();
        if (!source || source->identity != identity)
            return;
        auto& lobby = source->lobby;
        lobby.m_selecting = false;
        auto& current = *AppContext::get().gameSession();
        if (!source->current() || current.selectedCharacterID != characterId)
            return;
        if (!resp)
        {
            MessageDialog::showNetErr(error);
            return;
        }

        if (resp->code() != 0)
        {
            MessageDialog::show(resp->message().empty() ? "进入游戏失败" : resp->message());
            return;
        }

        if (!resp->has_character() || characterId <= 0 || resp->character().character_id() != characterId)
        {
            AXLOGE("CharacterLobbyScreen: selected character mismatch, expected {}", characterId);
            MessageDialog::show("进入游戏失败");
            return;
        }

        // 选角确认会推进会话代次，动画只能使用确认后的身份。
        current.setSelectedFromSelectResp(*resp);
        source->identity = current.party.identity();
        std::optional<NetBattleParams> rejoin;
        if (resp->has_rejoin())
        {
            NetBattleParams params;
            params.battleId = resp->rejoin().battle_id();
            params.roomId   = resp->rejoin().room_id();
            bool validClasses = true;
            // 职业仅用于预热，实际装配取自战斗开始推送。
            for (const int32_t classId : resp->rejoin().class_ids())
            {
                auto setup = resolveClassPlayerSetup(classId);
                if (!setup)
                {
                    AXLOGE("CharacterLobbyScreen: refusing rejoin with invalid class {}", classId);
                    validClasses = false;
                    break;
                }
                params.players.push_back(std::move(*setup));
            }
            if (validClasses)
                rejoin = params;
        }

        auto* transition = lobby.m_startGameBtn->getTransition("t_click");
        transition->play([weak, selected = source->identity, rejoin = std::move(rejoin)]() {
            const auto confirmed = weak.lock();
            if (!confirmed || confirmed->identity != selected || !confirmed->current())
                return;
            const auto& model = *AppContext::get().gameSession();
            if (!model.party.matches(selected) || model.selectedCharacterID != selected.characterId ||
                model.selectedCharacter.characterID != selected.characterId)
                return;
            auto& page = confirmed->lobby;
            if (rejoin)
                page.m_entry = page.getScreenManager()->switchFrom<GameScreen>(page, *rejoin);
            else
                page.m_entry = page.getScreenManager()->switchFrom<TownScreen>(page);
        });
    });
    if (!requestId)
        m_selecting = false;
}

void CharacterLobbyScreen::onClickCreatePlayerButton(EventContext* context)
{
    if (!m_source->current() || m_selecting || m_startGameBtn->getTransition("t_click")->isPlaying())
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
