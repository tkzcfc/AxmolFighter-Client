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
// 声音开关直接读写音频管理器；移动方式以打开时的角色身份编辑，显式保存后生效。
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
    void paintAudio();
    void toggleBGM();
    void toggleSFX();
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
    GButton* m_bgmButton = nullptr;
    GButton* m_sfxButton = nullptr;
    GTextField* m_bgmStatusText = nullptr;
    GTextField* m_sfxStatusText = nullptr;
    GButton* m_saveButton = nullptr;
    GButton* m_cancelButton = nullptr;
    GButton* m_closeButton = nullptr;
    GTextField* m_statusText = nullptr;
};
}  // namespace gameui
