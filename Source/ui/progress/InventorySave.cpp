#include "InventorySave.h"

#include "AppContext.h"
#include "core/event/EventDispatcher.h"
#include "model/GameSessionModel.h"
#include "net/client_game.pb.h"

#include <algorithm>

namespace gameui
{
namespace
{
bool currentInventoryOwner(PartySessionIdentity identity, int32_t occupation)
{
    const auto* game = AppContext::get().gameSession();
    return game && identity.characterId > 0 && game->selectedCharacterID == identity.characterId &&
           game->selectedCharacter.characterID == identity.characterId && game->party.matches(identity) &&
           game->selectedCharacter.classID == occupation;
}
}  // namespace

bool InventorySave::beginSelection(int64_t characterId, int32_t occupation)
{
    const auto* game = AppContext::get().gameSession();
    if (!game)
        return false;
    const auto identity = game->party.identity();
    if (characterId != identity.characterId || !currentInventoryOwner(identity, occupation) || identity == m_identity)
        return false;

    ++m_operation;
    m_sent.reset();
    if (identity.playerId != m_identity.playerId || characterId != m_identity.characterId || occupation != m_occupation)
        m_draft.reset();
    m_identity = identity;
    m_occupation = occupation;
    m_suspended = false;
    m_result = Result::Ready;
    return true;
}

void InventorySave::hydrate(Snapshot loaded, Snapshot defaults)
{
    m_confirmed = std::move(loaded);
    // 空表的配置默认行尚未入库，不能据此认定上次种子已成功。
    if (m_draft && *m_draft != m_confirmed)
    {
        m_result = Result::Conflict;
        m_restore(*m_draft);
    }
    else if (m_confirmed.rows.empty() && !defaults.rows.empty())
    {
        m_draft = std::move(defaults);
        return send();
    }
    else
        m_draft.reset();
    notify();
}

void InventorySave::load(Snapshot loaded)
{
    ++m_operation;
    m_identity = {};
    m_occupation = 0;
    m_suspended = false;
    m_sent.reset();
    m_draft.reset();
    m_result = Result::Ready;
    m_confirmed = std::move(loaded);
}

void InventorySave::resetSession()
{
    load({});
    notify();
}

void InventorySave::suspendSession()
{
    if (m_suspended || !m_identity.characterId)
        return;
    m_suspended = true;
    ++m_operation;
    if (m_sent)
        finish(Result::Unknown);
    else
        notify();
}

void InventorySave::submit(Snapshot draft)
{
    m_draft = std::move(draft);
    if (saving() || m_result != Result::Ready)
        return notify();
    send();
}

void InventorySave::retryDraft()
{
    if (m_draft && !saving() && !resultUnknown() && !m_suspended)
        send();
}

void InventorySave::discardDraft()
{
    if (!m_draft || saving() || resultUnknown())
        return;
    m_draft.reset();
    m_result = Result::Ready;
    m_restore(m_confirmed);
    notify();
}

void InventorySave::send()
{
    m_sent = m_draft;
    m_result = Result::Ready;
    const auto operation = ++m_operation;
    const std::weak_ptr alive = m_lifetime;
    if (m_suspended || !currentInventoryOwner(m_identity, m_occupation) ||
        (m_sent->selected && !m_sent->rows.contains(m_sent->selected)))
        return finish(Result::NotSent);

    const auto active = [this, alive, operation] {
        return !alive.expired() && operation == m_operation && m_sent.has_value();
    };
    const auto done = [this, active](std::optional<int32_t> code, std::string_view error) {
        if (!active())
            return;
        if (!code && (error == net::NET_ERR_NOT_SENT || error == net::NET_ERR_SERIALIZE_FAILED))
            return finish(Result::NotSent);
        if (!currentInventoryOwner(m_identity, m_occupation))
            return suspendSession();
        if (!code)
            return finish(Result::Unknown);
        finish(*code == 0 ? Result::Ready : Result::Rejected);
    };
    int32_t request;
    if (m_kind == Kind::Armaments)
    {
        PB::Game::ArmamentSyncReq req;
        req.set_appearance_id(m_sent->selected);
        for (const auto& [id, row] : m_sent->rows)
        {
            auto* item = req.add_armaments();
            item->set_config_id(id);
            item->set_level(row.level);
            item->set_star(row.star);
            item->set_grade(row.grade);
            item->set_skin_id(row.skinId);
            item->set_skill_id(row.skillId);
        }
        request = callForSave(req, [done](const PB::Game::ArmamentSyncResp* resp, std::string_view error) {
            done(resp ? std::optional{resp->code()} : std::nullopt, error);
        });
    }
    else
    {
        PB::Game::PetSyncReq req;
        req.set_active_pet_id(m_sent->selected);
        for (const auto& [id, row] : m_sent->rows)
        {
            auto* item = req.add_pets();
            item->set_config_id(id);
            item->set_level(row.level);
            item->set_star(row.star);
        }
        request = callForSave(req, [done](const PB::Game::PetSyncResp* resp, std::string_view error) {
            done(resp ? std::optional{resp->code()} : std::nullopt, error);
        });
    }
    if (!request)
        done(std::nullopt, net::NET_ERR_NOT_SENT);
    else if (active())
        notify();
}

void InventorySave::finish(Result result)
{
    auto sent = std::exchange(m_sent, std::nullopt);
    m_result = result;
    if (result != Result::Ready)
        return notify();

    const bool changed = m_confirmed.selected != sent->selected;
    m_confirmed = std::move(*sent);
    if (m_draft == m_confirmed)
        m_draft.reset();
    if (m_kind == Kind::Armaments)
    {
        auto* game = AppContext::get().gameSession();
        game->selectedCharacter.armamentAppearanceId = m_confirmed.selected;
        if (auto* item = game->findCharacter(m_identity.characterId))
            item->armamentAppearanceId = m_confirmed.selected;
    }
    const auto operation = m_operation;
    const std::weak_ptr alive = m_lifetime;
    if (changed)
    {
        if (auto* events = AppContext::get().eventDispatcher())
            events->dispatch(m_kind == Kind::Armaments ? game::GameEvent::ArmamentAppearanceChanged
                                                       : game::GameEvent::PetFollowChanged);
    }
    if (alive.expired() || operation != m_operation)
        return;
    if (m_draft)
        return send();
    notify();
}

std::string InventorySave::saveMessage() const
{
    if (saving())
        return "正在保存";
    switch (m_result)
    {
    case Result::Ready: return {};
    case Result::NotSent: return "未发送，请检查角色和选择后重试或放弃草稿";
    case Result::Rejected: return "服务器拒绝保存，请修改后重试或放弃草稿";
    case Result::Unknown: return "结果待确认，请等待重连或重新登录选角。退出会话将清除草稿";
    case Result::Conflict:
        if (m_confirmed.selected != m_draft->selected)
            return "服务器选择 " + std::to_string(m_confirmed.selected) + "，草稿选择 " +
                   std::to_string(m_draft->selected) + "，请重试或放弃草稿";
        for (const auto& [id, row] : m_draft->rows)
        {
            auto it = m_confirmed.rows.find(id);
            if (it == m_confirmed.rows.end())
                return "服务器缺少编号 " + std::to_string(id) + "，请重试或放弃草稿";
            const auto& server = it->second;
            if (server == row)
                continue;
            const auto difference = [id](const char* field, int32_t confirmed, int32_t draft) {
                return "编号 " + std::to_string(id) + field + "，服务器 " + std::to_string(confirmed) +
                       "，草稿 " + std::to_string(draft) + "，请重试或放弃草稿";
            };
            if (server.level != row.level)
                return difference("等级", server.level, row.level);
            if (server.star != row.star)
                return difference("星级", server.star, row.star);
            if (server.grade != row.grade)
                return difference("品阶", server.grade, row.grade);
            if (server.skinId != row.skinId)
                return difference("皮肤", server.skinId, row.skinId);
            return difference("技能", server.skillId, row.skillId);
        }
        return "服务器清单与草稿不同，请重试或放弃草稿";
    }
    return {};
}

std::shared_ptr<void> InventorySave::observe(std::function<void()> observer)
{
    auto token = std::make_shared<std::function<void()>>(std::move(observer));
    std::erase_if(m_observers, [](const auto& item) { return item.expired(); });
    m_observers.emplace_back(token);
    return token;
}

void InventorySave::notify()
{
    const auto observers = m_observers;
    const auto operation = m_operation;
    const std::weak_ptr alive = m_lifetime;
    for (const auto& item : observers)
    {
        if (alive.expired() || operation != m_operation)
            return;
        if (auto observer = item.lock())
        {
            auto callback = *observer;
            observer.reset();
            callback();
        }
    }
}
}  // namespace gameui
