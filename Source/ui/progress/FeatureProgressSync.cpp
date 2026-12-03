#include "FeatureProgressSync.h"

#include "ui/widgets/pet/PetLocalState.h"
#include "ui/widgets/skill/SkillLocalState.h"
#include "ui/widgets/weapon/WeaponLocalState.h"

#include "AppContext.h"
#include "model/GameSessionModel.h"

#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/ProfessionTables.h"

#include <string>
#include <vector>

namespace gameui
{
namespace
{

std::string_view fallbackChangeError(std::string_view err)
{
    return err.empty() ? std::string_view("profession change failed") : err;
}

}  // namespace

FeatureProgressSync* FeatureProgressSync::getInstance()
{
    auto* p = AppContext::get().featureProgressSync();
    AXASSERT(p, "FeatureProgressSync not owned by AppContext");
    return p;
}

void FeatureProgressSync::hydrateFromCharacter(const PB::Types::CharacterInfo& character)
{
    ++m_professionChangeEpoch;
    m_professionChangeInFlight = false;

    const int32_t occupation = character.class_id();

    auto& weapons = WeaponLocalState::instance();
    weapons.loadFromServer(occupation, character);

    auto& skills = SkillLocalState::instance();
    skills.loadFromServer(character);

    auto& pets = PetLocalState::instance();
    pets.loadFromServer(character);

    AXLOGI(
        "FeatureProgressSync: hydrated armaments={} skills={} pets={} appearance={} activePet={} profession={}",
        character.armaments_size(), character.skill_slots_size(), character.pets_size(),
        character.armament_appearance_id(), character.active_pet_id(), skills.professionId());

    // First login / empty DB: push unlock-all seed so progress persists across sessions.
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
    if (skills.professionId() <= 0)
    {
        AXLOGE("FeatureProgressSync: skip skill slot sync, profession unset");
        return;
    }

    PB::Game::SkillSlotsSyncReq req;
    for (const auto& b : skills.slotBindings())
    {
        auto* slot = req.add_slots();
        slot->set_slot(static_cast<int32_t>(b.slot));
        slot->set_leaf_id(b.leafId);
    }
    req.set_profession_id(skills.professionId());
    call(req, [](const PB::Game::SkillSlotsSyncResp* resp, std::string_view err) {
        if (!resp)
        {
            AXLOGW("SkillSlotsSync failed: {}", err);
            return;
        }
        if (resp->code() != 0)
            AXLOGW("SkillSlotsSync code={} msg={}", resp->code(), resp->message());
    });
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

}  // namespace gameui
