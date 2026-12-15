#pragma once

#include "net/NetAgent.h"
#include "ui/core/Screen.h"

namespace gameui
{

class CharacterLobbyScreen : public Screen
{
public:
    std::vector<std::string> getPackages() const override { return {"UI/Screen_CharacterLobby"}; }

    GComponent* onCreateContent() override
    {
        return UIPackage::createObject("Screen_CharacterLobby", "CharacterLobbyScreen")->as<GComponent>();
    }

    void onEnter() override;
    void onExit() override;
    void onBack() override;
    void onUpdate(float dt) override;

    bool isCurrentSession() const;
    bool beginCreation();
    void finishCreation(bool characterAdded);

protected:
    void onDeactivate() override;

private:
    void requestCharacterList();
    void updateCharacterList();
    bool canChoose() const;
    void cancelSelection();

    void onClickStartGameButton(EventContext* context);

    void onClickCreatePlayerButton(EventContext* context);

    struct CallbackSource;
    net::NetAgent m_network;
    std::shared_ptr<CallbackSource> m_source;
    std::weak_ptr<const void> m_listPending;
    std::weak_ptr<const void> m_selecting;
    bool m_listReady = false;
    bool m_entering = false;

    GButton* m_startGameBtn = nullptr;
};

}  // namespace gameui
