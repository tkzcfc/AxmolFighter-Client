#pragma once

#include "ui/widgets/common/Panel.h"
#include "WeaponTypes.h"
#include "mugen/conf/tables/ArmamentTables.h"
#include "mugen/conf/tables/ArtifactTables.h"
#include "mugen/sim/WorldSetup.h"
#include "fairygui/GLoader.h"
#include "fairygui/GLoader3D.h"

#include <array>
#include <string_view>
#include <vector>

namespace mugen
{
class MgSkeletonAnimation;
}

namespace gameui
{

// 武装主界面: icon list, armament Spine preview, free upgrade/star/grade,
// appearance, skill-video popup, form (Avatar) popup, plus the two-slot
// artifact active slots (assign from authored star rows, save only via
// FeatureProgressSync ack).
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
    void onDestroy() override;

private:
    void onClickBack(EventContext* context);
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
    void hydrateArtifactDraft();
    void refreshArtifactSlots();
    void rebuildList();
    void refreshDetail();
    void refreshSelectionHighlights();
    void refreshSpinePreview();
    void bindItem(GComponent* item, int32_t armamentId, bool selected, int32_t occupation);
    void tryAssignFromRow(int32_t armamentId, int32_t rowOccupation);
    void requestSave();
    void onArtifactSyncCompleted(bool success, std::string_view error,
                                 const std::vector<mugen::sim::ArtifactSlotSetup>& confirmed);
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

    // 神器活动槽按钮与槽内 icon loader（下标 0 = 槽位 1）；发布包缺节点时保持为空。
    std::array<GButton*, 2> m_artifactSlots{};
    std::array<GLoader*, 2> m_artifactIcons{};
    // 神器槽位工作集（下标 0 = 槽位 1）：本地草稿，仅在同步成功后按发送向量回写，不读存储。
    std::array<mugen::sim::ArtifactSlotSetup, 2> m_artifactDraft{};
    // 当前处于指派模式的槽位下标；-1 表示未指派。
    int32_t m_assignSlot = -1;
    // 神器槽位同步等待中；置位期间禁用槽位按钮。
    bool m_artifactSyncInFlight = false;

    int32_t m_selectedId      = 0;
    int32_t m_previewSpineId  = 0;
    std::vector<int32_t> m_listIds;
    // 列表行自身的职业（指派列表含其他职业行），与 m_listIds 同序。
    std::vector<int32_t> m_listOccupations;
};

}  // namespace gameui
