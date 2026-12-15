#pragma once

#include "mugen/conf/GameDef.h"
#include "net/NetAgent.h"
#include "net/game_types.pb.h"
#include "ui/party/PartyState.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace gameui
{
class FashionSave final : public net::NetAgent
{
public:
    using Outfit = std::unordered_map<mugen::FashionPosition, int32_t>;

    void submit(Outfit outfit);
    Outfit draft() const;
    Outfit confirmed() const;
    void discardDraft();
    bool saving() const;
    bool resultUnknown() const;
    bool hasConflict() const;
    std::string saveMessage() const;
    std::shared_ptr<void> observe(std::function<void()> observer);
    void resetSession();
    void suspendSession();
    void hydrateFromCharacter(const PB::Types::CharacterInfo& character);

private:
    enum class State { Ready, Saving, Invalid, NotSent, Rejected, Unknown, Conflict };
    using Observer = std::function<void()>;
    void notify(bool wornChanged = false);

    PartySessionIdentity m_identity{};
    Outfit m_confirmed;
    std::optional<Outfit> m_draft;
    State m_state = State::Ready;
    bool m_suspended = false;
    uint64_t m_request = 0;
    uint64_t m_revision = 0;
    std::vector<std::weak_ptr<Observer>> m_observers;
    std::shared_ptr<void> m_lifetime = std::make_shared<int>(0);
};
}  // namespace gameui
