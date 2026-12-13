#pragma once

#include "ui/core/Screen.h"
#include "ui/core/Navigation.h"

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

    void requestCharacterList();
    void refreshCharacterList();

private:
    void updateCharacterList();

    void onClickStartGameButton(EventContext* context);

    void onClickCreatePlayerButton(EventContext* context);

    struct CallbackSource;
    std::shared_ptr<CallbackSource> m_source;
    NavigationTicket m_entry;
    bool m_selecting = false;

    GButton* m_startGameBtn = nullptr;
};

}  // namespace gameui
