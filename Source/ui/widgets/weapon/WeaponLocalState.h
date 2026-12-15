#pragma once

#include "WeaponTypes.h"

#include "net/game_types.pb.h"

#include "ui/progress/InventorySave.h"

namespace gameui
{

// Dev/cheat local inventory for 武装: unlock-all, free level/star/grade/skin/skill.
class WeaponLocalState
{
public:
    WeaponLocalState() = default;
    static WeaponLocalState& instance();

    // Ensure every ArmamentConfig row for occupation is unlocked at defaults.
    void ensureUnlockedForOccupation(int32_t occupation);
    void loadFromServer(int32_t occupation, const PB::Types::CharacterInfo& character);
    std::vector<WeaponInstanceState> snapshotAll() const;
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

    std::vector<WeaponInstanceState> listForOccupation(int32_t occupation) const;
    WeaponInstanceState* find(int32_t configId);
    const WeaponInstanceState* find(int32_t configId) const;

    int32_t appearanceId() const { return m_save.confirmedId(); }
    int32_t draftAppearanceId() const { return m_appearanceId; }
    void setAppearance(int32_t configId);

    void setSkill(int32_t configId, int32_t skillId);
    void addLevel(int32_t configId, int32_t delta = 1);
    void addStar(int32_t configId, int32_t delta = 1);
    void addGrade(int32_t configId, int32_t delta = 1);
    void setSkin(int32_t configId, int32_t skinId);

    static constexpr int32_t kMaxLevel = 100;
    static constexpr int32_t kMaxStar  = 25;
    static constexpr int32_t kMaxGrade = 10;

private:
    InventorySave::Snapshot snapshot() const;
    void restore(const InventorySave::Snapshot& value);
    std::unordered_map<int32_t, WeaponInstanceState> m_byId;
    int32_t m_appearanceId = 0;
    int32_t m_seededOccupation = -1;
    InventorySave m_save{InventorySave::Kind::Armaments, [this](const auto& value) { restore(value); }};
};

}  // namespace gameui
