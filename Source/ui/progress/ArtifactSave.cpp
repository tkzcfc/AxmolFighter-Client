#include "ArtifactSave.h"

#include "AppContext.h"
#include "model/GameSessionModel.h"
#include "net/client_game.pb.h"
#include "ui/input/ArtifactLoadoutStore.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/sim/input/ArtifactLoadoutRules.h"

#include <string>
#include <utility>

namespace gameui
{
namespace
{
constexpr std::string_view changed = "selected character changed";
constexpr std::string_view superseded = "superseded by a newer artifact slot request";

bool current(PartySessionIdentity identity)
{
    auto* session = AppContext::get().gameSession();
    return session && identity.characterId > 0 && session->selectedCharacterID == identity.characterId &&
           session->selectedCharacter.characterID == identity.characterId && session->party.matches(identity);
}

// 形状解码不具备角色上下文；发送及接纳确认时统一校验当前职业的基础职业。
bool eligible(const ArtifactSave::Slots& slots, int32_t classId, int32_t professionId, std::string& error)
{
    const auto creationClass = mugen::character_class::fromId(classId).value_or(mugen::CharacterClass::kUnknown);
    return mugen::sim::artifact::rules::validateSlots(creationClass, mugen::conf::ProfessionId{professionId}, slots,
                                                   error);
}

bool eligibleForSelected(const ArtifactSave::Slots& slots, std::string& error)
{
    const auto& selected = AppContext::get().gameSession()->selectedCharacter;
    return eligible(slots, selected.classID, selected.professionId, error);
}

std::optional<ArtifactSave::Slots> compactSlots(
    const google::protobuf::RepeatedPtrField<PB::Types::ArtifactSlotInfo>& infos)
{
    ArtifactSave::Slots slots(2);
    bool seen[2]{};
    for (const auto& info : infos)
    {
        if (info.slot() != 1 && info.slot() != 2)
            return std::nullopt;
        const auto index = static_cast<size_t>(info.slot() - 1);
        if (std::exchange(seen[index], true))
            return std::nullopt;
        slots[index] = {info.armament_id(), info.occupation(), info.star()};
    }
    std::string error;
    if (!encodeArtifactSlots(slots, error))
        return std::nullopt;
    // 只有第二槽占用时，首槽占位必须保留，否则缓存会把它移到第一槽。
    while (!slots.empty() && slots.back().armamentId == 0)
        slots.pop_back();
    return slots;
}

bool sameSlots(const ArtifactSave::Slots& a, const ArtifactSave::Slots& b)
{
    // 协议省略的尾部空槽与显式全零槽等价。
    const mugen::sim::ArtifactSlotSetup empty{};
    for (size_t i = 0; i < a.size() || i < b.size(); ++i)
    {
        const auto& left = i < a.size() ? a[i] : empty;
        const auto& right = i < b.size() ? b[i] : empty;
        if (left.armamentId != right.armamentId || left.occupation != right.occupation || left.star != right.star)
            return false;
    }
    return true;
}
}  // namespace

std::optional<ArtifactSave::Slots> ArtifactSave::pending() const
{
    if (m_session->queued)
        return m_session->queued->slots;
    if (m_session->sent)
        return m_session->sent->slots;
    return std::nullopt;
}

std::optional<ArtifactSave::Slots> ArtifactSave::confirmed() const { return m_session->confirmed; }
ArtifactSave::Slots ArtifactSave::draft() const
{
    if (m_session->draft)
        return *m_session->draft;
    return m_session->confirmed.value_or(Slots{});
}
bool ArtifactSave::saving() const { return m_session->sent.has_value() || m_session->queued.has_value(); }
bool ArtifactSave::cacheDirty() const { return m_session->cacheDirty; }
ArtifactSave::State ArtifactSave::state() const { return m_session->state; }

std::shared_ptr<void> ArtifactSave::observe(Observer observer)
{
    auto token = std::make_shared<Observer>(std::move(observer));
    std::erase_if(m_observers, [](const auto& item) { return item.expired(); });
    m_observers.emplace_back(token);
    return token;
}

void ArtifactSave::notify()
{
    const std::weak_ptr alive = m_lifetime;
    const auto session = m_session;
    const auto snapshot = m_observers;
    for (const auto& item : snapshot)
    {
        if (alive.expired() || session != m_session)
            return;
        if (auto observer = item.lock())
        {
            // 回调内释放自己的凭证后，嵌套通知也应立即跳过该观察者。
            auto callback = *observer;
            observer.reset();
            callback();
        }
    }
}

void ArtifactSave::replaceSession(std::shared_ptr<Session> next)
{
    const std::weak_ptr alive = m_lifetime;
    auto old = std::exchange(m_session, next);
    // 回调内换代时，旧队列由外层完成路径结清，避免回调嵌套进入刚重置的会话。
    if (!old->completing && old->queued && old->queued->completion)
        old->queued->completion(false, changed);
    if (!alive.expired() && old->sent && old->sent->completion)
        old->sent->completion(false, changed);
    if (!alive.expired() && next == m_session)
        notify();
}

void ArtifactSave::suspendSession()
{
    if (m_session->suspended || m_session->identity.characterId <= 0)
        return;

    // 断线通知与清理队伍身份的顺序不固定，草稿归属必须取自旧请求所在的会话。
    // draft 始终是最新编辑，包含排队替换和显式清空两种情况。
    auto next = std::make_shared<Session>();
    next->suspended = true;
    next->identity = m_session->identity;
    next->draft = m_session->draft;
    if (next->draft)
        next->state = State::Unknown;
    replaceSession(std::move(next));
}

void ArtifactSave::resetSession()
{
    replaceSession(std::make_shared<Session>());
}

void ArtifactSave::hydrateFromCharacter(const PB::Types::CharacterInfo& character)
{
    auto* game = AppContext::get().gameSession();
    if (!game)
        return;
    const auto identity = game->party.identity();
    if (!current(identity) || identity.characterId != character.character_id())
        return;
    auto next = std::make_shared<Session>();
    next->identity = identity;
    next->confirmed = compactSlots(character.artifact_slots());
    std::string error;
    if (next->confirmed && !eligible(*next->confirmed, character.class_id(), character.profession_id(), error))
        next->confirmed.reset();
    if (!next->confirmed)
    {
        AXLOGE("Invalid artifact slots for character {}", identity.characterId);
        if (!m_session->suspended && identity == m_session->identity)
            return;
        next->state = State::Unknown;
    }
    else
    {
        next->cacheDirty = !saveArtifactSlotsForCharacter(identity.characterId, *next->confirmed);
    }
    // 同一角色重新选角可能换了代次。只带回未确认编辑，绝不沿用旧请求或自动重发。
    const auto previous = m_session->identity;
    if (previous.playerId == identity.playerId && previous.characterId == identity.characterId && m_session->draft &&
        (!next->confirmed || !sameSlots(*m_session->draft, *next->confirmed)))
    {
        next->draft = m_session->draft;
        if (next->confirmed)
            next->state = State::Conflict;
    }
    replaceSession(std::move(next));
}

bool ArtifactSave::retryCache()
{
    if (!cacheDirty())
        return true;
    if (!current(m_session->identity) ||
        !saveArtifactSlotsForCharacter(m_session->identity.characterId, *m_session->confirmed))
        return false;
    m_session->cacheDirty = false;
    notify();
    return true;
}

void ArtifactSave::discardDraft()
{
    auto queued = std::exchange(m_session->queued, std::nullopt);
    if (m_session->sent)
        m_session->draft = m_session->sent->slots;
    else
    {
        m_session->draft.reset();
        if (state() != State::Unknown)
            m_session->state = State::Ready;
    }
    const std::weak_ptr alive = m_lifetime;
    const auto session = m_session;
    if (queued && queued->completion)
        queued->completion(false, "artifact draft discarded");
    if (!alive.expired() && session == m_session)
        notify();
}

void ArtifactSave::submit(Slots slots, Completion completion)
{
    const auto session = m_session;
    if (session->suspended || !current(session->identity))
    {
        if (completion)
            completion(false, "no selected character");
        return;
    }
    session->draft = slots;
    if (state() == State::Unknown)
    {
        const std::weak_ptr alive = m_lifetime;
        if (completion)
            completion(false, "artifact slot result pending confirmation");
        if (!alive.expired() && m_session == session)
            notify();
        return;
    }
    // 先发布新编辑，旧回调若同步再次提交，后来的编辑才能替换它。
    auto old = std::exchange(session->queued, Edit{std::move(slots), std::move(completion)});
    session->state = State::Saving;
    const std::weak_ptr alive = m_lifetime;
    if (old && old->completion)
        old->completion(false, superseded);
    if (alive.expired() || session != m_session)
        return;
    if (!session->sent && !session->completing)
        sendQueued();
    else
        notify();
}

void ArtifactSave::sendQueued()
{
    if (!m_session->queued)
        return;
    if (!current(m_session->identity))
    {
        suspendSession();
        return;
    }
    m_session->sent = std::exchange(m_session->queued, std::nullopt);
    m_session->state = State::Saving;
    const auto& slots = m_session->sent->slots;
    std::string error;
    if (!encodeArtifactSlots(slots, error) || !eligibleForSelected(slots, error))
    {
        finish(State::NotSent, error);
        return;
    }
    PB::Game::ArtifactSlotSyncReq req;
    for (size_t i = 0; i < slots.size(); ++i)
    {
        auto* info = req.add_slots();
        info->set_slot(static_cast<int32_t>(i + 1));
        info->set_armament_id(slots[i].armamentId);
        info->set_occupation(slots[i].occupation);
        info->set_star(slots[i].star);
    }
    const std::weak_ptr alive = m_lifetime;
    const std::weak_ptr session = m_session;
    const auto request = ++m_request;
    // 同步失败可能既回调又返回零，旧序号不得结束回调中新建的请求。
    const auto active = [this, alive, session, request] {
        return !alive.expired() && session.lock() == m_session && request == m_request && m_session->sent.has_value();
    };
    const auto done = [this, active](const PB::Game::ArtifactSlotSyncResp* resp, std::string_view error) {
        if (!active())
            return;
        if (!current(m_session->identity))
            return suspendSession();
        if (!resp)
        {
            const bool unsent = error == net::NET_ERR_NOT_SENT || error == net::NET_ERR_SERIALIZE_FAILED;
            return finish(unsent ? State::NotSent : State::Unknown, error);
        }
        if (resp->code() != 0)
            return finish(State::Rejected, resp->message());
        const auto characterId = m_session->identity.characterId;
        if (resp->character_id() != characterId)
            return finish(State::Unknown, "artifact slot confirmation has mismatched character");
        auto confirmed = compactSlots(resp->confirmed_slots());
        if (!confirmed)
            return finish(State::Unknown, "artifact slot confirmation has invalid shape");
        std::string admissionError;
        if (!eligibleForSelected(*confirmed, admissionError))
            return finish(State::Unknown, admissionError);
        // 确认值立即可用于入战，缓存写失败只影响本地持久化。
        m_session->confirmed = std::move(confirmed);
        m_session->cacheDirty = !saveArtifactSlotsForCharacter(characterId, *m_session->confirmed);
        finish(State::Ready, {});
    };
    if (callForSave(req, done) == 0)
        done(nullptr, net::NET_ERR_NOT_SENT);
    else if (active())
        notify();
}

void ArtifactSave::finish(State result, std::string_view error)
{
    const auto session = m_session;
    const std::weak_ptr alive = m_lifetime;
    auto sent = std::exchange(session->sent, std::nullopt);
    const bool success = result == State::Ready;
    session->state = success && session->queued ? State::Saving : result;
    if (success && !session->queued)
        session->draft.reset();
    // 失败只保留最新草稿。成功时待发编辑仍可被完成回调中的提交替换。
    auto stopped = success ? std::nullopt : std::exchange(session->queued, std::nullopt);
    session->completing = true;
    if (sent->completion)
        sent->completion(success, error);
    if (!alive.expired() && stopped && stopped->completion)
        stopped->completion(false, error);
    session->completing = false;
    if (alive.expired())
        return;
    if (session != m_session)
    {
        if (session->queued && session->queued->completion)
            session->queued->completion(false, changed);
        return;
    }
    if (session->queued)
        sendQueued();
    else
        notify();
}
}  // namespace gameui
