#pragma once

#include "net/NetAgent.h"
#include "ui/party/PartyState.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace gameui
{
class InventorySave final : private net::NetAgent
{
public:
    enum class Kind { Armaments, Pets };
    struct Row
    {
        int32_t level, star;
        int32_t grade = 0, skinId = 0, skillId = 0;
        bool operator==(const Row&) const = default;
    };
    struct Snapshot
    {
        int32_t selected = 0;
        std::map<int32_t, Row> rows;
        bool operator==(const Snapshot&) const = default;
    };
    using Restore = std::function<void(const Snapshot&)>;
    InventorySave(Kind kind, Restore restore) : m_kind(kind), m_restore(std::move(restore)) {}
    bool beginSelection(int64_t characterId, int32_t occupation);
    void hydrate(Snapshot loaded, Snapshot defaults);
    void load(Snapshot loaded);
    void submit(Snapshot draft);
    void retryDraft();
    void discardDraft();
    void suspendSession();
    void resetSession();
    bool saving() const { return m_sent.has_value(); }
    bool resultUnknown() const { return m_result == Result::Unknown; }
    bool hasConflict() const { return m_result == Result::Conflict; }
    int32_t confirmedId() const { return m_confirmed.selected; }
    std::string saveMessage() const;
    std::shared_ptr<void> observe(std::function<void()> observer);

private:
    enum class Result { Ready, NotSent, Rejected, Unknown, Conflict };
    void send();
    void finish(Result result);
    void notify();
    Kind m_kind;
    Restore m_restore;
    PartySessionIdentity m_identity{};
    int32_t m_occupation = 0;
    uint64_t m_operation = 0;
    bool m_suspended = false;
    Result m_result = Result::Ready;
    Snapshot m_confirmed;
    std::optional<Snapshot> m_sent;
    std::optional<Snapshot> m_draft; // 在途时也是唯一的最新待发值。
    std::vector<std::weak_ptr<std::function<void()>>> m_observers;
    std::shared_ptr<void> m_lifetime = std::make_shared<int>(0);
};
}  // namespace gameui
