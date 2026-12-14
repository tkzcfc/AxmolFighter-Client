#include "FeatureProgressSync.h"

#include "ui/input/ArtifactLoadoutStore.h"
#include "ui/widgets/pet/PetLocalState.h"
#include "ui/widgets/skill/SkillLocalState.h"
#include "ui/widgets/weapon/WeaponLocalState.h"

#include "AppContext.h"
#include "model/GameSessionModel.h"

#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/ProfessionTables.h"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace gameui
{
namespace
{

std::string_view fallbackChangeError(std::string_view err)
{
    return err.empty() ? std::string_view("profession change failed") : err;
}

std::string skillUpgradeError(int32_t code)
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

// 把服务端下发的神器槽位按“下标 0 = 位置 1”展开并压缩为存储向量；
// 只读 slot 字段，绝不把向量下标当槽位号。位置可缺省（缺省即空），
// 但 slot 越界、slot 重复、空槽三字段不齐零或占用槽字段越界均判非法，返回空。
std::optional<std::vector<mugen::sim::ArtifactSlotSetup>> compactArtifactSlotsFromProto(
    const google::protobuf::RepeatedPtrField<PB::Types::ArtifactSlotInfo>& infos)
{
    std::array<mugen::sim::ArtifactSlotSetup, 2> slots{};
    bool seen[2] = {false, false};
    for (const auto& info : infos)
    {
        const int32_t slot = info.slot();
        if (slot != 1 && slot != 2)
            return std::nullopt;
        const size_t index = static_cast<size_t>(slot - 1);
        if (seen[index])
            return std::nullopt;
        seen[index]                = true;
        const int32_t armamentId   = info.armament_id();
        const int32_t occupation   = info.occupation();
        const int32_t star         = info.star();
        const bool empty           = armamentId == 0 && occupation == 0 && star == 0;
        const bool occupied        = armamentId > 0 && occupation >= 1 && occupation <= 4 && star >= 1 && star <= 25;
        if (!empty && !occupied)
            return std::nullopt;
        if (occupied)
            slots[index] = {armamentId, occupation, star};
    }
    const bool first  = slots[0].armamentId > 0;
    const bool second = slots[1].armamentId > 0;
    if (first && second)
        return std::vector<mugen::sim::ArtifactSlotSetup>{slots[0], slots[1]};
    if (first)
        return std::vector<mugen::sim::ArtifactSlotSetup>{slots[0]};
    if (second)
        // 存储向量无槽位下标：仅位置 2 占用时必须保留位置 1 的空槽占位。
        return std::vector<mugen::sim::ArtifactSlotSetup>{{}, slots[1]};
    return std::vector<mugen::sim::ArtifactSlotSetup>{};
}

}  // namespace

FeatureProgressSync* FeatureProgressSync::getInstance()
{
    auto* p = AppContext::get().featureProgressSync();
    AXASSERT(p, "FeatureProgressSync not owned by AppContext");
    return p;
}

void FeatureProgressSync::resetSession()
{
    ++m_hydrationEpoch;
    ++m_professionChangeEpoch;
    m_professionChangeInFlight = false;
    ++m_skillSlotsEpoch;
    m_skillSlotsInFlight = false;
    m_skillSlotsDirty = false;
    ++m_artifactSlotsEpoch;
    m_artifactSlotsInFlight = false;
    m_artifactSlotsDirty = false;
    m_artifactSlotsRequested.clear();
    // 换代作废在途/待发的神器请求：待发回调按失败结清避免悬挂，待发向量丢弃。
    // std::function 移动后仍可能可调用。回调可重入重置路径，取出时必须先清空成员。
    auto stalePendingCompletion = std::exchange(m_artifactSlotsPendingCompletion, nullptr);
    m_artifactSlotsPending.clear();
    if (stalePendingCompletion)
        stalePendingCompletion(false, "selected character changed");
}

void FeatureProgressSync::hydrateFromCharacter(const PB::Types::CharacterInfo& character)
{
    const auto* session = AppContext::get().gameSession();
    const auto identity = session->party.identity();
    if (character.character_id() <= 0 || character.character_id() != session->selectedCharacterID ||
        identity.characterId != character.character_id() || !session->party.matches(identity))
    {
        AXLOGE("FeatureProgressSync: hydration requires a confirmed selection");
        return;
    }

    // 结清旧请求和取消升级都可能同步触发下一次选角。
    const std::weak_ptr alive = m_syncLifetime;
    const auto epoch = m_hydrationEpoch + 1;
    resetSession();
    if (alive.expired() || epoch != m_hydrationEpoch || !session->party.matches(identity))
        return;

    const int32_t occupation = character.class_id();

    auto& weapons = WeaponLocalState::instance();
    weapons.loadFromServer(occupation, character);

    auto& skills = SkillLocalState::instance();
    skills.loadFromServer(character);
    if (alive.expired() || epoch != m_hydrationEpoch || !session->party.matches(identity))
        return;

    auto& pets = PetLocalState::instance();
    pets.loadFromServer(character);

    // 神器槽位入库：缺行为空向量，属首次登录的预期状态，不做种子推送。
    const auto artifactSlots = compactArtifactSlotsFromProto(character.artifact_slots());
    if (!artifactSlots)
        AXLOGE("FeatureProgressSync: rejected invalid artifact slot shape for character {}",
               character.character_id());
    else if (!saveArtifactSlotsForCharacter(character.character_id(), *artifactSlots))
        AXLOGE("FeatureProgressSync: failed to persist hydrated artifact slots for character {}",
               character.character_id());

    AXLOGI(
        "FeatureProgressSync: hydrated armaments={} skills={} pets={} appearance={} activePet={} profession={}",
        character.armaments_size(), character.skill_slots_size(), character.pets_size(),
        character.armament_appearance_id(), character.active_pet_id(), skills.professionId());

    // 同账号同角色重新选角也会换代；同代刷新不能重复写回空表种子。
    if (m_seededGeneration == identity.generation)
        return;
    m_seededGeneration = identity.generation;
    scheduleMissingSeeds(character);
}

void FeatureProgressSync::scheduleMissingSeeds(const PB::Types::CharacterInfo& character)
{
    if (character.armaments_size() == 0)
        syncArmaments();
    if (character.skill_slots_size() == 0)
        syncSkillSlots();
    if (character.pets_size() == 0)
        syncPets();
}

void FeatureProgressSync::changeProfession(int32_t professionId, ProfessionChangeCompletion completion)
{
    const auto finish = [&](bool success, std::string_view error) {
        if (completion)
            completion(success, error);
    };

    if (m_professionChangeInFlight)
    {
        finish(false, "profession change already in progress");
        return;
    }

    auto* session = AppContext::get().gameSession();
    if (!session || session->selectedCharacter.characterID == 0)
    {
        finish(false, "no selected character");
        return;
    }

    const auto cls = mugen::character_class::fromId(session->selectedCharacter.classID);
    if (!cls)
    {
        finish(false, "selected class is invalid");
        return;
    }
    const auto* profession = mugen::conf::Config::instance().find<mugen::conf::ProfessionConfig>(professionId);
    if (!profession)
    {
        finish(false, "unknown profession");
        return;
    }
    if (profession->baseClassId != *cls)
    {
        finish(false, "profession does not match character class");
        return;
    }

    auto& skills = SkillLocalState::instance();
    if (session->selectedCharacter.professionId == professionId && skills.professionId() == professionId)
    {
        finish(true, {});
        return;
    }
    if (m_skillSlotsInFlight || skills.upgradePending())
    {
        finish(false, "skill progress save already in progress");
        return;
    }

    // Each send gets its own epoch so a late 1509 cannot clear a newer in-flight request.
    m_professionChangeInFlight = true;
    const uint32_t epoch       = ++m_professionChangeEpoch;
    const int64_t characterId  = session->selectedCharacter.characterID;
    const auto characterClass           = *cls;
    PB::Game::ProfessionChangeReq req;
    req.set_profession_id(professionId);
    call(req, [this, epoch, characterId, professionId, characterClass, completion = std::move(completion)](
                  const PB::Game::ProfessionChangeResp* resp, std::string_view err) mutable {
        const auto done = [&](bool success, std::string_view error) {
            if (completion)
                completion(success, error);
        };
        if (epoch != m_professionChangeEpoch)
        {
            done(false, "selected character changed");
            return;
        }
        m_professionChangeInFlight = false;
        auto* session              = AppContext::get().gameSession();
        if (!session || session->selectedCharacter.characterID != characterId)
        {
            done(false, "selected character changed");
            return;
        }
        if (!resp)
        {
            done(false, fallbackChangeError(err));
            return;
        }
        if (resp->code() != 0)
        {
            const std::string rejected =
                resp->message().empty() ? std::string("profession change rejected") : resp->message();
            done(false, rejected);
            return;
        }
        if (resp->profession_id() != professionId)
        {
            done(false, "server returned invalid profession");
            return;
        }
        const auto* confirmed =
            mugen::conf::Config::instance().find<mugen::conf::ProfessionConfig>(resp->profession_id());
        if (!confirmed || confirmed->baseClassId != characterClass)
        {
            done(false, "server returned invalid profession");
            return;
        }

        std::vector<game::model::SkillSlotModel> slots;
        slots.reserve(static_cast<size_t>(resp->slots_size()));
        for (int i = 0; i < resp->slots_size(); ++i)
        {
            const auto& s = resp->slots(i);
            slots.push_back({s.slot(), s.leaf_id()});
        }

        std::string error;
        auto& skills = SkillLocalState::instance();
        if (!skills.commitConfirmedProfession(professionId, slots, error))
        {
            done(false, error);
            return;
        }
        ++m_skillSlotsEpoch;
        m_skillSlotsDirty = false;
        AXLOGI("FeatureProgressSync: profession changed to {}", skills.professionId());
        done(true, {});
    });
}

void FeatureProgressSync::syncFashionWear(const PB::Game::FashionWearReq& req)
{
    call(req, [](const PB::Game::FashionWearResp* resp, std::string_view err) {
        if (!resp)
        {
            AXLOGW("FashionWear sync failed: {}", err);
            return;
        }
        if (resp->code() != 0)
            AXLOGW("FashionWear sync code={} msg={}", resp->code(), resp->message());
        else
            AXLOGI("FashionWear sync ok ({} fashions)", resp->code());
    });
}

void FeatureProgressSync::syncArmaments()
{
    PB::Game::ArmamentSyncReq req;
    auto& state = WeaponLocalState::instance();
    for (const auto& st : state.snapshotAll())
    {
        auto* a = req.add_armaments();
        a->set_config_id(st.configId);
        a->set_level(st.level);
        a->set_star(st.star);
        a->set_grade(st.grade);
        a->set_skin_id(st.skinId);
        a->set_skill_id(st.skillId);
    }
    req.set_appearance_id(state.appearanceId());

    call(req, [](const PB::Game::ArmamentSyncResp* resp, std::string_view err) {
        if (!resp)
        {
            AXLOGW("ArmamentSync failed: {}", err);
            return;
        }
        if (resp->code() != 0)
            AXLOGW("ArmamentSync code={} msg={}", resp->code(), resp->message());
    });
}

void FeatureProgressSync::syncSkillSlots()
{
    auto& skills = SkillLocalState::instance();
    if (m_skillSlotsInFlight)
    {
        m_skillSlotsDirty = true;
        skills.beginSlotSave();
        return;
    }
    auto* session = AppContext::get().gameSession();
    if (skills.professionId() <= 0 || !session || skills.characterId() == 0 ||
        skills.characterId() != session->selectedCharacter.characterID ||
        skills.professionId() != session->selectedCharacter.professionId || m_professionChangeInFlight)
    {
        AXLOGE("FeatureProgressSync: skill slot sync has no matching selected character or profession");
        skills.finishSlotSave(false, {}, false, "当前角色或职业不可保存");
        return;
    }

    const int64_t characterId = skills.characterId();
    const int32_t professionId = skills.professionId();
    const uint64_t epoch = ++m_skillSlotsEpoch;
    std::vector<game::model::SkillSlotModel> sentSlots;
    PB::Game::SkillSlotsSyncReq req;
    for (const auto& b : skills.slotBindings())
    {
        auto* slot = req.add_slots();
        slot->set_slot(static_cast<int32_t>(b.slot));
        slot->set_leaf_id(b.leafId);
        sentSlots.push_back({static_cast<int32_t>(b.slot), b.leafId});
    }
    req.set_profession_id(professionId);
    m_skillSlotsInFlight = true;
    m_skillSlotsDirty = false;
    skills.beginSlotSave();
    // call 在无 NetClient 时返回 0 且不通知；共享完成标记也覆盖同步序列化失败。
    auto completed = std::make_shared<bool>(false);
    const auto done = [this, epoch, characterId, professionId, sentSlots, completed](
                          const PB::Game::SkillSlotsSyncResp* resp, std::string_view err) {
        if (*completed)
            return;
        *completed = true;
        if (epoch != m_skillSlotsEpoch)
            return;
        m_skillSlotsInFlight = false;
        auto* session = AppContext::get().gameSession();
        auto& skills = SkillLocalState::instance();
        if (!session || session->selectedCharacter.characterID != characterId ||
            session->selectedCharacter.professionId != professionId ||
            skills.characterId() != characterId || skills.professionId() != professionId)
        {
            m_skillSlotsDirty = false;
            return;
        }
        const bool success = resp && resp->code() == 0;
        const bool morePending = success && m_skillSlotsDirty;
        if (!success)
        {
            AXLOGW("SkillSlotsSync failed: {}", resp ? resp->message() : std::string(err));
            m_skillSlotsDirty = false;
        }
        skills.finishSlotSave(success, sentSlots, morePending,
                              resp ? "保存被拒绝，已恢复确认装配" : "保存未确认，已恢复；请重新选角刷新");
        if (morePending)
            syncSkillSlots();
    };
    if (call(req, done) == 0)
        done(nullptr, "skill slot request was not sent");
}

void FeatureProgressSync::upgradeSkill(int32_t leafId, int32_t professionId, int32_t expectedLevel,
                                       SkillUpgradeCompletion completion)
{
    auto once = std::make_shared<SkillUpgradeCompletion>(std::move(completion));
    const auto finish = [once](bool success, int32_t level, const std::string& reason) {
        auto callback = std::move(*once);
        *once = {};
        if (callback)
            callback(success, level, reason);
    };
    const auto* session = AppContext::get().gameSession();
    if (!session || session->selectedCharacter.characterID == 0 ||
        session->selectedCharacter.professionId != professionId || m_professionChangeInFlight)
    {
        finish(false, 0, "当前角色或职业不可升级");
        return;
    }
    const int64_t characterId = session->selectedCharacter.characterID;
    const uint32_t epoch = m_professionChangeEpoch;
    PB::Game::SkillUpgradeReq req;
    req.set_leaf_id(leafId);
    req.set_profession_id(professionId);
    req.set_expected_level(expectedLevel);
    const auto done = [this, epoch, characterId, professionId, leafId, expectedLevel, finish](
                          const PB::Game::SkillUpgradeResp* resp, std::string_view err) {
        const auto* session = AppContext::get().gameSession();
        if (epoch != m_professionChangeEpoch || !session ||
            session->selectedCharacter.characterID != characterId ||
            session->selectedCharacter.professionId != professionId)
        {
            finish(false, 0, "当前角色或职业已切换");
            return;
        }
        if (!resp)
        {
            AXLOGW("SkillUpgrade failed: {}", err);
            finish(false, 0, "升级未确认，请重新选择角色刷新");
            return;
        }
        if (resp->code() != 0)
        {
            AXLOGW("SkillUpgrade rejected: code={} message={}", resp->code(), resp->message());
            if (resp->code() == 7)
            {
                if (resp->character_id() != characterId || resp->profession_id() != professionId ||
                    resp->leaf_id() != leafId || resp->level() < 1)
                {
                    AXLOGE("SkillUpgrade returned a mismatched stale-level confirmation");
                    finish(false, 0, "技能升级确认无效");
                    return;
                }
                finish(false, resp->level(), skillUpgradeError(resp->code()));
            }
            else
                finish(false, 0, skillUpgradeError(resp->code()));
            return;
        }
        if (resp->character_id() != characterId || resp->profession_id() != professionId ||
            resp->leaf_id() != leafId || int64_t{resp->level()} != int64_t{expectedLevel} + 1)
        {
            AXLOGE("SkillUpgrade returned a mismatched confirmation");
            finish(false, 0, "技能升级确认无效");
            return;
        }
        finish(true, resp->level(), {});
    };
    if (call(req, done) == 0)
        done(nullptr, "skill upgrade request was not sent");
}

void FeatureProgressSync::syncPets()
{
    PB::Game::PetSyncReq req;
    auto& state = PetLocalState::instance();
    for (const auto& st : state.list())
    {
        auto* p = req.add_pets();
        p->set_config_id(st.configId);
        p->set_level(st.level);
        p->set_star(st.star);
    }
    req.set_active_pet_id(state.activeId());
    call(req, [](const PB::Game::PetSyncResp* resp, std::string_view err) {
        if (!resp)
        {
            AXLOGW("PetSync failed: {}", err);
            return;
        }
        if (resp->code() != 0)
            AXLOGW("PetSync code={} msg={}", resp->code(), resp->message());
    });
}

void FeatureProgressSync::syncArtifactSlots(const std::vector<mugen::sim::ArtifactSlotSetup>& slots,
                                            ArtifactSlotSyncCompletion completion)
{
    auto* session = AppContext::get().gameSession();
    const int64_t characterId = session ? session->selectedCharacter.characterID : 0;
    if (!session || characterId <= 0)
    {
        if (completion)
            completion(false, "no selected character");
        return;
    }

    if (m_artifactSlotsInFlight)
    {
        // 在途时不双发。先按失败结清上一个排队回调：被更新的请求取代后，
        // 旧回调若不结清，其面板将永远停留在保存中状态。
        const std::weak_ptr alive = m_syncLifetime;
        const auto epoch = m_hydrationEpoch;
        auto supersededCompletion = std::exchange(m_artifactSlotsPendingCompletion, nullptr);
        m_artifactSlotsPending.clear();
        if (supersededCompletion)
            supersededCompletion(false, "superseded by a newer artifact slot request");
        if (alive.expired())
            return;
        if (epoch != m_hydrationEpoch)
        {
            if (completion)
                completion(false, "selected character changed");
            return;
        }
        m_artifactSlotsDirty                = true;
        m_artifactSlotsPending              = slots;
        m_artifactSlotsPendingCompletion    = std::move(completion);
        return;
    }

    std::string encodeError;
    if (!encodeArtifactSlots(slots, encodeError))
    {
        if (completion)
            completion(false, encodeError);
        return;
    }

    PB::Game::ArtifactSlotSyncReq req;
    // 空向量 → 空 repeated（服务端缺位即清空）；单元素 → 只带位置 1；
    // 双元素 → 位置 1、2 全带（空槽显式补零）。encode 已保证规模为 0..2。
    if (slots.size() == 1)
    {
        auto* info = req.add_slots();
        info->set_slot(1);
        info->set_armament_id(slots[0].armamentId);
        info->set_occupation(slots[0].occupation);
        info->set_star(slots[0].star);
    }
    else if (slots.size() == 2)
    {
        for (size_t i = 0; i < 2; ++i)
        {
            auto* info = req.add_slots();
            info->set_slot(static_cast<int32_t>(i + 1));
            info->set_armament_id(slots[i].armamentId);
            info->set_occupation(slots[i].occupation);
            info->set_star(slots[i].star);
        }
    }

    const uint64_t epoch = ++m_artifactSlotsEpoch;
    m_artifactSlotsInFlight = true;
    m_artifactSlotsDirty    = false;
    // 本次实际发送的装配快照，生命周期与 InFlight 一致。
    m_artifactSlotsRequested = slots;
    // call 在无 NetClient 时返回 0 且不通知；序列化同步失败会先通知再返回 0，
    // 共享完成标记保证两条路径都只结清一次。
    auto completed = std::make_shared<bool>(false);
    auto once      = std::make_shared<ArtifactSlotSyncCompletion>(std::move(completion));
    const auto finish = [once](bool success, std::string_view error) {
        auto callback = std::move(*once);
        *once         = {};
        if (callback)
            callback(success, error);
    };
    // 在途期间的待发回调按同一失败结清，脏标记一并作废，由调用方决定是否重试。
    const auto failPending = [this](std::string_view error) {
        m_artifactSlotsDirty = false;
        auto pendingCompletion = std::exchange(m_artifactSlotsPendingCompletion, nullptr);
        m_artifactSlotsPending.clear();
        if (pendingCompletion)
            pendingCompletion(false, error);
    };
    const auto done = [this, epoch, characterId, completed, finish, failPending](
                          const PB::Game::ArtifactSlotSyncResp* resp, std::string_view err) {
        if (*completed)
            return;
        *completed = true;
        if (epoch != m_artifactSlotsEpoch)
        {
            // 换代后的过期响应：不作数、不写库；待发回调已由换代路径结清。
            finish(false, "selected character changed");
            return;
        }
        m_artifactSlotsInFlight = false;
        m_artifactSlotsRequested.clear();
        auto* session           = AppContext::get().gameSession();
        if (!session || session->selectedCharacter.characterID != characterId)
        {
            failPending("selected character changed");
            finish(false, "selected character changed");
            return;
        }
        if (!resp)
        {
            AXLOGW("ArtifactSlotSync failed: {}", err);
            failPending(err);
            finish(false, err);
            return;
        }
        if (resp->code() != 0)
        {
            AXLOGW("ArtifactSlotSync rejected: code={} message={}", resp->code(), resp->message());
            failPending(resp->message());
            finish(false, resp->message());
            return;
        }
        if (resp->character_id() != characterId)
        {
            AXLOGE("ArtifactSlotSync returned a mismatched character {}", resp->character_id());
            failPending("artifact slot confirmation has mismatched character");
            finish(false, "artifact slot confirmation has mismatched character");
            return;
        }
        const auto confirmed = compactArtifactSlotsFromProto(resp->confirmed_slots());
        if (!confirmed)
        {
            AXLOGE("ArtifactSlotSync returned invalid confirmed slot shape for character {}", characterId);
            failPending("artifact slot confirmation has invalid shape");
            finish(false, "artifact slot confirmation has invalid shape");
            return;
        }
        if (!saveArtifactSlotsForCharacter(characterId, *confirmed))
        {
            AXLOGE("ArtifactSlotSync failed to persist confirmed artifact slots for character {}", characterId);
            failPending("failed to persist confirmed artifact slots");
            finish(false, "failed to persist confirmed artifact slots");
            return;
        }
        // 在途期间收到更新的装配：当前确认先回调，再补发最新向量（技能槽模式）。
        if (m_artifactSlotsDirty)
        {
            auto pendingSlots       = std::move(m_artifactSlotsPending);
            auto pendingCompletion   = std::exchange(m_artifactSlotsPendingCompletion, nullptr);
            m_artifactSlotsDirty     = false;
            const std::weak_ptr alive = m_syncLifetime;
            const auto hydrationEpoch = m_hydrationEpoch;
            finish(true, {});
            if (alive.expired())
                return;
            // 完成回调可能同步重登，已取出的旧请求不能补发给新会话。
            if (hydrationEpoch != m_hydrationEpoch)
            {
                if (pendingCompletion)
                    pendingCompletion(false, "selected character changed");
                return;
            }
            syncArtifactSlots(pendingSlots, std::move(pendingCompletion));
            return;
        }
        finish(true, {});
    };
    if (call(req, done) == 0)
        done(nullptr, "artifact slot request was not sent");
}

std::optional<std::vector<mugen::sim::ArtifactSlotSetup>> FeatureProgressSync::pendingArtifactSlots() const
{
    if (!m_artifactSlotsInFlight)
        return std::nullopt;
    // 脏时以最新待发装配为准（服务端下一次将确认的内容），否则为已发送装配。
    if (m_artifactSlotsDirty)
        return m_artifactSlotsPending;
    return m_artifactSlotsRequested;
}

}  // namespace gameui
