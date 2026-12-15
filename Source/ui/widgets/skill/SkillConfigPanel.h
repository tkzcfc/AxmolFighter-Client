#pragma once

#include <memory>

#include "ui/widgets/common/Panel.h"
#include "mugen/conf/GameDef.h"
#include "mugen/conf/tables/LoadoutTables.h"

#include <cstdint>
#include <vector>
#include <utility>

namespace gameui
{

class SkillConfigPanel : public Panel
{
public:
    SkillConfigPanel() = default;

protected:
    std::vector<std::string> getPackages() const override
    {
        return {"UI/Common_Base", "UI/Res_SkillIcons", "UI/Screen_Battle", "UI/Panel_Skill"};
    }

    GComponent* onCreatePanelContent() override
    {
        return UIPackage::createObject("Panel_Skill", "SkillConfigPanel")->as<GComponent>();
    }

    void onCreate() override;
    void onShow() override;
    void onBack() override;
    void onHide() override;
    void onDestroy() override;
    void onUpdate(float delta) override;

private:
    std::shared_ptr<void> m_saveObserver;

    void onClickClearSlot(EventContext* context);
    void onClickReset(EventContext* context);
    void onClickSlot(mugen::conf::HotbarSlotId slot);
    void onClickSkill(int32_t leafId);
    void onDropSlot(mugen::conf::HotbarSlotId slot, EventContext* context);
    void beginSkillDrag(int32_t leafId, GLoader* icon, EventContext* context);
    void finishSkillDrag();
    void cancelSkillDrag();

    GComponent* container() const;
    void rebuildSlots();
    void rebuildSkills();
    void refreshSlotHighlights();
    void refreshSkillHighlights();
    void bindSlotItem(GButton* item, mugen::conf::HotbarSlotId slot, const std::string& label, int32_t leafId,
                      bool selected);
    void bindSkillItem(GComponent* item, int32_t leafId, bool selected);
    std::string iconUrlForLeaf(int32_t leafId) const;
    void refreshSelectionText();
    void refreshSlotSaveState(bool force = false);

    GComponent* m_skillPad  = nullptr;
    GGraph* m_dropHighlight = nullptr;
    GList* m_skillList      = nullptr;
    GTextField* m_titleText = nullptr;
    GTextField* m_hintText  = nullptr;
    GTextField* m_selectionText = nullptr;
    GButton* m_btnClear     = nullptr;
    GButton* m_btnReset     = nullptr;

    mugen::conf::HotbarSlotId m_selectedSlot = mugen::conf::HotbarSlotId::None;
    int32_t m_selectedLeafId            = 0;
    int32_t m_draggedLeafId             = 0;
    bool m_dropAccepted                = false;
    bool m_dragContextValid            = false;
    ax::Size m_dragAgentSize;
    LoaderFillType m_dragAgentFill     = LoaderFillType::NONE;
    float m_dragAgentAlpha             = 1;
    bool m_dragAgentAutoSize           = false;
    bool m_hasSlotSaveSnapshot         = false;
    int64_t m_observedCharacterId      = 0;
    int32_t m_observedProfessionId     = 0;
    uint64_t m_observedSlotRevision    = 0;
    std::vector<std::pair<mugen::conf::HotbarSlotId, GButton*>> m_slots;
};

}  // namespace gameui
