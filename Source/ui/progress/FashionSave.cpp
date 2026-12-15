#include "FashionSave.h"

#include "AppContext.h"
#include "core/event/EventDispatcher.h"
#include "model/GameSessionModel.h"
#include "net/client_game.pb.h"

#include <algorithm>
#include <unordered_set>
#include <utility>

namespace gameui
{
namespace
{
bool current(PartySessionIdentity identity)
{
    auto* session = AppContext::get().gameSession();
    return session && identity.characterId > 0 && session->selectedCharacterID == identity.characterId &&
           session->selectedCharacter.characterID == identity.characterId && session->party.matches(identity);
}

bool validOutfit(const FashionSave::Outfit& outfit)
{
    std::unordered_set<int32_t> ids;
    for (const auto& [position, id] : outfit)
    {
        if (position < mugen::FashionPosition::kBody || position >= mugen::FashionPosition::kCount ||
            id <= 0 || !ids.insert(id).second)
            return false;
    }
    return true;
}

void applyOutfit(std::vector<game::model::FashionModel>& fashions, const FashionSave::Outfit& outfit)
{
    for (auto& item : fashions)
        item.worn = false;
    for (const auto& [position, id] : outfit)
    {
        auto it = std::find_if(fashions.begin(), fashions.end(), [id](const auto& item) { return item.configID == id; });
        if (it == fashions.end())
            fashions.push_back({id, id, static_cast<int32_t>(position), true});
        else
        {
            it->position = static_cast<int32_t>(position);
            it->worn = true;
        }
    }
}
}  // namespace

FashionSave::Outfit FashionSave::draft() const { return m_draft.value_or(m_confirmed); }
FashionSave::Outfit FashionSave::confirmed() const { return m_confirmed; }
bool FashionSave::saving() const { return m_state == State::Saving; }
bool FashionSave::resultUnknown() const { return m_state == State::Unknown; }
bool FashionSave::hasConflict() const { return m_state == State::Conflict; }

std::string FashionSave::saveMessage() const
{
    switch (m_state)
    {
    case State::Ready: return {};
    case State::Saving: return "正在保存时装…";
    case State::Invalid: return "时装部位或编号无效，请修改后再保存。";
    case State::NotSent: return "时装未发送，请检查连接后重试。";
    case State::Rejected: return "服务器拒绝保存，已恢复上次确认的时装。";
    case State::Unknown: return "时装保存结果待确认，请重新登录选角核对。退出登录会清除未提交的编辑。";
    case State::Conflict: return "时装草稿与服务器穿戴不同，请核对后重新保存或放弃草稿。";
    }
    return {};
}

std::shared_ptr<void> FashionSave::observe(Observer observer)
{
    auto token = std::make_shared<Observer>(std::move(observer));
    std::erase_if(m_observers, [](const auto& item) { return item.expired(); });
    m_observers.emplace_back(token);
    return token;
}

void FashionSave::notify(bool wornChanged)
{
    const std::weak_ptr alive = m_lifetime;
    const auto revision = ++m_revision;
    const auto snapshot = m_observers;
    if (wornChanged)
    {
        if (auto* dispatcher = AppContext::get().eventDispatcher())
            dispatcher->dispatch(game::GameEvent::FashionWornChanged);
    }
    for (const auto& item : snapshot)
    {
        if (alive.expired() || revision != m_revision)
            return;
        if (auto observer = item.lock())
        {
            auto callback = *observer;
            observer.reset();
            callback();
        }
    }
}

void FashionSave::resetSession()
{
    ++m_request;
    m_identity = {};
    m_confirmed.clear();
    m_draft.reset();
    m_state = State::Ready;
    m_suspended = false;
    notify();
}

void FashionSave::suspendSession()
{
    if (m_suspended || m_identity.characterId <= 0)
        return;
    ++m_request;
    m_suspended = true;
    if (saving())
        m_state = State::Unknown;
    notify();
}

void FashionSave::hydrateFromCharacter(const PB::Types::CharacterInfo& character)
{
    auto* session = AppContext::get().gameSession();
    if (!session)
        return;
    const auto identity = session->party.identity();
    if (!current(identity) || identity.characterId != character.character_id())
        return;

    ++m_request;
    if (identity.playerId != m_identity.playerId || identity.characterId != m_identity.characterId)
        m_draft.reset();
    m_identity = identity;
    m_suspended = false;
    m_confirmed.clear();
    for (const auto& item : character.fashions())
    {
        if (item.worn() && item.config_id() > 0)
            m_confirmed[static_cast<mugen::FashionPosition>(item.position())] = item.config_id();
    }
    // 显式卸下全部也是一次编辑，不能用空集合表示没有草稿。
    if (m_draft == m_confirmed)
        m_draft.reset();
    m_state = m_draft ? State::Conflict : State::Ready;
    notify();
}

void FashionSave::discardDraft()
{
    if (saving() || (!m_draft && (resultUnknown() || m_state == State::Ready)))
        return;
    m_draft.reset();
    if (!resultUnknown())
        m_state = State::Ready;
    notify();
}

void FashionSave::submit(Outfit outfit)
{
    if (saving() || m_identity.characterId <= 0)
        return;
    if (resultUnknown())
    {
        if (m_draft != outfit)
        {
            m_draft = std::move(outfit);
            notify();
        }
        return;
    }
    if (m_suspended || !current(m_identity))
        return;
    if (outfit == m_confirmed)
        return discardDraft();
    m_draft = std::move(outfit);
    if (!validOutfit(*m_draft))
    {
        m_state = State::Invalid;
        return notify();
    }

    auto sent = AppContext::get().gameSession()->selectedCharacter.fashions;
    applyOutfit(sent, *m_draft);
    PB::Game::FashionWearReq req;
    for (const auto& item : sent)
    {
        auto* out = req.add_fashions();
        out->set_id(item.id);
        out->set_config_id(item.configID);
        out->set_position(item.position);
        out->set_worn(item.worn);
    }

    m_state = State::Saving;
    const auto request = ++m_request;
    const std::weak_ptr alive = m_lifetime;
    // 同步失败可能同时回调和返回零。回调内重试后旧操作不能结束新请求。
    const auto active = [this, alive, request] { return !alive.expired() && request == m_request && saving(); };
    const auto done = [this, active, identity = m_identity, sent = std::move(sent)](
                          const PB::Game::FashionWearResp* resp, std::string_view error) {
        if (!active())
            return;
        if (!current(identity))
            return suspendSession();
        if (!resp)
        {
            const bool unsent = error == net::NET_ERR_NOT_SENT || error == net::NET_ERR_SERIALIZE_FAILED;
            m_state = unsent ? State::NotSent : State::Unknown;
            return notify();
        }
        if (resp->code() != 0)
        {
            m_draft.reset();
            m_state = State::Rejected;
            return notify();
        }

        // 1501 不回传穿戴明细。在途期间草稿锁定，整表使用本次发送副本。
        m_state = State::Ready;
        m_confirmed = std::move(*m_draft);
        m_draft.reset();
        auto* session = AppContext::get().gameSession();
        session->selectedCharacter.fashions = sent;
        if (auto* listed = session->findCharacter(identity.characterId))
            listed->fashions = sent;
        applyOutfit(session->selectedInventory.fashions, m_confirmed);
        notify(true);
    };
    if (callForSave(req, done) == 0)
        done(nullptr, net::NET_ERR_NOT_SENT);
    else if (active())
        notify();
}
}  // namespace gameui
