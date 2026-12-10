#pragma once

#include "mugen/sim/input/ClickRunMode.h"
#include "ui/widgets/common/Dialog.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace gameui
{
// 以打开时的角色身份编辑草稿；只有显式保存才改写该角色的持久化选项。
class ClickRunModePanel : public Dialog
{
public:
    explicit ClickRunModePanel(std::int64_t characterId);
    static std::weak_ptr<ClickRunModePanel> show();

protected:
    std::vector<std::string> getPackages() const override;
    GComponent* onCreateContent() override;
    void onCreate() override;
    void onShow() override;
    void doHideAnimation(std::function<void()> done) override;
    void onHide() override;
    void onStopAnimations() override;
    void onDestroy() override;

private:
    bool canAcceptInput() const;
    void setAcceptsInput(bool acceptsInput);
    void paintDraft();
    void setStatus(const std::string& text, bool error);
    void chooseMode(mugen::sim::ClickRunMode mode);
    void saveDraft();
    void discardAndClose();

    const std::int64_t m_characterId;
    std::optional<mugen::sim::ClickRunMode> m_draft;
    bool m_acceptsInput = false;
    GController* m_mode = nullptr;
    GButton* m_runChoice = nullptr;
    GButton* m_walkThenRunChoice = nullptr;
    GButton* m_saveButton = nullptr;
    GButton* m_cancelButton = nullptr;
    GButton* m_closeButton = nullptr;
    GTextField* m_statusText = nullptr;
};
}  // namespace gameui
