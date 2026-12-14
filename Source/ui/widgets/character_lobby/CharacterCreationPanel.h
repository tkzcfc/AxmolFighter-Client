#pragma once

#include "ui/widgets/common/Panel.h"
#include "mugen/conf/GameDef.h"

#include <vector>

namespace gameui
{

class CharacterCreationPanel : public Panel
{
public:
    CharacterCreationPanel() {}

    virtual ~CharacterCreationPanel() {}

protected:
    virtual std::vector<std::string> getPackages() const override
    {
        return {"UI/Screen_CharacterLobby"};
    }

    virtual GComponent* onCreatePanelContent() override
    {
        return UIPackage::createObject("Screen_CharacterLobby", "CharacterCreationPanel")->as<GComponent>();
    }

    virtual void onCreate() override;

    virtual void onDestroy() override;
    void onBack() override;

    void updateUI();

    void onClickCreateButton(EventContext* context);

    void onClickRoleTypeButton(EventContext* context, int32_t index);

private:
    bool canInteract() const;
    GComponent* m_roleTypeSelector = nullptr;
    std::vector<GButton*> m_roleTypeButtons;
    std::vector<mugen::CharacterClass> m_selectableClasses;

    int32_t m_curRoleTypeIndex = 0;
};

}  // namespace gameui
