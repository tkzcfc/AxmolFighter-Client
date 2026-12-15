#pragma once

#include "net/NetAgent.h"
#include "net/game_types.pb.h"
#include "ui/input/ArtifactLoadoutData.h"
#include "ui/party/PartyState.h"

#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace gameui
{
class ArtifactSave final : public net::NetAgent
{
public:
    using Slots = std::vector<mugen::sim::ArtifactSlotSetup>;
    using Completion = std::function<void(bool, std::string_view)>;
    enum class State { Ready, Saving, NotSent, Rejected, Unknown, Conflict };

    ArtifactSave() = default;
    void submit(Slots slots, Completion completion = {});
    std::optional<Slots> pending() const;
    std::optional<Slots> confirmed() const;
    Slots draft() const;
    void discardDraft();
    bool retryCache();
    bool saving() const;
    bool cacheDirty() const;
    State state() const;
    std::shared_ptr<void> observe(std::function<void()> observer);
    // 自动重连保留待核对的编辑，主动退出才清空角色数据。
    void suspendSession();
    void resetSession();
    void hydrateFromCharacter(const PB::Types::CharacterInfo& character);

private:
    struct Edit
    {
        Slots slots;
        Completion completion;
    };
    struct Session
    {
        PartySessionIdentity identity;
        State state = State::Ready;
        std::optional<Slots> confirmed;
        std::optional<Slots> draft;
        std::optional<Edit> sent;
        std::optional<Edit> queued;
        bool cacheDirty = false;
        bool completing = false;
        bool suspended = false;
    };

    void replaceSession(std::shared_ptr<Session> next);
    void sendQueued();
    void finish(State result, std::string_view error);
    void notify();
    using Observer = std::function<void()>;
    std::vector<std::weak_ptr<Observer>> m_observers;
    std::shared_ptr<Session> m_session = std::make_shared<Session>();
    std::uint64_t m_request = 0;
    std::shared_ptr<void> m_lifetime = std::make_shared<int>(0);
};
} // namespace gameui
