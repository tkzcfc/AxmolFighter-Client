#pragma once

#include <cstdint>
#include <memory>

namespace gameui
{

enum class NavigationPriority : uint8_t
{
    Page,
    Entry,
    Return,
    SessionReset,
};

enum class NavigationStatus : uint8_t
{
    Empty,
    Pending,
    Committed,
    Rejected,
    Expired,
    Cancelled,
};

// 主线程共享操作结果。页面和管理器销毁后，持票人仍可查询终态。
class NavigationTicket
{
public:
    NavigationTicket() = default;
    uint64_t id() const { return m_result ? m_result->id : 0; }
    NavigationStatus status() const { return m_result ? m_result->status : NavigationStatus::Empty; }
    bool pending() const { return status() == NavigationStatus::Pending; }
    bool committed() const { return status() == NavigationStatus::Committed; }
    explicit operator bool() const { return pending() || committed(); }

    bool cancel() const
    {
        if (!pending() || m_result->committing)
            return false;
        finish(NavigationStatus::Cancelled);
        return true;
    }

private:
    friend class ScreenManager;
    struct Result
    {
        uint64_t id;
        NavigationStatus status;
        bool committing = false;
    };

    NavigationTicket(uint64_t id, NavigationStatus status) : m_result(std::make_shared<Result>(Result{id, status})) {}
    void finish(NavigationStatus status) const
    {
        if (pending())
            m_result->status = status;
    }

    std::shared_ptr<Result> m_result;
};

}  // namespace gameui
