#pragma once

#include "net/NetAgent.h"
#include "ui/widgets/common/Panel.h"
#include "mugen/conf/GameDef.h"

namespace gameui
{

struct PartySessionIdentity;

class CharacterCreationChooseClouthPanel : public Panel
{
public:
    CharacterCreationChooseClouthPanel(mugen::CharacterClass curClass) : m_curClass(curClass) {}

    virtual ~CharacterCreationChooseClouthPanel() {}

protected:
    virtual std::vector<std::string> getPackages() const override { return {"UI/Screen_CharacterLobby"}; }

    virtual GComponent* onCreatePanelContent() override
    {
        return UIPackage::createObject("Screen_CharacterLobby", "CharacterCreationChooseClouthPanel")->as<GComponent>();
    }

    virtual void onCreate() override;

    virtual void onShow() override;

    virtual void onDestroy() override;
    void onDeactivate() override;
    void onBack() override;

    void updateUI();

    void doSpecialEffect(EventContext*);

    void adjustListItem(GList* list, int32_t curIndex);

    void onClickCreateButton(EventContext* context);

    bool canSelectFashion() const;

private:
    bool canSubmit() const;
    void setCreating(bool creating);
    void showUnknownResult();
    net::NetAgent m_network;
    std::shared_ptr<const PartySessionIdentity> m_createPending;
    GButton* m_createButton = nullptr;
    std::string m_createTitle;

    GList* m_choiceHairList          = nullptr;
    GList* m_choiceClothingList      = nullptr;
    GTextInput* m_inputTextName      = nullptr;
    mugen::CharacterClass m_curClass = mugen::CharacterClass::kUnknown;

    bool m_choiceHairListScrollEnd     = true;
    bool m_choiceClothingListScrollEnd = true;

    int32_t m_curHairIndex     = -1;
    int32_t m_curClothingIndex = -1;

    int32_t m_showHairIndex     = -1;
    int32_t m_showClothingIndex = -1;
};

}  // namespace gameui
