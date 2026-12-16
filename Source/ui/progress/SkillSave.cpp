#include "SkillSave.h"

#include "AppContext.h"
#include "core/event/EventDispatcher.h"
#include "model/GameSessionModel.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/ProfessionTables.h"
#include "net/client_game.pb.h"
#include "ui/widgets/skill/SkillLocalState.h"

#include <algorithm>
#include <utility>

namespace gameui
{
namespace
{
constexpr auto unknown = "结果待确认，请重新登录选角核对，退出会清除未提交编辑";

bool sameSlots(const std::vector<game::model::SkillSlotModel>& a, const std::vector<game::model::SkillSlotModel>& b)
{
    // 两边都取自 snapshotSlots，顺序固定为配置表顺序。
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const auto& x, const auto& y) {
        return x.slot == y.slot && x.leafId == y.leafId;
    });
}

bool validProfession(int32_t target)
{
    const auto cls = mugen::character_class::fromId(AppContext::get().gameSession()->selectedCharacter.classID);
    const auto* row = mugen::conf::Config::instance().find<mugen::conf::ProfessionConfig>(target);
    return cls && row && row->baseClassId == *cls;
}

std::string upgradeError(int32_t code)
{
    switch (code)
    {
        case 2: return "未选择角色或无角色权限";
        case 3: return "技能不存在";
        case 4: return "当前职业不可用";
        case 5: return "已达等级上限";
        case 6: return "角色等级不足";
        case 7: return "技能等级已刷新，请重试";
        case 8: return "当前职业已切换";
        case 401: return "登录已失效，请重新登录";
        case 405: return "战斗中无法升级";
        case 409: return "角色切换中，请稍后重试";
        case -1: return "升级失败，请稍后重试";
        default: return "升级被拒绝，请刷新后重试";
    }
}
}  // namespace

SkillSave::~SkillSave()
{
    // 结清回调可能同步触发旧响应或再次提交，先关闭回调和编辑入口。
    m_lifetime.reset();
    m_observers.clear();
    ++m_operation;
    m_suspended = true;
    m_cancelling = true;
    m_state = State::Ready;
    m_slotState.pending = false;
    complete(false, "会话已结束");
}

bool SkillSave::current() const
{
    auto* session = AppContext::get().gameSession();
    return !m_suspended && session && m_identity.characterId > 0 && session->party.matches(m_identity) &&
           m_identity.characterId == session->selectedCharacterID && m_identity.characterId == m_owner.characterId() &&
           m_identity.characterId == session->selectedCharacter.characterID &&
           m_owner.professionId() == session->selectedCharacter.professionId;
}

std::string SkillSave::blockedReason() const
{
    if (m_cancelling || !current())
        return "请先选择角色";
    if (saving() || resultUnknown() || m_state == State::Conflict || (m_state == State::NotSent && m_draft))
        return m_message;
    return {};
}

bool SkillSave::canEditSlots() const
{
    return !m_cancelling && m_owner.professionId() > 0 && (!saving() || m_action.kind == Kind::Slots);
}

std::shared_ptr<void> SkillSave::observe(Observer observer)
{
    auto token = std::make_shared<Observer>(std::move(observer));
    std::erase_if(m_observers, [](const auto& entry) { return entry.expired(); });
    m_observers.emplace_back(token);
    return token;
}

void SkillSave::notify()
{
    const std::weak_ptr alive = m_lifetime;
    const auto operation = m_operation;
    const auto observers = m_observers;
    for (const auto& item : observers)
    {
        if (alive.expired() || operation != m_operation)
            return;
        if (auto token = item.lock())
        {
            auto callback = *token;
            token.reset();
            callback();
        }
    }
}

void SkillSave::setState(State state, std::string message)
{
    ++m_retryRevision;
    m_state = state;
    m_message = std::move(message);
    if (m_action.kind == Kind::Slots || m_draft)
        m_slotState = {saving(), state == State::Ready, m_slotState.revision + 1, m_message};
}

void SkillSave::complete(bool success, std::string reason)
{
    const std::weak_ptr alive = m_lifetime;
    const auto operation = m_operation;
    auto completion = std::exchange(m_completion, {});
    if (completion)
        completion(success, reason);
    if (!alive.expired() && operation == m_operation)
    {
        m_cancelling = false;
        notify();
    }
}

void SkillSave::suspendSession()
{
    if (m_suspended)
        return;
    ++m_operation;
    m_suspended = true;
    if (saving())
        setState(State::Unknown, unknown);
    m_cancelling = true;
    complete(false, resultUnknown() ? unknown : "会话已暂停");
}

void SkillSave::resetSession()
{
    ++m_operation;
    m_owner.m_inv = {};
    m_identity = {};
    m_suspended = true;
    m_confirmed.clear();
    m_draft.reset();
    m_action = {};
    setState(State::Ready, {});
    m_cancelling = true;
    complete(false, "会话已结束");
}

void SkillSave::loaded(bool hydrate, bool emptySlots)
{
    auto* session = AppContext::get().gameSession();
    const auto identity = session ? session->party.identity() : PartySessionIdentity{};
    const bool compare = hydrate && m_identity.characterId == identity.characterId &&
                         m_identity.playerId == identity.playerId && (saving() || resultUnknown() || hasConflict());
    const auto operation = ++m_operation;
    m_identity = identity;
    m_suspended = false;
    if (hydrate)
        m_hydrated = identity;
    m_confirmed = skill_local::snapshotSlots(m_owner.m_inv);
    m_slotState = {};
    if (compare)
        reconcile(emptySlots);
    else
    {
        m_draft.reset();
        m_action = {};
        setState(State::Ready, {});
    }

    // 换角期间结清旧回调，禁止回调把旧编辑提交给新角色。
    const std::weak_ptr alive = m_lifetime;
    m_cancelling = true;
    auto cancelled = std::exchange(m_completion, {});
    if (cancelled)
        cancelled(false, "当前角色或职业已切换");
    if (alive.expired() || operation != m_operation)
        return;
    m_cancelling = false;
    if (hydrate && emptySlots && !compare && current())
        return saveSlots();
    notify();
}

void SkillSave::reconcile(bool emptySlots)
{
    const auto profession = m_owner.professionId();
    if (profession != m_action.profession)
        m_draft.reset();  // 旧职业的装配不能跨职业套用。
    std::string difference;
    if (m_action.kind == Kind::Profession && profession != m_action.target)
        difference = "当前职业 " + std::to_string(profession) + "，目标职业 " + std::to_string(m_action.target);
    if (m_action.kind == Kind::Upgrade && profession != m_action.profession)
        difference = "职业已变化，原技能升级无法重试";
    if (m_action.kind == Kind::Upgrade && profession == m_action.profession)
    {
        const auto* leaf = m_owner.findLeaf(m_action.leaf);
        if (!leaf)
            difference = "当前职业已无法升级该技能";
        else if (leaf->level != m_action.expected + 1)
            difference = "技能 " + std::to_string(m_action.leaf) + " 当前等级 " + std::to_string(leaf->level) +
                         "，目标等级 " + std::to_string(m_action.expected + 1);
    }
    if (m_draft)
    {
        std::string error;
        if ((!emptySlots && sameSlots(m_confirmed, *m_draft)) ||
            !skill_local::applyServerSlots(m_owner.m_inv, *m_draft, error))
            m_draft.reset();
        else if (difference.empty())
        {
            m_action = {};
            m_action.profession = profession;
            difference = "服务器装配与草稿不同";
            for (size_t i = 0; i < m_confirmed.size(); ++i)
                if (m_confirmed[i].leafId != (*m_draft)[i].leafId)
                    difference += "，槽" + std::to_string(m_confirmed[i].slot) + " " +
                                  std::to_string(m_confirmed[i].leafId) + "→" + std::to_string((*m_draft)[i].leafId);
        }
    }
    if (!difference.empty() && m_draft && m_action.kind != Kind::Slots)
        difference += m_action.kind == Kind::Profession ? "，切职成功将清除原职业装配草稿" : "，另有装配草稿待确认";
    if (!difference.empty())
        return setState(State::Conflict, difference + "，请确认重试或放弃");
    m_action = {};
    setState(State::Ready, "已按服务器数据刷新");
}

void SkillSave::restoreSlots()
{
    std::string error;
    if (!skill_local::applyServerSlots(m_owner.m_inv, m_confirmed, error))
        AXLOGE("SkillSave: failed to restore slots: {}", error);
    m_draft.reset();
}

void SkillSave::discardDraft()
{
    if (saving() || m_cancelling)
        return;
    restoreSlots();
    if (!resultUnknown())
    {
        m_action = {};
        setState(State::Ready, "已放弃草稿");
    }
    notify();
}

std::optional<SkillSave::Retry> SkillSave::conflictAction() const
{
    if (!hasConflict() || m_cancelling || !current())
        return std::nullopt;
    return Retry{m_action.kind, m_action.target, m_action.leaf, m_action.expected, m_retryRevision};
}

std::optional<SkillSave::Retry> SkillSave::retryAction() const
{
    const auto action = conflictAction();
    if (!action)
        return std::nullopt;
    if (action->kind == Kind::Slots && !m_draft)
        return std::nullopt;
    if (action->kind == Kind::Profession &&
        (action->target == m_owner.professionId() || !validProfession(action->target)))
        return std::nullopt;
    if (action->kind == Kind::Upgrade)
    {
        const auto* leaf = m_owner.findLeaf(action->leaf);
        if (m_owner.professionId() != m_action.profession || !leaf || leaf->level != action->expected)
            return std::nullopt;
    }
    return action;
}

void SkillSave::retryDraft()
{
    const auto action = retryAction();
    if (!action)
        return;
    setState(State::Ready, {});
    const auto retryFailed = [this, operation = m_operation](bool success, const std::string& reason) {
        if (!success && operation == m_operation && m_state == State::Ready)
        {
            setState(State::Conflict, reason);
            notify();
        }
    };
    switch (action->kind)
    {
        case Kind::Slots: return saveSlots();
        case Kind::Profession: return changeProfession(action->target, retryFailed);
        case Kind::Upgrade: return upgradeLeaf(action->leaf, retryFailed);
    }
}

void SkillSave::finish(State state, std::string reason)
{
    if (m_action.kind == Kind::Slots)
    {
        if (state == State::Rejected)
            restoreSlots();
        if (state == State::Ready)
        {
            m_confirmed = std::move(m_action.sent);
            AppContext::get().gameSession()->applyConfirmedProfession(m_action.profession, m_confirmed);
            if (m_draft && !sameSlots(m_confirmed, *m_draft))
            {
                setState(State::Ready, {});
                return saveSlots();
            }
            m_draft.reset();
        }
    }
    if (state == State::Unknown)
        reason = unknown;
    const bool success = state == State::Ready;
    if (m_draft && m_action.kind != Kind::Slots && (success || state == State::Rejected))
    {
        m_action = {};
        m_action.profession = m_owner.professionId();
        setState(State::Conflict, (success ? "升级成功" : reason) + std::string("，装配草稿请确认重试或放弃"));
    }
    else
        setState(state, success ? "已保存" : reason);
    complete(success, std::move(reason));
}

template<class Response, class Request, class Confirm>
void SkillSave::send(const Request& request, Confirm confirm)
{
    const std::weak_ptr alive = m_lifetime;
    const auto operation = ++m_operation;
    const auto active = [this, alive, operation] {
        return !alive.expired() && operation == m_operation && saving();
    };
    const auto done = [this, active, confirm](const Response* response, std::string_view error) {
        if (!active())
            return;
        if (!current() || m_owner.professionId() != m_action.profession)
            return suspendSession();
        if (!response)
        {
            if (error == net::NET_ERR_NOT_SENT || error == net::NET_ERR_SERIALIZE_FAILED)
                return finish(State::NotSent, "请求未发送，可修改后重试");
            return finish(State::Unknown, {});
        }
        confirm(*response);
    };
    // 同步失败可同时触发回调并返回零，序号保护回调中新建的请求。
    if (callForSave(request, done) == 0)
        done(nullptr, net::NET_ERR_NOT_SENT);
    else if (active())
        notify();
}

void SkillSave::saveSlots()
{
    if (!canEditSlots())
        return;
    m_draft = skill_local::snapshotSlots(m_owner.m_inv);
    if (saving() || resultUnknown() || m_state == State::Conflict)
    {
        setState(m_state, m_message);
        return notify();
    }
    m_action = {};
    m_action.profession = m_owner.professionId();
    if (!current())
        return finish(State::NotSent, "当前角色或职业不可保存");
    m_action.sent = *m_draft;
    PB::Game::SkillSlotsSyncReq request;
    request.set_profession_id(m_action.profession);
    for (const auto& slot : m_action.sent)
    {
        auto* entry = request.add_slots();
        entry->set_slot(slot.slot);
        entry->set_leaf_id(slot.leafId);
    }
    setState(State::Saving, "保存中");
    send<PB::Game::SkillSlotsSyncResp>(request, [this](const auto& response) {
        if (response.code() != 0)
            return finish(State::Rejected, "装配保存被拒绝，已恢复上次装配");
        finish(State::Ready, {});
    });
}

void SkillSave::changeProfession(int32_t target, Completion completion)
{
    auto reason = blockedReason();
    if (reason.empty() && !validProfession(target))
        reason = "职业与当前角色不匹配";
    if (!reason.empty() || target == m_owner.professionId())
    {
        if (completion)
            completion(reason.empty(), reason);
        return;
    }
    m_action = {};
    m_action.kind = Kind::Profession;
    m_action.profession = m_owner.professionId();
    m_action.target = target;
    m_completion = std::move(completion);
    PB::Game::ProfessionChangeReq request;
    request.set_profession_id(target);
    setState(State::Saving, "职业切换中");
    send<PB::Game::ProfessionChangeResp>(request, [this](const auto& response) {
        if (response.code() != 0)
            return finish(State::Rejected, response.message().empty() ? "职业切换被拒绝" : response.message());
        if (response.profession_id() != m_action.target || !validProfession(m_action.target))
            return finish(State::Unknown, {});
        Slots slots;
        for (const auto& slot : response.slots())
            slots.push_back({slot.slot(), slot.leaf_id()});
        std::string error;
        if (!skill_local::applyConfirmedProfession(m_owner.m_inv, m_action.target, slots, error))
            return finish(State::Unknown, {});
        m_confirmed = skill_local::snapshotSlots(m_owner.m_inv);
        m_draft.reset();
        m_slotState = {};
        const bool professionChanged = AppContext::get().gameSession()->selectedCharacter.professionId != m_action.target;
        AppContext::get().gameSession()->applyConfirmedProfession(m_action.target, m_confirmed);
        const std::weak_ptr alive = m_lifetime;
        const auto operation = m_operation;
        if (professionChanged)
            AppContext::get().eventDispatcher()->dispatch(game::GameEvent::ProfessionAppearanceChanged);
        if (alive.expired() || operation != m_operation)
            return;
        finish(State::Ready, {});
    });
}

void SkillSave::upgradeLeaf(int32_t leaf, Completion completion)
{
    const auto state = m_owner.upgradeState(leaf);
    if (!state.canUpgrade)
    {
        if (completion)
            completion(false, state.reason);
        return;
    }
    m_action = {};
    m_action.kind = Kind::Upgrade;
    m_action.profession = m_owner.professionId();
    m_action.leaf = leaf;
    m_action.expected = state.level;
    m_completion = std::move(completion);
    PB::Game::SkillUpgradeReq request;
    request.set_leaf_id(leaf);
    request.set_profession_id(m_action.profession);
    request.set_expected_level(state.level);
    setState(State::Saving, "技能升级中");
    send<PB::Game::SkillUpgradeResp>(request, [this](const auto& response) {
        const auto code = response.code();
        if (code != 0 && code != 7)
            return finish(State::Rejected, upgradeError(code));
        const auto character = m_identity.characterId;
        const auto& action = m_action;
        const auto level = response.level();
        const bool matches = response.character_id() == character && response.profession_id() == action.profession &&
                             response.leaf_id() == action.leaf;
        std::string error;
        const bool applied = matches && (code == 7
            ? skill_local::applyAuthoritativeLevel(m_owner.m_inv, character, action.profession, action.leaf, level, error)
            : skill_local::applyConfirmedUpgrade(m_owner.m_inv, character, action.profession, action.leaf,
                                                 action.expected, level, error));
        if (!applied)
            return finish(code == 7 ? State::Rejected : State::Unknown, "技能等级确认无效");
        AppContext::get().gameSession()->applyConfirmedSkillLevel(character, action.profession, action.leaf, level);
        finish(code == 7 ? State::Rejected : State::Ready, code == 7 ? upgradeError(code) : std::string{});
    });
}
}  // namespace gameui
