#include "InputTestSupport.h"
#include "doctest.h"
#include "../support/ContentVfs.h"
#include "../support/ScopedConfigOverride.h"
#include "BuffTestSupport.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/World.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/sim/skill/SkillEntryKey.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/battle/ClipDef.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/HitDef.h"
#include "mugen/conf/battle/AiDef.h"
#include "mugen/conf/battle/RoleDef.h"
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

struct AiDefGuard
{
    // 测试添加的 AI 配置行 id。
    std::vector<int32_t> ids;

    // 删除测试插入的 AI 配置，保持全局配置表不变。
    ~AiDefGuard()
    {
        auto& rows = const_cast<std::vector<conf::battle::AiDef>&>(
            conf::Config::instance().table<conf::battle::AiDef>());
        for (const int32_t id : ids)
            std::erase_if(rows, [id](const conf::battle::AiDef& row) { return row.id == id; });
    }

    // 按配置表排序规则插入临时 AI 配置。
    int32_t add(conf::battle::AiDef def)
    {
        const int32_t id = def.id;
        auto& rows = const_cast<std::vector<conf::battle::AiDef>&>(
            conf::Config::instance().table<conf::battle::AiDef>());
        const auto it = std::lower_bound(rows.begin(), rows.end(), id,
                                         [](const conf::battle::AiDef& row, int32_t key) { return row.id < key; });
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

// 通过生产入口装配测试特效，保留完整生命周期组件。
Entity addEffect(World& world, Entity owner, int32_t configId)
{
    const auto& transform = world.ecs().get<TransformComponent>(owner);
    SpawnRequest request;
    request.kind     = SpawnKind::Effect;
    request.configId = configId;
    request.owner    = owner;
    request.position = transform.position;
    request.vectorX  = transform.vectorX;
    return life::rules::materialize(world, request, SpawnStage::RoleTimeline);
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
    REQUIRE(cast.skill != kNoSkill);
    const auto& selectedAttack = book.skills[static_cast<size_t>(cast.skill)];
    CHECK(book.entries[static_cast<size_t>(selectedAttack.slot)] == basicActionKey(conf::EnumBasicAction::Attack));
    CHECK(selectedAttack.mode == 2);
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

TEST_CASE("skill basic dodge follows conditional invincibility and must-hit gates")
{
    bool invincible = true;
    bool mustHit = false;
    bool extraControl = true;
    SUBCASE("invincible Dodge evades a non-must hit") {}
    SUBCASE("Dodge without invincibility takes an accepted hit") { invincible = false; }
    SUBCASE("must hit bypasses invincible Dodge") { mustHit = true; }
    SUBCASE("extra control bypasses the invincible gate") { extraControl = false; }
    World world       = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    auto& book        = world.ecs().get<SkillBookComponent>(hero);
    const int32_t a   = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
    REQUIRE(a != kNoSkill);
    const int32_t f   = ensureSlot(book, basicActionKey(conf::EnumBasicAction::Dodge), book.skills[static_cast<size_t>(a)].configId);
    world.ecs().get<SkillCastComponent>(hero).skill = f;
    CHECK(skill::rules::isDodging(world, hero));
    world.ecs().get<StatsComponent>(hero).base[static_cast<size_t>(StatId::Hp)] = "1000000"_fx;
    world.ecs().get<HealthComponent>(hero).maxHp = world.ecs().get<StatsComponent>(hero).maxHp();
    world.ecs().get<HealthComponent>(hero).hp = world.ecs().get<HealthComponent>(hero).maxHp;

    test::ScopedConfigOverride effectRow(conf::Config::instance().get<conf::battle::EffectDef>(103930));
    test::ScopedConfigOverride hitRow(conf::Config::instance().get<conf::battle::HitDef>(100400));
    effectRow.value() = conf::battle::EffectDef{};
    effectRow.value().id = 103930;
    effectRow.value().hitId = 100400;
    effectRow.value().hitTarget = static_cast<int32_t>(conf::battle::EffectHitTarget::Enemy);
    effectRow.value().hitExtraControl = {extraControl ? 0 : 1, 0};
    hitRow.value() = conf::battle::HitDef{};
    hitRow.value().id = 100400;
    hitRow.value().hitMust = mustHit ? 1 : 0;
    hitRow.value().hitCounts = -1;
    hitRow.value().hitInterval = -1;
    hitRow.value().hitCondition = -1;
    hitRow.value().hurtRate = "1"_fx;
    if (invincible)
        world.ecs().get<StatusFlagsComponent>(hero).add(ExtraState::Invincible);
    const Entity attacker = buff_test::spawnActor(world, 1, 8, 2);
    SpawnRequest request;
    request.kind = SpawnKind::Effect;
    request.configId = effectRow.value().id;
    request.owner = attacker;
    const Entity effect = life::rules::materialize(world, request, SpawnStage::Combat);
    DrawPolicy policy;
    policy.dodge = "100"_fx;
    world.setDrawPolicy(&policy);
    const Fixed hp = world.ecs().get<HealthComponent>(hero).hp;

    ContactEvent contact;
    contact.a     = effect;
    contact.b     = hero;
    contact.phase = ContactPhase::Began;
    world.ecs().singleton<EventQueue<ContactEvent>>().push(contact);
    runCombat(world);

    const bool evaded = invincible && extraControl && !mustHit;
    const auto& hits = world.ecs().singleton<EventQueue<HitEvent>>().items;
    REQUIRE(hits.size() == 1);
    CHECK(hits.front().target == hero);
    CHECK(hits.front().result == (evaded ? HitResult::Evade : HitResult::Hit));
    CHECK((world.ecs().get<HealthComponent>(hero).hp < hp) == !evaded);
    CHECK(skill::rules::isDodging(world, hero) == evaded);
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

TEST_CASE("run cancel acceptance follows sorder and clears a queued skill")
{
    World world = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    auto& book = world.ecs().get<SkillBookComponent>(hero);
    const int32_t attack = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
    const int32_t dodge = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Dodge));
    REQUIRE(attack != kNoSkill);
    REQUIRE(dodge != kNoSkill);
    auto& cast = world.ecs().get<SkillCastComponent>(hero);
    auto& state = world.ecs().get<RoleStateComponent>(hero);
    auto& intent = world.ecs().get<IntentComponent>(hero);
    state.state = RoleStateId::Attack;
    cast.skill = attack;
    intent.move.mode = MoveMode::Run;
    auto& def = const_cast<conf::battle::SkillDef&>(
        conf::Config::instance().getById<conf::battle::SkillDef>(book.skills[static_cast<size_t>(attack)].configId));
    test::ScopedConfigOverride defOverride(def);

    defOverride.value().sorder = 30;
    cast.allowInterrupt = false;
    cast.nextSkill = dodge;
    runSkillRequest(world);
    CHECK(cast.nextRun);
    CHECK(cast.nextSkill == kNoSkill);

    cast.nextRun = false;
    cast.nextSkill = dodge;
    defOverride.value().sorder = 31;
    defOverride.value().sorderControl = {1};
    cast.allowInterrupt = false;
    runSkillRequest(world);
    CHECK_FALSE(cast.nextRun);
    CHECK(cast.nextSkill == dodge);

    cast.nextSkill = dodge;
    cast.allowInterrupt = true;
    runSkillRequest(world);
    CHECK(cast.nextRun);
    CHECK(cast.nextSkill == kNoSkill);

    cast.nextRun = false;
    cast.nextSkill = dodge;
    intent.move.mode = MoveMode::None;
    world.ecs().get<PlayerInputStateComponent>(hero).direction = InputDirection::Left;
    runSkillRequest(world);
    CHECK(cast.nextRun);
    CHECK(cast.nextSkill == kNoSkill);

    cast.nextRun = false;
    cast.nextSkill = dodge;
    intent.move.mode = MoveMode::Run;
    defOverride.value().sorderControl.clear();
    runSkillRequest(world);
    CHECK_FALSE(cast.nextRun);
    CHECK(cast.nextSkill == dodge);
}

TEST_CASE("run cancel opens strictly and is consumed by normal and extra windows")
{
    loadAssets();
    const auto& clipRows = conf::Config::instance().table<conf::battle::ClipDef>();
    REQUIRE_FALSE(clipRows.empty());
    const int32_t clipId = clipRows.front().id;
    const int32_t skillId = 99031001;
    SkillDefGuard defs;
    auto skillDef = makeTestSkill(skillId, {clipId});
    skillDef.sorder = 30;
    defs.add(std::move(skillDef));

    for (const bool extraWindow : {false, true})
    {
        World world = makeWorld();
        const Entity hero = roleByConfig(world, 101);
        world.ecs().singleton<WorldClock>().frame = 1;
        auto& book = world.ecs().get<SkillBookComponent>(hero);
        const int32_t attack = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
        REQUIRE(attack != kNoSkill);
        book.skills[static_cast<size_t>(attack)].configId = skillId;
        auto& clip = const_cast<conf::battle::ClipDef&>(clipRows.front());
        test::ScopedConfigOverride clipOverride(clip);
        clipOverride.value().rate = Fixed::fromInt(1);
        clipOverride.value().loops = Fixed::fromInt(-1);
        clipOverride.value().displacementId = -1;
        clipOverride.value().cancel.normalFrame = extraWindow ? -1 : 1;
        clipOverride.value().cancel.extraFrame = extraWindow ? 1 : -1;

        skill::rules::beginCast(world, hero, attack);
        world.ecs().get<RoleStateComponent>(hero).state = RoleStateId::Attack;
        auto& cast = world.ecs().get<SkillCastComponent>(hero);
        cast.nextRun = true;
        world.ecs().get<IntentComponent>(hero).move.mode = MoveMode::Run;
        auto& timeline = world.ecs().get<ActionTimelineComponent>(hero);
        timeline.deferAdvance = false;
        const Fixed dt = world.ecs().singleton<WorldClock>().dtMs;
        const Fixed threshold = Fixed::fromInt(1000) * kLogicDtSec * Fixed::fromInt(1);
        timeline.clipMs = threshold - dt;
        runTimelineRoles(world);
        CHECK(cast.skill == attack);
        CHECK_FALSE(cast.switched);
        if (extraWindow)
            CHECK_FALSE(cast.allowExtraInterrupt);
        else
            CHECK_FALSE(cast.allowInterrupt);

        timeline.clipMs = threshold - dt + Fixed::fromRaw(1);
        runTimelineRoles(world);
        CHECK(cast.skill == kNoSkill);
        CHECK(timeline.finished);
        runRoleFsm(world);
        CHECK(world.ecs().get<RoleStateComponent>(hero).state == RoleStateId::Run);
        CHECK_FALSE(cast.nextRun);
    }
}

TEST_CASE("normal and extra Run windows remain consumable on later ticks before action end")
{
    loadAssets();
    const auto& clipRows = conf::Config::instance().table<conf::battle::ClipDef>();
    REQUIRE_FALSE(clipRows.empty());
    const int32_t clipId = clipRows.front().id;
    constexpr int32_t skillId = 99031031;
    SkillDefGuard defs;
    auto skillDef = makeTestSkill(skillId, {clipId});
    skillDef.sorder = 30;
    defs.add(std::move(skillDef));

    for (const bool extraWindow : {false, true})
    {
        CAPTURE(extraWindow);
        World world = makeWorld();
        const Entity hero = roleByConfig(world, 101);
        auto& clock = world.ecs().singleton<WorldClock>();
        clock.frame = 1;
        auto& book = world.ecs().get<SkillBookComponent>(hero);
        const int32_t attack = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
        REQUIRE(attack != kNoSkill);
        book.skills[static_cast<size_t>(attack)].configId = skillId;
        auto& clip = const_cast<conf::battle::ClipDef&>(clipRows.front());
        test::ScopedConfigOverride clipOverride(clip);
        clipOverride.value().rate = Fixed::fromInt(1);
        clipOverride.value().loops = Fixed::fromInt(-1);
        clipOverride.value().tailDelayMs = 0;
        clipOverride.value().displacementId = -1;
        clipOverride.value().cancel.normalFrame = extraWindow ? -1 : 1;
        clipOverride.value().cancel.extraFrame = extraWindow ? 1 : -1;

        skill::rules::beginCast(world, hero, attack);
        world.ecs().get<RoleStateComponent>(hero).state = RoleStateId::Attack;
        auto& cast = world.ecs().get<SkillCastComponent>(hero);
        REQUIRE(cast.nextSkill == kNoSkill);
        REQUIRE_FALSE(cast.nextRun);
        auto& timeline = world.ecs().get<ActionTimelineComponent>(hero);
        timeline.deferAdvance = false;
        const Fixed threshold = Fixed::fromInt(1000) * kLogicDtSec;
        timeline.clipMs = threshold - clock.dtMs + Fixed::fromRaw(1);

        for (uint64_t frame = 1; frame <= 3; ++frame)
        {
            clock.frame = frame;
            runTimelineRoles(world);
            CHECK(cast.skill == attack);
            CHECK(cast.allowInterrupt == !extraWindow);
            CHECK(cast.allowExtraInterrupt == extraWindow);
            CHECK_FALSE(cast.nextRun);
            CHECK_FALSE(timeline.finished);
            CHECK_FALSE(timeline.animationEnd);
            CHECK(timeline.clipMs > threshold);
        }

        clock.frame = 4;
        cast.nextRun = true;
        world.ecs().get<IntentComponent>(hero).move.mode = MoveMode::Run;
        runTimelineRoles(world);
        CHECK(cast.skill == kNoSkill);
        CHECK(timeline.finished);
        runRoleFsm(world);
        CHECK(world.ecs().get<RoleStateComponent>(hero).state == RoleStateId::Run);
        CHECK_FALSE(cast.nextRun);
    }
}

TEST_CASE("normal and extra Run windows at frame -1 leave pending Run unconsumed")
{
    loadAssets();
    const auto& clipRows = conf::Config::instance().table<conf::battle::ClipDef>();
    REQUIRE_FALSE(clipRows.empty());
    const int32_t clipId = clipRows.front().id;
    constexpr int32_t skillId = 99031032;
    SkillDefGuard defs;
    auto skillDef = makeTestSkill(skillId, {clipId});
    skillDef.sorder = 30;
    defs.add(std::move(skillDef));

    World world = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    auto& clock = world.ecs().singleton<WorldClock>();
    clock.frame = 1;
    auto& book = world.ecs().get<SkillBookComponent>(hero);
    const int32_t attack = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
    REQUIRE(attack != kNoSkill);
    book.skills[static_cast<size_t>(attack)].configId = skillId;
    auto& clip = const_cast<conf::battle::ClipDef&>(clipRows.front());
    test::ScopedConfigOverride clipOverride(clip);
    clipOverride.value().rate = Fixed::fromInt(1);
    clipOverride.value().loops = Fixed::fromInt(-1);
    clipOverride.value().tailDelayMs = 0;
    clipOverride.value().displacementId = -1;
    clipOverride.value().cancel.normalFrame = -1;
    clipOverride.value().cancel.extraFrame = -1;

    skill::rules::beginCast(world, hero, attack);
    world.ecs().get<RoleStateComponent>(hero).state = RoleStateId::Attack;
    auto& cast = world.ecs().get<SkillCastComponent>(hero);
    REQUIRE(cast.nextSkill == kNoSkill);
    cast.nextRun = true;
    world.ecs().get<IntentComponent>(hero).move.mode = MoveMode::Run;
    auto& timeline = world.ecs().get<ActionTimelineComponent>(hero);
    timeline.deferAdvance = false;
    timeline.clipMs = Fixed::fromInt(1000);

    for (uint64_t frame = 1; frame <= 3; ++frame)
    {
        clock.frame = frame;
        const Fixed previousMs = timeline.clipMs;
        runTimelineRoles(world);
        CHECK(timeline.clipMs > previousMs);
        CHECK(cast.skill == attack);
        CHECK(cast.nextRun);
        CHECK_FALSE(cast.allowInterrupt);
        CHECK_FALSE(cast.allowExtraInterrupt);
        CHECK_FALSE(cast.switched);
        CHECK_FALSE(timeline.finished);
        CHECK_FALSE(timeline.animationEnd);
    }
}

TEST_CASE("queued skill blocks Run in normal and extra windows and survives snapshot")
{
    loadAssets();
    const auto& clipRows = conf::Config::instance().table<conf::battle::ClipDef>();
    REQUIRE_FALSE(clipRows.empty());
    const int32_t clipId = clipRows.front().id;
    constexpr int32_t queuedRunTestId = 99031021;
    SkillDefGuard defs;
    auto attackDef = makeTestSkill(queuedRunTestId, {clipId});
    attackDef.sorder = 30;
    defs.add(std::move(attackDef));

    auto& clip = const_cast<conf::battle::ClipDef&>(clipRows.front());
    test::ScopedConfigOverride clipOverride(clip);
    clipOverride.value().rate = Fixed::fromInt(1);
    clipOverride.value().loops = Fixed::fromInt(-1);
    clipOverride.value().displacementId = -1;

    for (const bool extraWindow : {false, true})
    {
        World world = makeWorld();
        const Entity hero = roleByConfig(world, 101);
        world.ecs().singleton<WorldClock>().frame = 1;
        auto& book = world.ecs().get<SkillBookComponent>(hero);
        const int32_t attack = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Attack));
        const int32_t dodge = findSlotIndex(book, basicActionKey(conf::EnumBasicAction::Dodge));
        REQUIRE(attack != kNoSkill);
        REQUIRE(dodge != kNoSkill);
        book.skills[static_cast<size_t>(attack)].configId = queuedRunTestId;

        auto& dodgeDef = const_cast<conf::battle::SkillDef&>(
            conf::Config::instance().getById<conf::battle::SkillDef>(book.skills[static_cast<size_t>(dodge)].configId));
        test::ScopedConfigOverride dodgeOverride(dodgeDef);
        dodgeOverride.value().sorder = 0;
        dodgeOverride.value().sorderControl.clear();
        clipOverride.value().cancel.normalFrame = extraWindow ? -1 : 1;
        clipOverride.value().cancel.extraFrame = extraWindow ? 1 : -1;

        skill::rules::beginCast(world, hero, attack);
        world.ecs().get<RoleStateComponent>(hero).state = RoleStateId::Attack;
        auto& cast = world.ecs().get<SkillCastComponent>(hero);
        cast.nextSkill = dodge;
        cast.nextRun = true;
        auto& timeline = world.ecs().get<ActionTimelineComponent>(hero);
        timeline.deferAdvance = false;
        const Fixed dt = world.ecs().singleton<WorldClock>().dtMs;
        const Fixed threshold = Fixed::fromInt(1000) * kLogicDtSec;
        timeline.clipMs = threshold - dt + Fixed::fromRaw(1);

        ByteBuffer snapshot;
        world.serialize(snapshot);
        const uint64_t savedHash = world.hash();
        World restored;
        snapshot.resetPosition();
        REQUIRE(restored.deserialize(snapshot));
        CHECK(restored.hash() == savedHash);
        const Entity restoredHero = roleByConfig(restored, 101);
        auto& restoredBook = restored.ecs().get<SkillBookComponent>(restoredHero);
        auto& restoredCast = restored.ecs().get<SkillCastComponent>(restoredHero);
        const int32_t restoredDodge = findSlotIndex(restoredBook, basicActionKey(conf::EnumBasicAction::Dodge));
        REQUIRE(restoredDodge != kNoSkill);
        CHECK(restoredCast.nextSkill == restoredDodge);
        CHECK(restoredCast.nextRun);

        runTimelineRoles(restored);
        CHECK(restoredCast.skill == findSlotIndex(restoredBook, basicActionKey(conf::EnumBasicAction::Attack)));
        CHECK(restoredCast.nextSkill == restoredDodge);
        CHECK(restoredCast.nextRun);
        CHECK(restored.ecs().get<ActionTimelineComponent>(restoredHero).clipMs > threshold);
    }
}

TEST_CASE("crazy variants occupy Attack mode and queued variants return to base after latch end")
{
    loadAssets();
    const auto& clipRows = conf::Config::instance().table<conf::battle::ClipDef>();
    REQUIRE_FALSE(clipRows.empty());
    constexpr int32_t baseId = 99032001;
    constexpr int32_t baseNextId = 99032002;
    constexpr int32_t variantId = 99032011;
    constexpr int32_t variantNextId = 99032012;
    SkillDefGuard defs;
    auto base = makeTestSkill(baseId, {clipRows.front().id});
    base.crazyVariantSkillId = variantId;
    base.next = baseNextId;
    defs.add(std::move(base));
    auto baseNext = makeTestSkill(baseNextId, {clipRows.front().id});
    baseNext.crazyVariantSkillId = variantNextId;
    defs.add(std::move(baseNext));
    auto variant = makeTestSkill(variantId, {clipRows.front().id});
    variant.next = variantNextId;
    defs.add(std::move(variant));
    defs.add(makeTestSkill(variantNextId, {clipRows.front().id}));

    World world = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    auto setup = world.setup().players.front();
    auto& leaves = const_cast<std::vector<conf::SkillLeafConfig>&>(
        conf::Config::instance().table<conf::SkillLeafConfig>());
    const auto attackLeafIt = std::find_if(leaves.begin(), leaves.end(), [](const auto& leaf) {
        return leaf.basicAction == conf::EnumBasicAction::Attack;
    });
    REQUIRE(attackLeafIt != leaves.end());
    test::ScopedConfigOverride attackLeafOverride(*attackLeafIt);
    attackLeafOverride.value().skillId = baseId;

    const auto hotbarLeafIt = std::find_if(leaves.begin(), leaves.end(), [&](const auto& leaf) {
        return leaf.basicAction == conf::EnumBasicAction::None && leaf.activation == conf::EnumSkillActivation::Active &&
               leaf.skillId > 0 && leaf.id != conf::SkillLeafId::None && leaf.id != attackLeafIt->id;
    });
    REQUIRE(hotbarLeafIt != leaves.end());
    test::ScopedConfigOverride hotbarLeafOverride(*hotbarLeafIt);
    hotbarLeafOverride.value().skillId = baseId;
    REQUIRE_FALSE(setup.hotbarLeafIds.empty());
    setup.hotbarLeafIds.front() = hotbarLeafIt->id;
    world.ecs().remove<SkillBookComponent>(hero);
    world.ecs().remove<SkillCastComponent>(hero);
    world.ecs().remove<ActionTimelineComponent>(hero);
    skill::rules::buildSkillBook(world, hero, setup);

    auto& book = world.ecs().get<SkillBookComponent>(hero);
    const SkillEntryKey attackKey = basicActionKey(conf::EnumBasicAction::Attack);
    const int32_t baseAttack = book.find(attackKey, 1, 1, 1);
    const int32_t crazyAttack = book.find(attackKey, 1, 1, 2);
    const int32_t baseStep2 = book.find(attackKey, 2, 1, 1);
    const int32_t crazyStep2 = book.find(attackKey, 2, 1, 2);
    REQUIRE(baseAttack != kNoSkill);
    REQUIRE(crazyAttack != kNoSkill);
    REQUIRE(baseStep2 != kNoSkill);
    REQUIRE(crazyStep2 != kNoSkill);
    CHECK(book.skills[static_cast<size_t>(baseAttack)].slot == book.skills[static_cast<size_t>(crazyAttack)].slot);
    CHECK(book.skills[static_cast<size_t>(baseAttack)].link == book.skills[static_cast<size_t>(crazyAttack)].link);
    CHECK(book.skills[static_cast<size_t>(baseStep2)].slot == book.skills[static_cast<size_t>(crazyStep2)].slot);
    CHECK(book.skills[static_cast<size_t>(baseStep2)].link == book.skills[static_cast<size_t>(crazyStep2)].link);
    CHECK(book.skills[static_cast<size_t>(crazyAttack)].configId == variantId);
    CHECK(book.skills[static_cast<size_t>(crazyStep2)].configId == variantNextId);
    const int32_t hotbarSlot = book.hotbar.front();
    REQUIRE(hotbarSlot != kNoSkill);
    CHECK(book.find(book.entries[static_cast<size_t>(hotbarSlot)], 1, 1, 2) == kNoSkill);

    auto& cast = world.ecs().get<SkillCastComponent>(hero);
    cast.crazy = false;
    CHECK(skill::rules::resolveCastSkill(world, hero, attackKey) == baseAttack);
    cast.crazy = true;
    CHECK(skill::rules::resolveCastSkill(world, hero, attackKey) == crazyAttack);
    REQUIRE(skill::rules::commitCast(world, hero, {baseAttack, InputKey::Attack}));
    cast.crazy = true;
    CHECK(skill::rules::resolveCastSkill(world, hero, attackKey) == crazyStep2);

    cast.allowInterrupt = false;
    REQUIRE(skill::rules::commitCast(world, hero, {crazyAttack, InputKey::Attack}));
    CHECK(cast.nextSkill == crazyAttack);
    cast.crazy = false;
    skill::rules::endCast(world, hero);
    CHECK(cast.skill == baseAttack);
    CHECK(book.skills[static_cast<size_t>(cast.skill)].mode == 1);

    cast.crazy = true;
    cast.allowInterrupt = false;
    REQUIRE(skill::rules::commitCast(world, hero, {crazyStep2, InputKey::Attack}));
    CHECK(cast.nextSkill == crazyStep2);
    cast.crazy = false;
    skill::rules::endCast(world, hero);
    REQUIRE(cast.skill == baseStep2);
    const auto& promotedStep2 = book.skills[static_cast<size_t>(cast.skill)];
    const auto& queuedStep2 = book.skills[static_cast<size_t>(crazyStep2)];
    CHECK(promotedStep2.slot == queuedStep2.slot);
    CHECK(promotedStep2.link == queuedStep2.link);
    CHECK(promotedStep2.step == queuedStep2.step);
    CHECK(promotedStep2.mode == 1);
    CHECK(promotedStep2.configId == baseNextId);

    auto& baseDef = const_cast<conf::battle::SkillDef&>(
        conf::Config::instance().getById<conf::battle::SkillDef>(baseId));
    baseDef.crazyVariantSkillId = 0;
    world.ecs().remove<SkillBookComponent>(hero);
    world.ecs().remove<SkillCastComponent>(hero);
    world.ecs().remove<ActionTimelineComponent>(hero);
    skill::rules::buildSkillBook(world, hero, setup);
    auto& rebuiltBook = world.ecs().get<SkillBookComponent>(hero);
    auto& rebuiltCast = world.ecs().get<SkillCastComponent>(hero);
    rebuiltCast.crazy = true;
    const int32_t unmappedBase = rebuiltBook.find(attackKey, 1, 1, 1);
    CHECK(rebuiltBook.find(attackKey, 1, 1, 2) == kNoSkill);
    CHECK(skill::rules::resolveCastSkill(world, hero, attackKey) == unmappedBase);
}

TEST_CASE("controlled effect releases only after accepted Dodge and natural release keeps successor")
{
    loadAssets();
    auto& effectRows = const_cast<std::vector<conf::battle::EffectDef>&>(
        conf::Config::instance().table<conf::battle::EffectDef>());
    REQUIRE_FALSE(effectRows.empty());
    auto effectIt = std::find_if(effectRows.begin(), effectRows.end(), [](const auto& row) {
        return row.id > 0 && !row.clips.empty();
    });
    REQUIRE(effectIt != effectRows.end());
    const int32_t effectId = effectIt->id;
    const int32_t effectClipId = effectIt->clips.front();
    const auto* effectClipRow = conf::Config::instance().find<conf::battle::EffectClipDef>(effectClipId);
    REQUIRE(effectClipRow != nullptr);
    test::ScopedConfigOverride effectOverride(*effectIt);
    effectOverride.value().control = 1;
    effectOverride.value().nextEffectId = effectId;
    effectOverride.value().clips = {effectClipId};
    auto& effectClip = const_cast<conf::battle::EffectClipDef&>(*effectClipRow);
    test::ScopedConfigOverride effectClipOverride(effectClip);
    effectClipOverride.value().rate = Fixed::fromInt(1);
    effectClipOverride.value().loops = Fixed::fromInt(1);
    effectClipOverride.value().tailDelayMs = 0;
    effectClipOverride.value().displacementId = -1;

    World accepted = makeWorld();
    const Entity acceptedHero = roleByConfig(accepted, 101);
    const int32_t acceptedDodge = findSlotIndex(accepted.ecs().get<SkillBookComponent>(acceptedHero),
                                                basicActionKey(conf::EnumBasicAction::Dodge));
    REQUIRE(acceptedDodge != kNoSkill);
    const Entity acceptedEffect = addEffect(accepted, acceptedHero, effectId);
    accepted.ecs().singleton<EventQueue<SpawnRequest>>().clear();
    accepted.ecs().singleton<EventQueue<DespawnRequest>>().clear();
    REQUIRE(skill::rules::commitCast(accepted, acceptedHero, {acceptedDodge, InputKey::Dodge}));
    CHECK(accepted.ecs().has<DespawningComponent>(acceptedEffect));
    CHECK_FALSE(accepted.ecs().get<EffectInfoComponent>(acceptedEffect).next);
    runDespawn(accepted);
    CHECK(accepted.ecs().singleton<EventQueue<SpawnRequest>>().empty());

    World rejected = makeWorld();
    const Entity rejectedHero = roleByConfig(rejected, 101);
    auto& rejectedBook = rejected.ecs().get<SkillBookComponent>(rejectedHero);
    const int32_t rejectedDodge = findSlotIndex(rejectedBook, basicActionKey(conf::EnumBasicAction::Dodge));
    REQUIRE(rejectedDodge != kNoSkill);
    const Entity rejectedEffect = addEffect(rejected, rejectedHero, effectId);
    auto& rejectedCast = rejected.ecs().get<SkillCastComponent>(rejectedHero);
    rejectedCast.skill = rejectedDodge;
    rejectedCast.allowInterrupt = false;
    CHECK_FALSE(skill::rules::commitCast(rejected, rejectedHero, {rejectedDodge, InputKey::Dodge}));
    CHECK_FALSE(rejected.ecs().has<DespawningComponent>(rejectedEffect));
    CHECK(rejected.ecs().get<EffectInfoComponent>(rejectedEffect).next);

    World buffered = makeWorld();
    const Entity bufferedHero = roleByConfig(buffered, 101);
    auto& bufferedBook = buffered.ecs().get<SkillBookComponent>(bufferedHero);
    const int32_t bufferedAttack = findSlotIndex(bufferedBook, basicActionKey(conf::EnumBasicAction::Attack));
    const int32_t bufferedDodge = findSlotIndex(bufferedBook, basicActionKey(conf::EnumBasicAction::Dodge));
    REQUIRE(bufferedAttack != kNoSkill);
    REQUIRE(bufferedDodge != kNoSkill);
    const Entity bufferedEffect = addEffect(buffered, bufferedHero, effectId);
    auto& bufferedDodgeDef = const_cast<conf::battle::SkillDef&>(conf::Config::instance().getById<conf::battle::SkillDef>(
        bufferedBook.skills[static_cast<size_t>(bufferedDodge)].configId));
    test::ScopedConfigOverride bufferedDodgeOverride(bufferedDodgeDef);
    bufferedDodgeOverride.value().sorder = 100;
    auto& bufferedCast = buffered.ecs().get<SkillCastComponent>(bufferedHero);
    bufferedCast.skill = bufferedAttack;
    bufferedCast.allowInterrupt = true;
    REQUIRE(skill::rules::commitCast(buffered, bufferedHero, {bufferedDodge, InputKey::Dodge}));
    CHECK(bufferedCast.nextSkill == bufferedDodge);
    CHECK(bufferedCast.switched);
    CHECK(buffered.ecs().has<DespawningComponent>(bufferedEffect));
    CHECK_FALSE(buffered.ecs().get<EffectInfoComponent>(bufferedEffect).next);
    buffered.ecs().singleton<EventQueue<SpawnRequest>>().clear();
    runDespawn(buffered);
    CHECK(buffered.ecs().singleton<EventQueue<SpawnRequest>>().empty());

    effectOverride.value().control = 0;
    World uncontrolled = makeWorld();
    const Entity uncontrolledHero = roleByConfig(uncontrolled, 101);
    const int32_t uncontrolledDodge = findSlotIndex(uncontrolled.ecs().get<SkillBookComponent>(uncontrolledHero),
                                                    basicActionKey(conf::EnumBasicAction::Dodge));
    REQUIRE(uncontrolledDodge != kNoSkill);
    const Entity uncontrolledEffect = addEffect(uncontrolled, uncontrolledHero, effectId);
    REQUIRE(skill::rules::commitCast(uncontrolled, uncontrolledHero, {uncontrolledDodge, InputKey::Dodge}));
    CHECK_FALSE(uncontrolled.ecs().has<DespawningComponent>(uncontrolledEffect));
    CHECK(uncontrolled.ecs().get<EffectInfoComponent>(uncontrolledEffect).next);

    effectOverride.value().control = 1;
    World nonDodge = makeWorld();
    const Entity nonDodgeHero = roleByConfig(nonDodge, 101);
    const int32_t nonDodgeAttack = findSlotIndex(nonDodge.ecs().get<SkillBookComponent>(nonDodgeHero),
                                                 basicActionKey(conf::EnumBasicAction::Attack));
    REQUIRE(nonDodgeAttack != kNoSkill);
    const Entity nonDodgeEffect = addEffect(nonDodge, nonDodgeHero, effectId);
    REQUIRE(skill::rules::commitCast(nonDodge, nonDodgeHero, {nonDodgeAttack, InputKey::Attack}));
    CHECK_FALSE(nonDodge.ecs().has<DespawningComponent>(nonDodgeEffect));
    CHECK(nonDodge.ecs().get<EffectInfoComponent>(nonDodgeEffect).next);

    World natural = makeWorld();
    const Entity naturalHero = roleByConfig(natural, 101);
    const auto& naturalHeroTransform = natural.ecs().get<TransformComponent>(naturalHero);
    SpawnRequest naturalSpawn;
    naturalSpawn.kind = SpawnKind::Effect;
    naturalSpawn.configId = effectId;
    naturalSpawn.owner = naturalHero;
    naturalSpawn.position = naturalHeroTransform.position;
    naturalSpawn.vectorX = naturalHeroTransform.vectorX;
    const Entity naturalEffect = life::rules::materialize(natural, naturalSpawn, SpawnStage::RoleTimeline);
    natural.ecs().get<MotionStateComponent>(naturalEffect).completedLoops = 1;
    runTimelineEffects(natural);
    CHECK(natural.ecs().has<DespawningComponent>(naturalEffect));
    CHECK(natural.ecs().get<EffectInfoComponent>(naturalEffect).next);
    runDespawn(natural);
    CHECK(std::any_of(natural.ecs().singleton<EventQueue<SpawnRequest>>().items.begin(),
                      natural.ecs().singleton<EventQueue<SpawnRequest>>().items.end(),
                      [effectId](const SpawnRequest& request) { return request.configId == effectId; }));
}

TEST_CASE("joystick skill lookup is pure and follows selected AI difficulty")
{
    World world = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    const auto* roleConfig = conf::Config::instance().find<conf::battle::RoleDef>(101);
    REQUIRE(roleConfig != nullptr);
    test::ScopedConfigOverride roleOverride(*roleConfig);
    AiDefGuard aiDefs;
    const auto& skillRows = conf::Config::instance().table<conf::battle::SkillDef>();
    REQUIRE(skillRows.size() >= 3);
    const int32_t joystickSkillA = skillRows.front().id;
    const int32_t joystickSkillB = skillRows[1].id;
    const int32_t joystickSkillC = skillRows.back().id;
    conf::battle::AiDef first;
    first.id = 99033001;
    first.treeId = 1;
    first.joystickSkillIds = {{joystickSkillA, joystickSkillB}, {joystickSkillB}};
    aiDefs.add(first);
    conf::battle::AiDef last;
    last.id = 99033002;
    last.treeId = 1;
    last.joystickSkillIds = {{joystickSkillC}};
    aiDefs.add(last);
    roleOverride.value().aiId = {first.id, last.id};
    auto& identity = world.ecs().get<IdentityComponent>(hero);
    identity.aiDifficulty = 1;
    const uint64_t hash = world.hash();
    CHECK(skill::rules::isJoystickSkill(world, hero, joystickSkillA));
    CHECK(skill::rules::isJoystickSkill(world, hero, joystickSkillB));
    CHECK_FALSE(skill::rules::isJoystickSkill(world, hero, joystickSkillC));
    CHECK_FALSE(skill::rules::isJoystickSkill(world, hero, 0));
    CHECK_FALSE(skill::rules::isJoystickSkill(world, hero, -1));
    CHECK_FALSE(skill::rules::isJoystickSkill(world, hero, 999999999));
    CHECK(world.hash() == hash);

    identity.aiDifficulty = 2;
    CHECK(skill::rules::isJoystickSkill(world, hero, joystickSkillC));
    CHECK_FALSE(skill::rules::isJoystickSkill(world, hero, joystickSkillA));
    identity.aiDifficulty = 0;
    CHECK(skill::rules::isJoystickSkill(world, hero, joystickSkillC));
    identity.aiDifficulty = 99;
    CHECK(skill::rules::isJoystickSkill(world, hero, joystickSkillC));
    roleOverride.value().aiId.clear();
    CHECK_FALSE(skill::rules::isJoystickSkill(world, hero, joystickSkillC));
    roleOverride.value().aiId = {99933001};
    CHECK_FALSE(skill::rules::isJoystickSkill(world, hero, joystickSkillC));
    roleOverride.value().aiId = {first.id};
    identity.configId = 99933002;
    CHECK_FALSE(skill::rules::isJoystickSkill(world, hero, joystickSkillA));
    world.ecs().remove<IdentityComponent>(hero);
    CHECK_FALSE(skill::rules::isJoystickSkill(world, hero, joystickSkillA));
}
