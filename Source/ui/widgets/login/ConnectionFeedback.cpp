#include "ConnectionFeedback.h"

#include "AppContext.h"
#include "ui/widgets/common/MessageDialog.h"

#include <limits>
#include <utility>

namespace gameui
{

ConnectionFeedback::~ConnectionFeedback()
{
    hide();
}

void ConnectionFeedback::showProgress(const std::string& text)
{
    auto* ui = AppContext::exists() ? AppContext::get().uiManager() : nullptr;
    auto* root = GRoot::getInstance();
    if (auto* mask = m_mask.ptr(); ui && root && mask && mask->getParent() == root)
    {
        // 倒计时可逐帧传入，同一秒内不重复刷新文字。
        if (mask->getText() != text)
            mask->setText(text);
        return;
    }

    hide();
    if (!ui || !root)
        return;

    // 缺少导出时直接创建会断言。遮罩挂上后才拦截返回，避免留下不可见的输入锁。
    auto* package = UIPackage::getByName("Common_Base");
    auto* item = package ? package->getItemByName("ConnectMaskLayer") : nullptr;
    auto* mask = item && item->type == PackageItemType::COMPONENT
                     ? dynamic_cast<GButton*>(UIPackage::createObject("Common_Base", "ConnectMaskLayer"))
                     : nullptr;
    if (!mask || !dynamic_cast<GTextField*>(mask->getChild("title")))
    {
        AXLOGE("ConnectionFeedback: missing or invalid Common_Base/ConnectMaskLayer");
        return;
    }

    mask->setSize(root->getWidth(), root->getHeight());
    mask->addRelation(root, RelationType::Size);
    mask->setSortingOrder(std::numeric_limits<int>::max());
    mask->setOpaque(true);
    mask->setText(text);
    root->addChild(mask);
    m_mask = mask;
    m_blockedBack = !ui->backBlocked();
    ui->setBackBlocked(true);
}

void ConnectionFeedback::showRetryCountdown(int seconds)
{
    showProgress(std::to_string(seconds) + " 秒后重试连接");
}

std::function<void()> ConnectionFeedback::choice(std::function<void()> action)
{
    return [this, action = std::move(action)] {
        // 玩家已选择，弹窗自行播放退场动画。回调可能立即换提示或销毁上下文。
        m_prompt.reset();
        if (action)
            action();
    };
}

void ConnectionFeedback::showRetry(std::function<void()> retry, std::function<void()> login)
{
    hide();
    m_prompt = MessageDialog::showGlobal("网络连接失败，是否重试？", choice(std::move(retry)), choice(std::move(login)));
    if (auto dialog = m_prompt.lock())
    {
        dialog->getRoot()->setOpaque(true);
        dialog->getChild<GButton>("confirmButton")->setTitle("重试");
        dialog->getChild<GButton>("cancelButton")->setTitle("返回登录");
    }
}

void ConnectionFeedback::showNotice(const std::string& text, std::function<void()> acknowledge)
{
    hide();
    m_prompt = MessageDialog::showGlobal(text, choice(std::move(acknowledge)));
    if (auto dialog = m_prompt.lock())
    {
        dialog->getRoot()->setOpaque(true);
        dialog->getChild<GButton>("confirmButtonCenter")->setTitle("返回登录");
    }
}

void ConnectionFeedback::hide()
{
    if (auto dialog = m_prompt.lock())
        dialog->dismiss();
    m_prompt.reset();

    if (auto* mask = m_mask.ptr())
        mask->removeFromParent();
    m_mask = nullptr;
    if (m_blockedBack && AppContext::exists())
    {
        if (auto* ui = AppContext::get().uiManager())
            ui->setBackBlocked(false);
    }
    m_blockedBack = false;
}

}  // namespace gameui
