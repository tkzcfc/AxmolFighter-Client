#pragma once

#include "PetTypes.h"

#include "net/game_types.pb.h"
#include "ui/progress/InventorySave.h"

#include <unordered_map>
#include <vector>

namespace gameui
{

// Dev/cheat local pet inventory: unlock-all, free level/star, active follow pet.
class PetLocalState
{
public:
    PetLocalState() = default;
    static PetLocalState& instance();

    void ensureUnlocked();
    void loadFromServer(const PB::Types::CharacterInfo& character);
    void persistToServer();
    void hydrateFromCharacter(const PB::Types::CharacterInfo& character);
    void resetSession();
    void suspendSession() { m_save.suspendSession(); }
    bool saving() const { return m_save.saving(); }
    bool resultUnknown() const { return m_save.resultUnknown(); }
    bool hasConflict() const { return m_save.hasConflict(); }
    std::string saveMessage() const { return m_save.saveMessage(); }
    void retryDraft() { m_save.retryDraft(); }
    void discardDraft() { m_save.discardDraft(); }
    std::shared_ptr<void> observe(std::function<void()> observer) { return m_save.observe(std::move(observer)); }

    std::vector<PetInstanceState> list() const;
    PetInstanceState* find(int32_t configId);
    const PetInstanceState* find(int32_t configId) const;

    int32_t activeId() const { return m_save.confirmedId(); }
    int32_t draftActiveId() const { return m_activeId; }
    void setActive(int32_t configId);

    void addLevel(int32_t configId, int32_t delta = 1);
    void addStar(int32_t configId, int32_t delta = 1);

    static constexpr int32_t kMaxLevel = 100;
    static constexpr int32_t kMaxStar  = 25;

private:
    InventorySave::Snapshot snapshot() const;
    void restore(const InventorySave::Snapshot& value);
    std::unordered_map<int32_t, PetInstanceState> m_byId;
    int32_t m_activeId = 0;
    bool m_seeded      = false;
    InventorySave m_save{InventorySave::Kind::Pets, [this](const auto& value) { restore(value); }};
};

}  // namespace gameui
