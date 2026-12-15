#pragma once

#include "model/CharacterModel.h"
#include "net/NetAgent.h"
#include "ui/party/PartyState.h"
#include "ui/widgets/skill/SkillTypes.h"

#include <optional>
#include <vector>

namespace gameui
{
class SkillLocalState;

class SkillSave final : private net::NetAgent
{
public:
    enum class Kind { Slots, Profession, Upgrade };
    struct Retry
    {
        Kind kind;
        int32_t target;
        int32_t leaf;
        int32_t expected;
        uint64_t operation;
        bool operator==(const Retry&) const = default;
    };

    using Completion = std::function<void(bool, const std::string&)>;
    explicit SkillSave(SkillLocalState& owner) : m_owner(owner) {}
    ~SkillSave();
    void suspendSession();
    void resetSession();
    void loaded(bool hydrate, bool emptySlots);
    bool hydrated(PartySessionIdentity identity) const { return m_hydrated == identity; }
    bool saving() const { return m_state == State::Saving; }
    bool resultUnknown() const { return m_state == State::Unknown; }
    bool hasConflict() const { return m_state == State::Conflict || m_state == State::NotSent; }
    const std::string& message() const { return m_message; }
    const SkillSlotSaveState& slotState() const { return m_slotState; }
    const std::vector<game::model::SkillSlotModel>& confirmedSlots() const { return m_confirmed; }
    int32_t pendingLeaf() const { return saving() ? m_action.leaf : 0; }
    bool canEditSlots() const;
    std::string blockedReason() const;
    void saveSlots();
    void changeProfession(int32_t target, Completion completion);
    void upgradeLeaf(int32_t leaf, Completion completion);
    void discardDraft();
    // 权威职业或等级变化后，原操作仍可确认放弃。
    std::optional<Retry> conflictAction() const;
    std::optional<Retry> retryAction() const;
    void retryDraft();
    std::shared_ptr<void> observe(std::function<void()> observer);

private:
    using Slots = std::vector<game::model::SkillSlotModel>;
    using Observer = std::function<void()>;
    enum class State { Ready, Saving, NotSent, Rejected, Unknown, Conflict };
    struct Action
    {
        Kind kind = Kind::Slots;
        int32_t profession = 0;
        int32_t target = 0;
        int32_t leaf = 0;
        int32_t expected = 0;
        Slots sent;
    };
    bool current() const;
    void reconcile(bool emptySlots);
    void restoreSlots();
    void setState(State state, std::string message);
    void notify();
    void complete(bool success, std::string reason);
    void finish(State state, std::string reason);
    template<class Response, class Request, class Confirm>
    void send(const Request& request, Confirm confirm);

    SkillLocalState& m_owner;
    PartySessionIdentity m_identity;
    PartySessionIdentity m_hydrated;
    uint64_t m_operation = 0;
    // 草稿编辑使旧确认失效，但不能使在途请求失效。换角时也不重置。
    uint64_t m_retryRevision = 0;
    bool m_suspended = false;
    bool m_cancelling = false;
    State m_state = State::Ready;
    Action m_action;
    Completion m_completion;
    Slots m_confirmed;
    std::optional<Slots> m_draft;
    SkillSlotSaveState m_slotState;
    std::string m_message;
    std::vector<std::weak_ptr<Observer>> m_observers;
    std::shared_ptr<void> m_lifetime = std::make_shared<int>(0);
};
}  // namespace gameui
