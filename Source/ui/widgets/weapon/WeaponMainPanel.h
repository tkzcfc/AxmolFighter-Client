#pragma once

#include "ui/widgets/common/Panel.h"
#include "WeaponTypes.h"
#include "mugen/conf/tables/ArmamentTables.h"
#include "mugen/conf/tables/ArtifactTables.h"
#include "mugen/sim/WorldSetup.h"
#include "fairygui/GLoader.h"
#include "fairygui/GLoader3D.h"

#include <array>
#include <memory>
#include <vector>

namespace mugen
{
class MgSkeletonAnimation;
}

namespace gameui
{

// 武装主界面: icon list, armament Spine preview, free upgrade/star/grade,
// appearance, skill-video popup, form (Avatar) popup, plus the two-slot
// artifact active slots. ArtifactSave owns the draft across panel lifetimes.
class WeaponMainPanel : public Panel
{
public:
    WeaponMainPanel() = default;

protected:
    std::vector<std::string> getPackages() const override
    {
        return {"UI/Common_Base", "UI/Res_WeaponIcons", "UI/Res_WeaponSkillIcons", "UI/Panel_Weapon"};
    }

    GComponent* onCreatePanelContent() override
    {
        return UIPackage::createObject("Panel_Weapon", "WeaponMainPanel")->as<GComponent>();
    }

    void onCreate() override;
    void onShow() override;
    void onBack() override;
    void onHide() override;
    void onDestroy() override;

private:
    void onClickItem(int32_t armamentId);
    void onClickAppearance(EventContext* context);
    void onClickSkill(EventContext* context);
    void onClickLevelUp(EventContext* context);
    void onClickStarUp(EventContext* context);
    void onClickGradeUp(EventContext* context);
    void onClickSkillPreview(EventContext* context);
    void onClickFormPreview(EventContext* context);
    void onClickArtifactSlot(int32_t slotIndex);

    GComponent* container() const;
    void bindArtifactSlots();
    enum class DraftAction { Leave, DiscardWeapon, DiscardArtifact };
    void confirmDraftAction(DraftAction action);
    void refreshArtifactSlots();
    void rebuildList();
    void refreshDetail();
    void refreshSelectionHighlights();
    void refreshSpinePreview();
    void bindItem(GComponent* item, int32_t armamentId, bool selected, int32_t occupation);
    void tryAssignFromRow(int32_t armamentId, int32_t rowOccupation);
    void requestSave();
    int32_t occupation() const;
    const mugen::conf::ArmamentConfig* findConfig(int32_t armamentId) const;
    const mugen::conf::ArmamentConfig* findConfigFor(int32_t armamentId, int32_t occupation) const;
    const mugen::conf::ArtifactConfig* findArtifactStarRow(int32_t armamentId, int32_t occupation,
                                                           int32_t star) const;

    GList* m_itemList            = nullptr;
    GTextField* m_titleText      = nullptr;
    GTextField* m_detailText     = nullptr;
    GLoader3D* m_previewSpine    = nullptr;
    GButton* m_btnAppearance     = nullptr;
    GButton* m_btnSkill          = nullptr;
    GButton* m_btnLevel          = nullptr;
    GButton* m_btnStar           = nullptr;
    GButton* m_btnGrade          = nullptr;
    GButton* m_btnSkillPreview   = nullptr;
    GButton* m_btnFormPreview    = nullptr;
    GButton* m_retryWeapon = nullptr;
    GButton* m_discardWeapon = nullptr;
    std::shared_ptr<void> m_weaponObserver;
    uint64_t m_weaponRevision = 0;

    // 神器活动槽按钮与槽内 icon loader（下标 0 = 槽位 1）；发布包缺节点时保持为空。
    std::array<GButton*, 2> m_artifactSlots{};
    std::array<GLoader*, 2> m_artifactIcons{};
    // 仅镜像保存对象的当前预览，编辑时保留空槽下标。
    std::array<mugen::sim::ArtifactSlotSetup, 2> m_artifactDraft{};
    std::shared_ptr<void> m_artifactObserver;
    uint64_t m_artifactRevision = 0;
    bool m_replacedEdit = false;
    GTextField* m_artifactStatus = nullptr;
    GButton* m_retryArtifact = nullptr;
    GButton* m_discardArtifact = nullptr;
    GButton* m_retryCache = nullptr;
    // 当前处于指派模式的槽位下标；-1 表示未指派。
    int32_t m_assignSlot = -1;

    int32_t m_selectedId      = 0;
    int32_t m_previewSpineId  = 0;
    std::vector<int32_t> m_listIds;
    // 列表行自身的职业（指派列表含其他职业行），与 m_listIds 同序。
    std::vector<int32_t> m_listOccupations;
};

}  // namespace gameui
