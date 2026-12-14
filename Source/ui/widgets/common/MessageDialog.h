#pragma once

#include "Dialog.h"

namespace gameui
{

class MessageDialog : public Dialog
{
public:
    enum class BackPolicy { ExplicitChoice, Cancel };

    MessageDialog();

    virtual ~MessageDialog();

    void setMessage(std::string_view message,
                    std::function<void()> onConfirm = nullptr,
                    std::function<void()> onCancel  = nullptr,
                    BackPolicy backPolicy = BackPolicy::ExplicitChoice);

    // 外部撤销或替换询问时立即移除，不代替玩家选择。
    void dismiss();

public:
    static std::weak_ptr<MessageDialog> showGlobal(std::string_view message,
                                                   std::function<void()> onConfirm = nullptr,
                                                   std::function<void()> onCancel  = nullptr);

    static std::weak_ptr<MessageDialog> show(std::string_view message,
                                             std::function<void()> onConfirm = nullptr,
                                             std::function<void()> onCancel  = nullptr,
                                             BackPolicy backPolicy = BackPolicy::ExplicitChoice);

    static std::weak_ptr<MessageDialog> showNetErr(std::string_view error, std::function<void()> onRetry = nullptr);

protected:
    virtual std::vector<std::string> getPackages() const override { return {"UI/Common_Base"}; }

    const ComponentExport* requiredComponent() const override { return &kComponent; }
    GComponent* onCreateContent() override { return createCenteredComponent(kComponent.packageName, kComponent.itemName); }

    virtual void onCreate() override;
    void onBack() override;

    void onClickCancelButton(EventContext* context);

    void onClickConfirmButton(EventContext* context);

private:
    static constexpr ComponentExport kComponent{"Common_Base", "MessageDialog"};
    void choose(bool confirm);
    BackPolicy m_backPolicy = BackPolicy::ExplicitChoice;
    std::function<void()> m_onConfirm = nullptr;
    std::function<void()> m_onCancel  = nullptr;
};

}  // namespace gameui
