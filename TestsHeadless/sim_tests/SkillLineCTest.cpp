#include "InputTestSupport.h"
#include "doctest.h"
#include "../support/ContentVfs.h"
#include "../support/ScopedConfigOverride.h"
#include "BuffTestSupport.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/World.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/sim/skill/SkillEntryKey.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/battle/ClipDef.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/BuffDef.h"
#include "mugen/conf/battle/SkillDef.h"
#include "mugen/conf/BattleConst.h"
#include "mugen/sim/stats/StatsComponents.h"
#include "mugen/avatar/data/AvatarAssetCache.h"

#include <algorithm>
#include <string>

using namespace mugen;
using namespace mugen::sim;

namespace
{
void loadAssets()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
}

World makeWorld(bool pvp = false)
{
    loadAssets();
    World world;
    WorldSetup setup;
    setup.seed   = 31;
    setup.mode   = WorldMode::Battle;
    setup.roomId = 2071501;
    setup.pvp  = pvp;
    const auto* room = conf::Config::instance().find<conf::RoomConfig>(2071501);
    REQUIRE(room != nullptr);
    PlayerSetup player = mugen::loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.level  = 1;
    player.camp   = 2;
    player.slot   = 0;
    player.isAi   = false;
    setup.players.push_back(player);
    setup.copyId    = 0;
    setup.aiEnabled = false;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world;
}

Entity roleByConfig(World& world, int32_t configId)
{
    Entity found;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (identity.configId == configId)
            found = entity;
    });
    return found;
}

// pressType 1 = 点按该键；其他值（旧抬起事件，sim 不处理）= 不带玩家输入的空帧。
FrameInput cmdInput(uint64_t frame, InputKey key, uint32_t pressType)
{
    if (pressType != 1)
    {
        FrameInput input;
        input.frame = frame;
        return input;
    }
    return inputtest::frameWith(frame, inputtest::tapInput(0, key));
}

int32_t findSlotIndex(const SkillBookComponent& book, SkillEntryKey slot)
{
    for (int32_t i = 0; i < static_cast<int32_t>(book.skills.size()); ++i)
    {
        const auto& skill = book.skills[static_cast<size_t>(i)];
        if (book.entries[static_cast<size_t>(skill.slot)] == slot && skill.step == 1 && skill.link == 1)
            return i;
    }
    return kNoSkill;
}

SkillEntryKey entryOf(const SkillBookComponent& book, int32_t index)
{
    const auto& skill = book.skills[static_cast<size_t>(index)];
    return book.entries[static_cast<size_t>(skill.slot)];
}

int32_t ensureSlot(SkillBookComponent& book, SkillEntryKey name, int32_t configId)
{
    int32_t found = findSlotIndex(book, name);
    if (found != kNoSkill)
        return found;
    const int32_t slotIndex = static_cast<int32_t>(book.entries.size());
    book.entries.emplace_back(name);
    SkillRuntime rt;
    rt.slot         = slotIndex;
    rt.configId     = configId;
    rt.step         = 1;
    rt.stepCount    = 1;
    rt.link         = 1;
    rt.mode         = 1;
    rt.releaseMax   = 1;
    rt.releaseCount = 1;
    rt.finally      = true;
    book.skills.push_back(rt);
    return static_cast<int32_t>(book.skills.size() - 1);
}

std::vector<conf::battle::SkillDef>& skillTable()
{
    return const_cast<std::vector<conf::battle::SkillDef>&>(conf::Config::instance().table<conf::battle::SkillDef>());
}

struct SkillDefGuard
{
    std::vector<int32_t> ids;

    ~SkillDefGuard()
    {
        auto& rows = skillTable();
        for (const int32_t id : ids)
            std::erase_if(rows, [id](const conf::battle::SkillDef& row) { return row.id == id; });
    }

    int32_t add(conf::battle::SkillDef def)
    {
        const int32_t id = def.id;
        auto& rows       = skillTable();
        const auto it    = std::lower_bound(rows.begin(), rows.end(), id,
                                             [](const conf::battle::SkillDef& row, int32_t key) { return row.id < key; });
        rows.insert(it, std::move(def));
        ids.push_back(id);
        return id;
    }
};

conf::battle::SkillDef makeTestSkill(int32_t id, const std::vector<int32_t>& clips)
{
    conf::battle::SkillDef def;
    def.id       = id;
    def.cdMs     = 100;
    def.pvpCdMs  = 100;
    def.charges  = -1;
    def.sequences.resize(clips.size());
    for (size_t i = 0; i < clips.size(); ++i)
        def.sequences[i] = {clips[i]};
    return def;
}
}  // namespace

TEST_CASE("skill crazy rejects repeated activation and keeps the attack entry")
{
    World world       = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    auto& book        = world.ecs().get<SkillBookComponent>(hero);
    auto& cast        = world.ecs().get<SkillCastComponent>(hero);
    const int32_t a   = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
    REQUIRE(a != kNoSkill);
    cast.crazy = true;
    CHECK_FALSE(skill::rules::resolveKeyPress(world, hero, InputKey::Crazy, KeyEdge::Pressed));
    bool crazyReject = false;
    for (const auto& line : world.debugLines())
        if (line.find("CrazyActive") != std::string::npos)
            crazyReject = true;
    CHECK(crazyReject);
    CHECK_FALSE(skill::rules::resolveKeyPress(world, hero, InputKey::Skill, KeyEdge::Pressed));
    bool unmapped = false;
    for (const auto& line : world.debugLines())
        if (line.find("UnmappedKey") != std::string::npos)
            unmapped = true;
    CHECK(unmapped);
    CHECK(skill::rules::resolveKeyPress(world, hero, InputKey::Attack, KeyEdge::Pressed));
    CHECK(world.ecs().get<SkillCastComponent>(hero).skill == a);
}

TEST_CASE("skill request pending hit logs a reject reason")
{
    World world       = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    world.ecs().get<HitStateComponent>(hero).pendingHitDefId = 1;
    world.tick(cmdInput(1, InputKey::Attack, 1));
    bool pendingHit = false;
    for (const auto& line : world.debugLines())
        if (line.find("PendingHit") != std::string::npos)
            pendingHit = true;
    CHECK(pendingHit);
    CHECK(world.ecs().get<SkillCastComponent>(hero).skill == kNoSkill);
}

TEST_CASE("cast rejection feedback is emitted once for a cooled down player press")
{
    World world       = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    auto& book        = world.ecs().get<SkillBookComponent>(hero);
    const int32_t attack = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
    REQUIRE(attack != kNoSkill);
    auto& runtime = book.skills[static_cast<size_t>(attack)];
    runtime.releaseCount = 0;
    runtime.cd = Fixed::fromInt(10000);

    const auto position = world.ecs().get<TransformComponent>(hero).position;
    const auto velocity = world.ecs().get<DisplacementComponent>(hero).velocity;
    const Fixed mp = world.ecs().get<HealthComponent>(hero).mp;
    const Fixed ep = world.ecs().get<HealthComponent>(hero).ep;
    size_t rejectedCount = 0;
    for (uint64_t frame = 1; frame <= 8; ++frame)
    {
        PlayerInput player = inputtest::dirInput(0, InputDirection::Neutral);
        player.held = InputKey::Attack;
        if (frame == 1)
            player.pressed = InputKey::Attack;
        world.tick(inputtest::frameWith(frame, player));

        size_t frameRejects = 0;
        for (const auto& event : world.ecs().singleton<PresentationEvents>().events)
            if (const auto* rejected = std::get_if<CastRejected>(&event.payload))
            {
                ++frameRejects;
                CHECK(rejected->key == InputKey::Attack);
                CHECK(event.entity == hero);
            }
        rejectedCount += frameRejects;
        CHECK(frameRejects == (frame == 1 ? 1u : 0u));
    }

    CHECK(rejectedCount == 1);
    CHECK(world.ecs().get<SkillCastComponent>(hero).skill == kNoSkill);
    CHECK(world.ecs().get<HealthComponent>(hero).mp == mp);
    CHECK(world.ecs().get<HealthComponent>(hero).ep == ep);
    CHECK(runtime.releaseCount == 0);
    CHECK(runtime.cd > Fixed{});
    CHECK(world.ecs().get<TransformComponent>(hero).position.x == position.x);
    CHECK(world.ecs().get<TransformComponent>(hero).position.y == position.y);
    CHECK(world.ecs().get<TransformComponent>(hero).position.z == position.z);
    CHECK(world.ecs().get<DisplacementComponent>(hero).velocity.x == velocity.x);
    CHECK(world.ecs().get<DisplacementComponent>(hero).velocity.y == velocity.y);
    CHECK(world.ecs().get<DisplacementComponent>(hero).velocity.z == velocity.z);
}

TEST_CASE("cast rejection feedback excludes non-player, held, unmapped, empty, airborne, and attacking requests")
{
    World world       = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    auto& book        = world.ecs().get<SkillBookComponent>(hero);
    const int32_t attack = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
    REQUIRE(attack != kNoSkill);
    book.commands.clear();
    for (auto& runtime : book.skills)
    {
        runtime.releaseCount = 0;
        runtime.cd = Fixed::fromInt(10000);
    }

    CHECK_FALSE(skill::rules::resolveKeyPress(world, hero, InputKey::Attack, KeyEdge::Held));
    CHECK_FALSE(skill::rules::resolveKeyPress(world, hero, InputKey::Skill, KeyEdge::Pressed));
    CHECK_FALSE(skill::rules::resolveKeyPress(world, hero, InputKey::Attack, KeyEdge::Pressed, CastSource::AiDirect));

    world.ecs().get<TransformComponent>(hero).position.y = Fixed::fromInt(1);
    CHECK_FALSE(skill::rules::resolveKeyPress(world, hero, InputKey::Attack, KeyEdge::Pressed));
    world.ecs().get<TransformComponent>(hero).position.y = Fixed{};

    world.ecs().get<RoleStateComponent>(hero).state = RoleStateId::Attack;
    CHECK_FALSE(skill::rules::resolveKeyPress(world, hero, InputKey::Attack, KeyEdge::Pressed));

    world.ecs().get<RoleStateComponent>(hero).state = RoleStateId::Idle;
    world.ecs().get<SkillCastComponent>(hero).skill = attack;
    CHECK_FALSE(skill::rules::resolveKeyPress(world, hero, InputKey::Attack, KeyEdge::Pressed));
    world.ecs().get<SkillCastComponent>(hero).skill = kNoSkill;

    REQUIRE(inputEntryKey(InputKey::Hotbar1).has_value());
    book.entries.clear();
    book.skills.clear();
    CHECK_FALSE(skill::rules::resolveKeyPress(world, hero, InputKey::Hotbar1, KeyEdge::Pressed));

    const auto& cues = world.ecs().singleton<EventQueue<CueEvent>>().items;
    CHECK(std::none_of(cues.begin(), cues.end(), [](const CueEvent& event) { return event.kind == CueKind::CastRejected; }));
}

TEST_CASE("skill crazy does not spend MP or EP")
{
    World world       = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    auto& book        = world.ecs().get<SkillBookComponent>(hero);
    int32_t index     = kNoSkill;
    const conf::battle::SkillDef* def = nullptr;
    for (int32_t i = 0; i < static_cast<int32_t>(book.skills.size()); ++i)
    {
        const auto* row = conf::Config::instance().find<conf::battle::SkillDef>(book.skills[static_cast<size_t>(i)].configId);
        if (row && (row->costMp > 0 || row->costEp > 0))
        {
            index = i;
            def   = row;
            break;
        }
    }
    REQUIRE(index != kNoSkill);
    REQUIRE(def != nullptr);
    auto& health = world.ecs().get<HealthComponent>(hero);
    health.mp  = Fixed::fromInt(100);
    health.ep  = Fixed::fromInt(1000);
    world.ecs().get<SkillCastComponent>(hero).crazy = true;
    skill::rules::beginCast(world, hero, index);
    CHECK(health.mp == Fixed::fromInt(100));
    CHECK(health.ep == Fixed::fromInt(1000));
}

TEST_CASE("skill beginCast uses pvpCd and syncs other-mode cooldown")
{
    World world       = makeWorld(true);
    const Entity hero = roleByConfig(world, 101);
    auto& book        = world.ecs().get<SkillBookComponent>(hero);
    const int32_t a   = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
    REQUIRE(a != kNoSkill);
    auto extra          = book.skills[static_cast<size_t>(a)];
    extra.mode        = 2;
    extra.releaseMax  = 2;
    extra.releaseCount = 2;
    extra.cd          = {};
    extra.timing      = false;
    book.skills.push_back(extra);
    const int32_t other = static_cast<int32_t>(book.skills.size() - 1);

    const auto* def = conf::Config::instance().find<conf::battle::SkillDef>(book.skills[static_cast<size_t>(a)].configId);
    REQUIRE(def != nullptr);
    skill::rules::beginCast(world, hero, a);
    CHECK(book.skills[static_cast<size_t>(a)].coldMaxTime == Fixed::fromInt(def->pvpCdMs));
    CHECK(book.skills[static_cast<size_t>(other)].releaseCount == 1);
    CHECK(book.skills[static_cast<size_t>(other)].coldMaxTime == book.skills[static_cast<size_t>(a)].coldMaxTime);
}

TEST_CASE("skill availability gates configured break silence disable and crazy")
{
    World world       = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    auto& book        = world.ecs().get<SkillBookComponent>(hero);
    const int32_t a   = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
    REQUIRE(a != kNoSkill);
    const int32_t sampleId = book.skills[static_cast<size_t>(a)].configId;
    const int32_t l        = ensureSlot(book, SkillEntryKey{SkillEntryKind::Hotbar, 9}, sampleId);
    const int32_t e        = ensureSlot(book, basicActionKey(conf::EnumBasicAction::Crazy), sampleId);
    auto& state            = world.ecs().get<RoleStateComponent>(hero);
    auto& flags            = world.ecs().get<StatusFlagsComponent>(hero);
    auto& cast             = world.ecs().get<SkillCastComponent>(hero);

    state.state = RoleStateId::Hit;
    CHECK(skill::rules::queryCastAvailability(world, hero, a, CastSource::PlayerKey) == skill::rules::CastAvailability::HitRestricted);
    CHECK(skill::rules::queryCastAvailability(world, hero, l, CastSource::PlayerKey) == skill::rules::CastAvailability::HitRestricted);
    test::ScopedConfigOverride leafOverride(conf::Config::instance().getById<conf::SkillLeafConfig>(book.skills[static_cast<size_t>(a)].leafId));
    auto& leaf = leafOverride.value();
    const bool savedCastWhileHit = leaf.castWhileHit;
    leaf.castWhileHit = true;
    book.skills[static_cast<size_t>(l)].leafId = leaf.id;
    CHECK(skill::rules::queryCastAvailability(world, hero, l, CastSource::PlayerKey) == skill::rules::CastAvailability::Ok);
    state.state = RoleStateId::GetUp;
    CHECK(skill::rules::queryCastAvailability(world, hero, l, CastSource::PlayerKey) == skill::rules::CastAvailability::CannotBreak);
    leaf.castWhileHit = savedCastWhileHit;
    state.state = RoleStateId::Idle;
    CHECK(skill::rules::queryCastAvailability(world, hero, a, CastSource::PlayerKey) == skill::rules::CastAvailability::Ok);

    flags.add(mugen::ExtraState::Silence);
    CHECK(skill::rules::queryCastAvailability(world, hero, a, CastSource::PlayerKey) == skill::rules::CastAvailability::Silenced);
    flags.remove(mugen::ExtraState::Silence);

    SkillMod disable;
    disable.field = conf::battle::SkillModField::DisableSlot;
    disable.scope = conf::battle::SkillScope::Slots;
    disable.target = entryOf(book, a);
    disable.value = Fixed::fromInt(1);
    book.mods.push_back(disable);
    CHECK(skill::rules::queryCastAvailability(world, hero, a, CastSource::PlayerKey) == skill::rules::CastAvailability::SlotDisabled);
    book.mods.clear();
    CHECK(skill::rules::queryCastAvailability(world, hero, a, CastSource::PlayerKey) == skill::rules::CastAvailability::Ok);

    cast.crazy = true;
    CHECK(skill::rules::queryCastAvailability(world, hero, e, CastSource::PlayerKey) == skill::rules::CastAvailability::CrazyActive);
    cast.crazy = false;
}

TEST_CASE("skill castWhileHit breaks Hit from another hotbar position")
{
    World world       = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    auto& book        = world.ecs().get<SkillBookComponent>(hero);
    const int32_t a   = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
    REQUIRE(a != kNoSkill);
    const int32_t l   = ensureSlot(book, SkillEntryKey{SkillEntryKind::Hotbar, 2}, book.skills[static_cast<size_t>(a)].configId);
    test::ScopedConfigOverride leafOverride(conf::Config::instance().getById<conf::SkillLeafConfig>(book.skills[static_cast<size_t>(a)].leafId));
    auto& leaf = leafOverride.value();
    leaf.castWhileHit = true;
    book.skills[static_cast<size_t>(l)].leafId = leaf.id;
    auto& state                 = world.ecs().get<RoleStateComponent>(hero);
    auto& hit                   = world.ecs().get<HitStateComponent>(hero);
    state.state               = RoleStateId::Hit;
    hit.pendingHitDefId       = 0;
    hit.animationEnd          = false;
    world.tick(cmdInput(1, InputKey::Hotbar2, 1));
    CHECK(world.ecs().get<RoleStateComponent>(hero).state == RoleStateId::Attack);
    const auto& cast = world.ecs().get<SkillCastComponent>(hero);
    REQUIRE(cast.skill != kNoSkill);
    CHECK(entryOf(world.ecs().get<SkillBookComponent>(hero), cast.skill) == SkillEntryKey{SkillEntryKind::Hotbar, 2});
}

TEST_CASE("skill basic dodge evades without invincible gate")
{
    World world       = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    auto& book        = world.ecs().get<SkillBookComponent>(hero);
    const int32_t a   = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
    REQUIRE(a != kNoSkill);
    const int32_t f   = ensureSlot(book, basicActionKey(conf::EnumBasicAction::Dodge), book.skills[static_cast<size_t>(a)].configId);
    world.ecs().get<SkillCastComponent>(hero).skill = f;
    CHECK(skill::rules::isDodging(world, hero));

    int32_t effectId = 0;
    const auto& effects = conf::Config::instance().table<conf::battle::EffectDef>();
    REQUIRE_FALSE(effects.empty());
    for (const auto& row : effects)
    {
        if (row.id > 0 && row.hitId > 0)
        {
            effectId = row.id;
            break;
        }
    }
    REQUIRE(effectId > 0);

    const Entity attacker = buff_test::spawnActor(world, 1, 8, 2);
    const Entity effect   = world.ecs().create();
    IdentityComponent effectIdn;
    effectIdn.kind     = SpawnKind::Effect;
    effectIdn.configId = effectId;
    effectIdn.camp     = EntityCamp::Enemy;
    world.ecs().add(effect, effectIdn);
    EffectInfoComponent info;
    info.configId = effectId;
    info.owner    = attacker;
    world.ecs().add(effect, info);
    world.ecs().add(effect, HitTrackerComponent{});

    ContactEvent contact;
    contact.a     = effect;
    contact.b     = hero;
    contact.phase = ContactPhase::Began;
    world.ecs().singleton<EventQueue<ContactEvent>>().push(contact);
    runCombat(world);

    bool evaded = false;
    for (const auto& event : world.ecs().singleton<EventQueue<HitEvent>>().items)
        if (event.target == hero && event.result == HitResult::Evade)
            evaded = true;
    CHECK(evaded);
}

TEST_CASE("skill direction selects relative action sequence column")
{
    World world = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    const auto& clips = conf::Config::instance().table<conf::battle::ClipDef>();
    REQUIRE(clips.size() >= 5);

    SkillDefGuard defs;
    std::vector<int32_t> clipIds;
    for (size_t i = 0; i < 5; ++i)
        clipIds.push_back(clips[i].id);
    const int32_t skillId = 99030001;
    defs.add(makeTestSkill(skillId, clipIds));

    auto& book = world.ecs().get<SkillBookComponent>(hero);
    const int32_t index = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
    REQUIRE(index != kNoSkill);
    book.skills[static_cast<size_t>(index)].configId = skillId;
    auto& intent = world.ecs().get<IntentComponent>(hero);
    auto& transform = world.ecs().get<TransformComponent>(hero);
    intent.castSource = CastSource::PlayerKey;
    transform.towardX = 1;
    intent.move.quadrant = ControlQuadrant::UpRight;
    intent.move.angle = 45000;
    skill::rules::beginCast(world, hero, index);
    CHECK(world.ecs().get<ActionTimelineComponent>(hero).clips.front() == clipIds[1]);

    skill::rules::forceInterrupt(world, hero);
    transform.towardX = -1;
    intent.move.quadrant = ControlQuadrant::DownRight;
    intent.move.angle = 45000;
    skill::rules::beginCast(world, hero, index);
    CHECK(world.ecs().get<ActionTimelineComponent>(hero).clips.front() == clipIds[2]);

    skill::rules::forceInterrupt(world, hero);
    transform.towardX = 1;
    intent.move.quadrant = ControlQuadrant::UpLeft;
    intent.move.angle = 90000;
    skill::rules::beginCast(world, hero, index);
    CHECK(world.ecs().get<ActionTimelineComponent>(hero).clips.front() == clipIds[3]);

    skill::rules::forceInterrupt(world, hero);
    intent.move.quadrant = ControlQuadrant::DownRight;
    intent.move.angle = 90000;
    skill::rules::beginCast(world, hero, index);
    CHECK(world.ecs().get<ActionTimelineComponent>(hero).clips.front() == clipIds[4]);
}

TEST_CASE("skill missing direction column falls back to the first sequence")
{
    World world = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    const auto& clips = conf::Config::instance().table<conf::battle::ClipDef>();
    REQUIRE_FALSE(clips.empty());

    SkillDefGuard defs;
    const int32_t skillId = 99030003;
    defs.add(makeTestSkill(skillId, {clips.front().id}));

    auto& book = world.ecs().get<SkillBookComponent>(hero);
    const int32_t index = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
    REQUIRE(index != kNoSkill);
    book.skills[static_cast<size_t>(index)].configId = skillId;
    auto& intent = world.ecs().get<IntentComponent>(hero);
    auto& transform = world.ecs().get<TransformComponent>(hero);
    intent.castSource = CastSource::PlayerKey;
    transform.towardX = 1;
    intent.move.quadrant = ControlQuadrant::UpLeft;
    intent.move.angle = 90000;
    skill::rules::beginCast(world, hero, index);
    const auto& timeline = world.ecs().get<ActionTimelineComponent>(hero);
    REQUIRE_FALSE(timeline.clips.empty());
    CHECK(timeline.clips.front() == clips.front().id);
    CHECK(world.ecs().get<SkillCastComponent>(hero).skill == index);
    runRoleFsm(world);
    CHECK(world.ecs().get<RoleStateComponent>(hero).state == RoleStateId::Attack);

    skill::rules::forceInterrupt(world, hero);
    intent.move.quadrant = ControlQuadrant::UpRight;
    intent.move.angle = 45000;
    skill::rules::beginCast(world, hero, index);
    CHECK(world.ecs().get<ActionTimelineComponent>(hero).clips.front() == clips.front().id);
    runRoleFsm(world);
    CHECK(world.ecs().get<RoleStateComponent>(hero).state == RoleStateId::Attack);
}

TEST_CASE("skill AI keeps the default action sequence column")
{
    World world = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    const auto& clips = conf::Config::instance().table<conf::battle::ClipDef>();
    REQUIRE(clips.size() >= 5);

    SkillDefGuard defs;
    std::vector<int32_t> clipIds;
    for (size_t i = 0; i < 5; ++i)
        clipIds.push_back(clips[i].id);
    const int32_t skillId = 99030002;
    defs.add(makeTestSkill(skillId, clipIds));

    auto& book = world.ecs().get<SkillBookComponent>(hero);
    const int32_t index = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
    REQUIRE(index != kNoSkill);
    book.skills[static_cast<size_t>(index)].configId = skillId;
    auto& intent = world.ecs().get<IntentComponent>(hero);
    intent.castSource = CastSource::AiDirect;
    intent.move.quadrant = ControlQuadrant::DownLeft;
    intent.move.angle = 45000;
    skill::rules::beginCast(world, hero, index);
    CHECK(world.ecs().get<ActionTimelineComponent>(hero).clips.front() == clipIds[0]);
}

TEST_CASE("skill availability and deduction use the scaled MP cost")
{
    World world = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    const auto& clips = conf::Config::instance().table<conf::battle::ClipDef>();
    REQUIRE_FALSE(clips.empty());

    SkillDefGuard defs;
    const int32_t skillId = 99030003;
    auto def = makeTestSkill(skillId, {clips.front().id});
    def.costMp = 10;
    defs.add(std::move(def));

    auto& book = world.ecs().get<SkillBookComponent>(hero);
    const int32_t index = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
    REQUIRE(index != kNoSkill);
    book.skills[static_cast<size_t>(index)].configId = skillId;
    SkillMod scale;
    scale.field = conf::battle::SkillModField::MpCostScale;
    scale.scope = conf::battle::SkillScope::All;
    scale.value = Fixed::fromInt(1);
    book.mods.push_back(scale);

    auto& health = world.ecs().get<HealthComponent>(hero);
    health.mp = Fixed::fromInt(10);
    CHECK(skill::rules::queryCastAvailability(world, hero, index, CastSource::PlayerKey) == skill::rules::CastAvailability::InsufficientMp);
    health.mp = Fixed::fromInt(25);
    REQUIRE(skill::rules::queryCastAvailability(world, hero, index, CastSource::PlayerKey) == skill::rules::CastAvailability::Ok);
    skill::rules::beginCast(world, hero, index);
    CHECK(health.mp == Fixed::fromInt(5));
}

TEST_CASE("skill cooldown and MP modifiers honor their skill scope")
{
    World world = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    const auto& clips = conf::Config::instance().table<conf::battle::ClipDef>();
    REQUIRE_FALSE(clips.empty());

    SkillDefGuard defs;
    const int32_t skillId = 99030004;
    auto def = makeTestSkill(skillId, {clips.front().id});
    def.costMp = 10;
    defs.add(std::move(def));

    auto& book = world.ecs().get<SkillBookComponent>(hero);
    const int32_t index = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
    REQUIRE(index != kNoSkill);
    book.skills[static_cast<size_t>(index)].configId = skillId;
    const int32_t otherSlot = ensureSlot(book, SkillEntryKey{SkillEntryKind::Hotbar, 1}, skillId);
    REQUIRE(otherSlot != kNoSkill);
    const int32_t excludedSlot = book.skills[static_cast<size_t>(otherSlot)].slot;
    SkillMod scale;
    scale.field = conf::battle::SkillModField::CdScale;
    scale.scope = conf::battle::SkillScope::Slots;
    scale.target = book.entries[static_cast<size_t>(excludedSlot)];
    scale.value = Fixed::fromInt(1);
    book.mods.push_back(scale);
    SkillMod mpScale = scale;
    mpScale.field = conf::battle::SkillModField::MpCostScale;
    book.mods.push_back(mpScale);

    auto& health = world.ecs().get<HealthComponent>(hero);
    health.mp = Fixed::fromInt(10);
    REQUIRE(skill::rules::queryCastAvailability(world, hero, index, CastSource::PlayerKey) == skill::rules::CastAvailability::Ok);
    skill::rules::beginCast(world, hero, index);
    CHECK(book.skills[static_cast<size_t>(index)].coldMaxTime == Fixed::fromInt(100));
    CHECK(health.mp == Fixed{});
}

TEST_CASE("skill MP cost adds skill and entity scales")
{
    World world = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    const auto& clips = conf::Config::instance().table<conf::battle::ClipDef>();
    REQUIRE_FALSE(clips.empty());

    SkillDefGuard defs;
    const int32_t skillId = 99030005;
    auto def = makeTestSkill(skillId, {clips.front().id});
    def.costMp = 10;
    defs.add(std::move(def));

    auto& book = world.ecs().get<SkillBookComponent>(hero);
    const int32_t index = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
    REQUIRE(index != kNoSkill);
    book.skills[static_cast<size_t>(index)].configId = skillId;
    SkillMod skillScale;
    skillScale.field = conf::battle::SkillModField::MpCostScale;
    skillScale.scope = conf::battle::SkillScope::All;
    skillScale.value = Fixed::fromInt(1);
    book.mods.push_back(skillScale);

    StatMod entityScale;
    entityScale.stat  = static_cast<int32_t>(conf::battle::BuffStat::MpCostScale);
    entityScale.value = "0.5"_fx;
    world.ecs().get<StatsComponent>(hero).mods.push_back(entityScale);

    auto& health = world.ecs().get<HealthComponent>(hero);
    health.mp = Fixed::fromInt(24);
    CHECK(skill::rules::queryCastAvailability(world, hero, index, CastSource::PlayerKey) ==
          skill::rules::CastAvailability::InsufficientMp);
    health.mp = Fixed::fromInt(25);
    REQUIRE(skill::rules::queryCastAvailability(world, hero, index, CastSource::PlayerKey) == skill::rules::CastAvailability::Ok);
    skill::rules::beginCast(world, hero, index);
    CHECK(health.mp == Fixed{});
}

TEST_CASE("skill MP cost applies link rate when link is greater than 1")
{
    World world = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    const auto& clips = conf::Config::instance().table<conf::battle::ClipDef>();
    REQUIRE_FALSE(clips.empty());

    SkillDefGuard defs;
    const int32_t skillId = 99030006;
    auto def = makeTestSkill(skillId, {clips.front().id});
    def.costMp = 10;
    defs.add(std::move(def));

    auto& book = world.ecs().get<SkillBookComponent>(hero);
    const int32_t index = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
    REQUIRE(index != kNoSkill);
    book.skills[static_cast<size_t>(index)].configId = skillId;
    book.skills[static_cast<size_t>(index)].link     = 2;

    auto& health = world.ecs().get<HealthComponent>(hero);
    const Fixed cost = Fixed::fromInt(10) * conf::kLinkSkillMpRate;
    health.mp        = cost - Fixed::fromRaw(1);
    CHECK(skill::rules::queryCastAvailability(world, hero, index, CastSource::PlayerKey) ==
          skill::rules::CastAvailability::InsufficientMp);
    health.mp = Fixed::fromInt(10);
    REQUIRE(skill::rules::queryCastAvailability(world, hero, index, CastSource::PlayerKey) == skill::rules::CastAvailability::Ok);
    skill::rules::beginCast(world, hero, index);
    CHECK(health.mp == Fixed::fromInt(10) - cost);
}

TEST_CASE("skill EP cost multiplies scales and adds EpPlus")
{
    World world = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    const auto& clips = conf::Config::instance().table<conf::battle::ClipDef>();
    REQUIRE_FALSE(clips.empty());

    SkillDefGuard defs;
    const int32_t skillId = 99030007;
    auto def = makeTestSkill(skillId, {clips.front().id});
    def.costEp = 10;
    defs.add(std::move(def));

    auto& book = world.ecs().get<SkillBookComponent>(hero);
    const int32_t index = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
    REQUIRE(index != kNoSkill);
    book.skills[static_cast<size_t>(index)].configId = skillId;
    SkillMod plus;
    plus.field = conf::battle::SkillModField::EpPlus;
    plus.scope = conf::battle::SkillScope::All;
    plus.value = Fixed::fromInt(5);
    book.mods.push_back(plus);

    StatMod entityScale;
    entityScale.stat  = static_cast<int32_t>(conf::battle::BuffStat::EpCostScale);
    entityScale.value = Fixed::fromInt(1);
    world.ecs().get<StatsComponent>(hero).mods.push_back(entityScale);

    auto& health = world.ecs().get<HealthComponent>(hero);
    health.mp = Fixed::fromInt(0);
    health.ep = Fixed::fromInt(24);
    CHECK(skill::rules::queryCastAvailability(world, hero, index, CastSource::PlayerKey) ==
          skill::rules::CastAvailability::InsufficientEp);
    health.ep = Fixed::fromInt(25);
    REQUIRE(skill::rules::queryCastAvailability(world, hero, index, CastSource::PlayerKey) == skill::rules::CastAvailability::Ok);
    skill::rules::beginCast(world, hero, index);
    CHECK(health.ep == Fixed{});
}

TEST_CASE("skill EP plus on zero base cost is gated and deducted")
{
    World world = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    const auto& clips = conf::Config::instance().table<conf::battle::ClipDef>();
    REQUIRE_FALSE(clips.empty());

    SkillDefGuard defs;
    const int32_t skillId = 99030008;
    auto def = makeTestSkill(skillId, {clips.front().id});
    def.costEp = 0;
    defs.add(std::move(def));

    auto& book = world.ecs().get<SkillBookComponent>(hero);
    const int32_t index = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
    REQUIRE(index != kNoSkill);
    book.skills[static_cast<size_t>(index)].configId = skillId;
    SkillMod plus;
    plus.field = conf::battle::SkillModField::EpPlus;
    plus.scope = conf::battle::SkillScope::All;
    plus.value = Fixed::fromInt(5);
    book.mods.push_back(plus);

    auto& health = world.ecs().get<HealthComponent>(hero);
    health.mp = Fixed{};
    health.ep = Fixed::fromInt(4);
    CHECK(skill::rules::queryCastAvailability(world, hero, index, CastSource::PlayerKey) ==
          skill::rules::CastAvailability::InsufficientEp);
    health.ep = Fixed::fromInt(5);
    REQUIRE(skill::rules::queryCastAvailability(world, hero, index, CastSource::PlayerKey) == skill::rules::CastAvailability::Ok);
    skill::rules::beginCast(world, hero, index);
    CHECK(health.ep == Fixed{});
}
