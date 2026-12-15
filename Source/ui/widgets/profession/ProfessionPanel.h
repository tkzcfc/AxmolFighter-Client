#pragma once

#include <memory>

#include "ui/widgets/common/Panel.h"

#include <array>
#include <cstdint>

namespace gameui
{

// 城镇内查看并切换角色进阶职业。
class ProfessionPanel : public Panel
{
public:
    ProfessionPanel() = default;

protected:
    std::vector<std::string> getPackages() const override
    {
        return {"UI/Common_Base", "UI/Res_SkillIcons", "UI/Panel_Profession"};
    }

    GComponent* onCreatePanelContent() override;
    void onCreate() override;
    void onShow() override;
    void onBack() override;
    void onHide() override;
    void onUpdate(float delta) override;
    void onDestroy() override;

private:
    std::shared_ptr<void> m_saveObserver;

    void bindCard(size_t index, const char* objectName);
    void refreshProfessionChoices();
    void refreshCard(size_t index);
    void refreshCurrentProfession();
    void layoutForScreen();
    void onClickCard(size_t index);
    void onClickConfirm(EventContext* context);
    int32_t currentProfessionId() const;

    GComponent* m_container = nullptr;
    std::array<GButton*, 2> m_choiceButtons{};
    std::array<int32_t, 2> m_professionIds{};
    GTextField* m_currentText = nullptr;
    GTextField* m_feedbackText = nullptr;
    GButton* m_confirmButton = nullptr;
    int32_t m_selectedProfessionId = 0;
    float m_layoutWidth = -1.0f;
    float m_layoutHeight = -1.0f;
};

}  // namespace gameui
