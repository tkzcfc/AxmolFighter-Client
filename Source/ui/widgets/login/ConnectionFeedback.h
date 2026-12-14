#pragma once

#include "fairygui/utils/WeakPtr.h"

#include <functional>
#include <memory>
#include <string>

namespace gameui
{

class MessageDialog;

class ConnectionFeedback final
{
public:
    ConnectionFeedback() = default;
    ~ConnectionFeedback();
    ConnectionFeedback(const ConnectionFeedback&) = delete;
    ConnectionFeedback& operator=(const ConnectionFeedback&) = delete;

    void showProgress(const std::string& text);
    void showRetryCountdown(int seconds);
    void showRetry(std::function<void()> retry, std::function<void()> login);
    void showNotice(const std::string& text, std::function<void()> acknowledge);
    void hide();

private:
    std::function<void()> choice(std::function<void()> action);

    fairygui::WeakPtr m_mask;
    bool m_blockedBack = false;
    std::weak_ptr<MessageDialog> m_prompt;
};

}  // namespace gameui
