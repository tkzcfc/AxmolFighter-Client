#include "CharacterLobbyScreen.h"

#include "AppContext.h"
#include "GameScreen.h"
#include "TownScreen.h"
#include "mugen/avatar/render/Avatar.h"
#include "mugen/conf/CharacterClassRules.h"
#include "ui/progress/SessionFashionAppearance.h"
#include "ui/widgets/character_lobby/CharacterCreationPanel.h"
#include "ui/widgets/common/MessageDialog.h"
#include "core/audio/AudioManager.h"
#include "fairygui/GLoader3D.h"
#include <net/client_game.pb.h>

#include <optional>

namespace gameui
{

void CharacterLobbyScreen::onEnter()
{
    auto startGameBtn    = this->getChild<GButton>("startGameBtn");
    auto createPlayerBtn = this->getChild<GButton>("createPlayerBtn");

    m_startGameBtn = startGameBtn;

    this->addClickListener(startGameBtn, AX_CALLBACK_1(CharacterLobbyScreen::onClickStartGameButton, this));
    this->addClickListener(createPlayerBtn, AX_CALLBACK_1(CharacterLobbyScreen::onClickCreatePlayerButton, this));

    requestCharacterList();
}

void CharacterLobbyScreen::requestCharacterList()
{
    PB::Game::FetchCharacterListReq req;
    this->call(req, [this](const PB::Game::FetchCharacterListResp* resp, std::string_view error) {
        if (!resp)
        {
            MessageDialog::showNetErr(error, [this]() { requestCharacterList(); });
            return;
        }

        if (resp->code() != 0)
        {
            const std::string msg = resp->message().empty() ? "获取角色列表失败" : resp->message();
            MessageDialog::show(msg, []() { ax::Director::getInstance()->end(); });
            return;
        }

        if (auto* session = AppContext::get().gameSession())
        {
            session->setCharacterListFromResp(*resp);
            m_selectedCharacterID = session->selectedCharacterID;
        }

        updateCharacterList();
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
    updateCharacterList();
}

void CharacterLobbyScreen::onClickStartGameButton(EventContext* context)
{
    if (m_isWillEnterGame)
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

    m_selectedCharacterID        = session->characters[static_cast<size_t>(selectedIndex)].characterID;
    session->selectedCharacterID = m_selectedCharacterID;

    PB::Game::SelectCharacterReq req;
    req.set_character_id(m_selectedCharacterID);

    this->call(req, [this](const PB::Game::SelectCharacterResp* resp, std::string_view error) {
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

        if (auto* session = AppContext::get().gameSession())
        {
            session->setSelectedFromSelectResp(*resp);
        }

        // 账号仍在进行中的联网战斗里（关闭客户端 / 断线后重新登录）：game 服已把本会话接回战斗，
        // 不进城镇，直接进入战斗界面，由 BattleReadyReq 触发开始参数 + 快照同步。
        std::optional<NetBattleParams> rejoin;
        if (resp->has_rejoin())
        {
            NetBattleParams params;
            params.battleId = resp->rejoin().battle_id();
            params.roomId   = resp->rejoin().room_id();
            bool validClasses = true;
            for (const int32_t classId : resp->rejoin().class_ids())
            {
                const auto cls = mugen::character_class::fromId(classId);
                if (!cls)
                {
                    AXLOGE("CharacterLobbyScreen: refusing rejoin with invalid class {}", classId);
                    validClasses = false;
                    break;
                }
                const auto roleId = mugen::character_class::defaultRoleId(*cls);
                if (!roleId)
                {
                    AXLOGE("CharacterLobbyScreen: refusing rejoin class without default role");
                    validClasses = false;
                    break;
                }
                params.roleIds.push_back(*roleId);
            }
            if (validClasses)
                rejoin = params;
        }

        m_isWillEnterGame = true;
        m_startGameBtn->getTransition("t_click")->play([this, rejoin]() {
            game::AudioManager::getInstance()->stopBGM();
            if (rejoin)
                getScreenManager()->switchScreen<GameScreen>(*rejoin);
            else
                getScreenManager()->switchScreen<TownScreen>();
        });
    });
}

void CharacterLobbyScreen::onClickCreatePlayerButton(EventContext* context)
{
    if (m_isWillEnterGame)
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
