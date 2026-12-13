#include "doctest.h"
#include "mugen/sim/town/TownCommands.h"
#include "BuffTestSupport.h"
#include "InputTestSupport.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/conf/battle/ClipDef.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/sim/skill/TimelineRules.h"
#include "mugen/sim/view/WorldView.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <optional>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::conf::battle;

namespace
{
// 使用正式装配与完整帧调度，关闭 AI 以隔离表现事实。
World makeGhostViewWorld()
{
    buff_test::loadAssets();
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
    WorldSetup setup;
    setup.seed = 31;
    setup.roomId = 2071501;
    setup.aiEnabled = false;
    auto player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.camp = static_cast<int32_t>(EntityCamp::Our);
    setup.players.push_back(player);
    World world;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world;
}

// 玩家身份从公共槽位映射取得，不依赖出生顺序。
Entity ghostViewHero(const World& world)
{
    const Entity hero = view::playerEntity(world, 0);
    REQUIRE(hero.value != 0);
    return hero;
}

// 清除诊断表现与残影 cue，保证查询只依赖当前权威状态。
void clearGhostPresentation(World& world)
{
    world.ecs().singleton<PresentationEvents>().events.clear();
    world.ecs().singleton<EventQueue<CueEvent>>().clear();
}

// 查询后按句柄匹配，避免把可见实体遍历顺序作为契约。
VisualEntityView ghostView(const World& world, Entity entity)
{
    std::vector<VisualEntityView> views;
    view::collectVisualEntities(world, views);
    const auto found = std::find_if(views.begin(), views.end(), [entity](const auto& item) {
        return item.entity == entity;
    });
    REQUIRE(found != views.end());
    return *found;
}

// 空帧仍走所有生产系统，随后丢弃表现事件模拟重绑表现层。
void tickGhostView(World& world)
{
    FrameInput input;
    input.frame = world.frame() + 1;
    world.tick(input);
    clearGhostPresentation(world);
}

// 正式按键入口进入含零值残影 cue 的技能。
void castGhostViewSkill(World& world)
{
    world.tick(inputtest::frameWith(world.frame() + 1, inputtest::tapInput(0, InputKey::Hotbar4)));
    const Entity hero = ghostViewHero(world);
    REQUIRE(world.ecs().get<ActionTimelineComponent>(hero).clipId == 920980);
    clearGhostPresentation(world);
}

// 保留真实特效动作资源，仅临时替换片段 cue 与绑定；析构恢复全部配置。
class EffectGhostFixture
{
public:
    // 与角色片段共用数值 id，验证视图按实体种类选择不同配置表。
    explicit EffectGhostFixture(std::optional<int32_t> value)
    {
        auto& config = conf::Config::instance();
        m_originalEffect = config.get<EffectDef>(920520);
        REQUIRE_FALSE(m_originalEffect.clips.empty());
        auto clip = config.get<EffectClipDef>(m_originalEffect.clips.front());
        m_clipId = value.has_value() ? 921000 : 920980;
        if (const auto* previous = config.find<EffectClipDef>(m_clipId))
            m_originalClip = *previous;
        clip.id = m_clipId;
        clip.cues.clear();
        if (value.has_value())
        {
            ClipCue cue;
            cue.kind = ClipCueKind::Ghost;
            cue.value = *value;
            clip.cues.push_back(cue);
        }
        auto& clips = clipTable();
        const auto position = std::lower_bound(clips.begin(), clips.end(), m_clipId,
                                              [](const auto& row, int32_t id) { return row.id < id; });
        if (position != clips.end() && position->id == m_clipId)
            *position = std::move(clip);
        else
            clips.insert(position, std::move(clip));
        auto& effect = effectRow();
        effect.clips = {m_clipId};
        effect.collision = 0;
    }

    ~EffectGhostFixture()
    {
        effectRow() = std::move(m_originalEffect);
        auto& clips = clipTable();
        if (m_originalClip.has_value())
        {
            const auto position = std::lower_bound(clips.begin(), clips.end(), m_clipId,
                                                  [](const auto& row, int32_t id) { return row.id < id; });
            *position = std::move(*m_originalClip);
        }
        else
            std::erase_if(clips, [this](const auto& row) { return row.id == m_clipId; });
    }

    EffectGhostFixture(const EffectGhostFixture&) = delete;
    EffectGhostFixture& operator=(const EffectGhostFixture&) = delete;

    // 真实出生工厂同步绑定第一个特效片段。
    Entity spawn(World& world, Entity owner) const
    {
        SpawnRequest request;
        request.kind = SpawnKind::Effect;
        request.configId = 920520;
        request.owner = owner;
        request.position = world.ecs().get<TransformComponent>(owner).position;
        const Entity effect = life::rules::materialize(world, request, SpawnStage::Lifecycle);
        REQUIRE(effect.value != 0);
        REQUIRE(world.ecs().get<ActionTimelineComponent>(effect).clipId == m_clipId);
        clearGhostPresentation(world);
        return effect;
    }

private:
    // 配置表仅在本夹具作用域内可写。
    static std::vector<EffectClipDef>& clipTable()
    {
        return const_cast<std::vector<EffectClipDef>&>(conf::Config::instance().table<EffectClipDef>());
    }

    // 定位原行，不保存可能因表插入失效的引用。
    static EffectDef& effectRow()
    {
        return const_cast<EffectDef&>(conf::Config::instance().get<EffectDef>(920520));
    }

    // 被覆盖的正式特效行。
    EffectDef m_originalEffect;
    // 目标 id 原先可能没有特效片段。
    std::optional<EffectClipDef> m_originalClip;
    // 当前绑定的片段标识。
    int32_t m_clipId = 0;
};

// 克隆正式手动曝气规则，通过配置允许独立来源或保留结束后的实例。
BuffDef crazyViewBuff(bool oneShot)
{
    BuffDef def = conf::Config::instance().get<BuffDef>(1001);
    def.id = buff_test::nextBuffId();
    def.admission.ruleId = def.id;
    def.admission.subType = -1;
    def.activation.oneShot = oneShot;
    def.activation.endOn = TriggerPoint::AfterCrazy;
    return def;
}

// 不复现残影判定，只检查查询前后的完整快照、哈希和随机流。
void checkGhostQueryPurity(const World& world)
{
    ByteBuffer before;
    world.serialize(before);
    const uint64_t hash = world.hash();
    const uint64_t rng = hashCanonical(world.ecs().singleton<RngState>());
    std::vector<VisualEntityView> views(3);
    for (auto& item : views)
    {
        item.ghostActive = true;
        item.ghostSamplingPaused = true;
    }
    for (int i = 0; i < 4; ++i)
        view::collectVisualEntities(world, views);
    ByteBuffer after;
    world.serialize(after);
    CHECK(world.hash() == hash);
    CHECK(hashCanonical(world.ecs().singleton<RngState>()) == rng);
    REQUIRE(after.len() == before.len());
    CHECK(std::memcmp(after.data(), before.data(), before.len()) == 0);
}
}  // namespace

TEST_CASE("GhostPresentationView defaults and empty worlds clear reused output")
{
    CHECK_FALSE(VisualEntityView{}.ghostActive);
    CHECK_FALSE(VisualEntityView{}.ghostSamplingPaused);
    buff_test::loadAssets();
    WorldSetup setup;
    setup.mode = WorldMode::Town;
    setup.roomId = 41;
    World world;
    REQUIRE(world.init(setup));
    std::vector<VisualEntityView> views(1);
    views.front().ghostActive = true;
    views.front().ghostSamplingPaused = true;
    view::collectVisualEntities(world, views);
    CHECK(views.empty());
    checkGhostQueryPurity(world);

    for (const SpawnKind kind : {SpawnKind::Role, SpawnKind::Effect, SpawnKind::Obstacle,
                                 SpawnKind::Goods, SpawnKind::Portal})
    {
        const Entity entity = world.ecs().create();
        IdentityComponent identity;
        identity.kind = kind;
        if (kind == SpawnKind::Role)
        {
            const auto& role = conf::Config::instance().get<RoleDef>(101);
            REQUIRE(role.roleType == static_cast<int32_t>(EntityRoleType::kHero));
            identity.configId = role.id;
            identity.roleType = EntityRoleType::kHero;
        }
        world.ecs().add(entity, identity);
        CHECK_FALSE(ghostView(world, entity).ghostActive);
        CHECK_FALSE(ghostView(world, entity).ghostSamplingPaused);
    }
    checkGhostQueryPurity(world);
}

TEST_CASE("GhostPresentationView role bindings include zero and positive cues before deferred advance")
{
    for (const int32_t clipId : {920980, 920990, 940300, 930780, 921000})
    {
        CAPTURE(clipId);
        World world = makeGhostViewWorld();
        const Entity hero = ghostViewHero(world);
        REQUIRE(timeline::rules::enterClip(world, hero, clipId, false, true));
        auto& timeline = world.ecs().get<ActionTimelineComponent>(hero);
        REQUIRE(timeline.deferAdvance);
        REQUIRE(timeline.clipMs == Fixed{});
        REQUIRE(timeline.nextCue == 0);
        const auto& cues = conf::Config::instance().get<ClipDef>(clipId).cues;
        if (clipId != 921000)
        {
            const auto ghost = std::find_if(cues.begin(), cues.end(), [](const auto& cue) {
                return cue.kind == ClipCueKind::Ghost;
            });
            REQUIRE(ghost != cues.end());
            CHECK(ghost->value == (clipId == 930780 ? 1 : 0));
        }
        clearGhostPresentation(world);
        CHECK(ghostView(world, hero).ghostActive == (clipId != 921000));
        for (const int32_t nextCue : {-1, static_cast<int32_t>(cues.size()), std::numeric_limits<int32_t>::max()})
        {
            timeline.nextCue = nextCue;
            CHECK(ghostView(world, hero).ghostActive == (clipId != 921000));
        }
        checkGhostQueryPurity(world);
        timeline.nextCue = 0;
        timeline::rules::exitClip(world, hero);
        clearGhostPresentation(world);
        CHECK_FALSE(ghostView(world, hero).ghostActive);
    }
}

TEST_CASE("GhostPresentationView follows real input clip transitions and normal clearing")
{
    World world = makeGhostViewWorld();
    const Entity hero = ghostViewHero(world);
    CHECK_FALSE(ghostView(world, hero).ghostActive);
    castGhostViewSkill(world);
    CHECK(ghostView(world, hero).ghostActive);
    REQUIRE(world.ecs().get<ActionTimelineComponent>(hero).nextCue == 0);
    REQUIRE(world.ecs().get<ActionTimelineComponent>(hero).clipMs == Fixed{});
    std::vector<int32_t> visited{920980};
    for (int step = 0; step < 600 && world.ecs().get<SkillCastComponent>(hero).skill != kNoSkill; ++step)
    {
        tickGhostView(world);
        const auto& timeline = world.ecs().get<ActionTimelineComponent>(hero);
        if (timeline.clipId != 0 && timeline.clipId != visited.back())
        {
            visited.push_back(timeline.clipId);
            CHECK(timeline.clipMs == Fixed{});
            CHECK(timeline.nextCue == 0);
        }
        CHECK(ghostView(world, hero).ghostActive == (timeline.clipId == 920980 || timeline.clipId == 920990));
    }
    CHECK(visited == std::vector<int32_t>{920980, 920990, 921000});
    CHECK(world.ecs().get<SkillCastComponent>(hero).skill == kNoSkill);
    CHECK(world.ecs().get<ActionTimelineComponent>(hero).clipId == 0);
    CHECK_FALSE(ghostView(world, hero).ghostActive);
    tickGhostView(world);
    CHECK_FALSE(ghostView(world, hero).ghostActive);
}

TEST_CASE("GhostPresentationView clears interrupted real casts including before first advance")
{
    for (const int32_t target : {920980, 920990})
    {
        CAPTURE(target);
        World world = makeGhostViewWorld();
        const Entity hero = ghostViewHero(world);
        castGhostViewSkill(world);
        for (int step = 0; step < 600 && world.ecs().get<ActionTimelineComponent>(hero).clipId != target; ++step)
            tickGhostView(world);
        REQUIRE(world.ecs().get<ActionTimelineComponent>(hero).clipId == target);
        REQUIRE(world.ecs().get<ActionTimelineComponent>(hero).clipMs == Fixed{});
        CHECK(ghostView(world, hero).ghostActive);
        skill::rules::forceInterrupt(world, hero);
        clearGhostPresentation(world);
        CHECK(world.ecs().get<ActionTimelineComponent>(hero).clipId == 0);
        CHECK_FALSE(ghostView(world, hero).ghostActive);
        tickGhostView(world);
        CHECK_FALSE(ghostView(world, hero).ghostActive);
    }
}

TEST_CASE("GhostPresentationView effect factory bindings use effect cues including zero and sentinel")
{
    for (const std::optional<int32_t> value : {std::optional<int32_t>{0}, std::optional<int32_t>{1},
                                              std::optional<int32_t>{}})
    {
        CAPTURE(value.value_or(-1));
        World world = makeGhostViewWorld();
        const Entity hero = ghostViewHero(world);
        EffectGhostFixture fixture(value);
        const Entity effect = fixture.spawn(world, hero);
        auto& timeline = world.ecs().get<ActionTimelineComponent>(effect);
        CHECK(timeline.clipMs == Fixed{});
        CHECK(timeline.nextCue == 0);
        CHECK(ghostView(world, effect).kind == VisualEntityKind::Effect);
        CHECK(ghostView(world, effect).ghostActive == value.has_value());
        // 同数值的角色片段具有相反残影事实，不能跨表查找。
        REQUIRE(timeline::rules::enterClip(world, hero, timeline.clipId, false, true));
        clearGhostPresentation(world);
        CHECK(ghostView(world, hero).ghostActive == !value.has_value());
        timeline.nextCue = std::numeric_limits<int32_t>::max();
        CHECK(ghostView(world, effect).ghostActive == value.has_value());
        timeline.nextCue = 0;
        tickGhostView(world);
        REQUIRE(world.ecs().alive(effect));
        CHECK(ghostView(world, effect).ghostActive == value.has_value());
        timeline::rules::exitClip(world, effect);
        clearGhostPresentation(world);
        CHECK_FALSE(ghostView(world, effect).ghostActive);
    }
}

TEST_CASE("GhostPresentationView missing bindings and reused slots cannot retain old ghost facts")
{
    World world = makeGhostViewWorld();
    const Entity hero = ghostViewHero(world);
    castGhostViewSkill(world);
    std::vector<VisualEntityView> views;
    view::collectVisualEntities(world, views);
    REQUIRE(ghostView(world, hero).ghostActive);
    auto& timeline = world.ecs().get<ActionTimelineComponent>(hero);
    for (const int32_t clipId : {0, -1, std::numeric_limits<int32_t>::max()})
    {
        CAPTURE(clipId);
        timeline.clipId = clipId;
        view::collectVisualEntities(world, views);
        const auto found = std::find_if(views.begin(), views.end(), [hero](const auto& item) {
            return item.entity == hero;
        });
        REQUIRE(found != views.end());
        CHECK_FALSE(found->ghostActive);
        CHECK_FALSE(found->ghostSamplingPaused);
    }
    timeline.clipId = 920980;
    CHECK(ghostView(world, hero).ghostActive);
    const Entity stale = hero;
    town::destroyTownEntity(world, hero);
    const Entity replacement = world.ecs().create();
    IdentityComponent replacementIdentity;
    replacementIdentity.kind = SpawnKind::Role;
    const auto& replacementRole = conf::Config::instance().get<RoleDef>(101);
    REQUIRE(replacementRole.roleType == static_cast<int32_t>(EntityRoleType::kHero));
    replacementIdentity.configId = replacementRole.id;
    replacementIdentity.roleType = EntityRoleType::kHero;
    world.ecs().add(replacement, replacementIdentity);
    view::collectVisualEntities(world, views);
    CHECK(std::none_of(views.begin(), views.end(), [stale](const auto& item) { return item.entity == stale; }));
    CHECK_FALSE(ghostView(world, replacement).ghostActive);
    CHECK_FALSE(ghostView(world, replacement).ghostSamplingPaused);
}

TEST_CASE("GhostPresentationView actual manual Crazy requires ownership and survives inactive predicates")
{
    World world = makeGhostViewWorld();
    const Entity hero = ghostViewHero(world);
    auto& cast = world.ecs().get<SkillCastComponent>(hero);
    const auto& def = conf::Config::instance().get<BuffDef>(1001);
    CHECK(def.activation.latchOn == 0);
    CHECK(def.activation.releaseOn ==
          (static_cast<int32_t>(BuffHook::End) | static_cast<int32_t>(BuffHook::Exit)));
    CHECK_FALSE(cast.crazy);
    // 跨完整帧保留狂暴所有权，避免零能量触发正常结束。
    auto& health = world.ecs().get<HealthComponent>(hero);
    health.maxEp = "1000"_fx;
    health.ep = health.maxEp;
    buff::rules::admit(world, hero, 1001);
    REQUIRE(buff_test::findBuff(world, hero, 1001) != nullptr);
    REQUIRE(buff_test::findBuff(world, hero, 1001)->latched);
    REQUIRE(cast.crazy);
    clearGhostPresentation(world);
    CHECK(ghostView(world, hero).ghostActive);
    // active 负责事件调度，不能覆盖已取得的来源所有权。
    buff_test::findBuff(world, hero, 1001)->active = false;
    CHECK(ghostView(world, hero).ghostActive);
    checkGhostQueryPurity(world);
    buff_test::findBuff(world, hero, 1001)->active = true;
    tickGhostView(world);
    CHECK(world.ecs().get<HealthComponent>(hero).ep > Fixed{});
    REQUIRE(buff_test::findBuff(world, hero, 1001) != nullptr);
    CHECK(buff_test::findBuff(world, hero, 1001)->latched);
    CHECK(cast.crazy);
    CHECK(ghostView(world, hero).ghostActive);
    SUBCASE("explicit removal")
    {
        buff::rules::remove(world, hero, 1001);
    }
    SUBCASE("configured one shot end")
    {
        buff::rules::fire(world, hero, TriggerPoint::AfterCrazy);
    }
    clearGhostPresentation(world);
    CHECK_FALSE(ghostView(world, hero).ghostActive);
    CHECK(cast.crazy);
    tickGhostView(world);
    CHECK(world.ecs().get<HealthComponent>(hero).ep > Fixed{});
    CHECK(cast.crazy);
    CHECK(buff_test::findBuff(world, hero, 1001) == nullptr);
    CHECK_FALSE(ghostView(world, hero).ghostActive);
}

TEST_CASE("GhostPresentationView preexisting cast Crazy and duplicate sources do not acquire ghost ownership")
{
    World world = makeGhostViewWorld();
    const Entity hero = ghostViewHero(world);
    auto& cast = world.ecs().get<SkillCastComponent>(hero);
    buff_test::BuffDefGuard defs;
    const int32_t firstId = defs.add(crazyViewBuff(false));
    const int32_t secondId = defs.add(crazyViewBuff(false));
    SUBCASE("manual flag before admission")
    {
        cast.crazy = true;
        CHECK_FALSE(ghostView(world, hero).ghostActive);
        buff::rules::admit(world, hero, firstId);
        REQUIRE(buff_test::findBuff(world, hero, firstId) != nullptr);
        CHECK_FALSE(buff_test::findBuff(world, hero, firstId)->latched);
        clearGhostPresentation(world);
        CHECK_FALSE(ghostView(world, hero).ghostActive);
    }
    SUBCASE("first source owns and duplicate never takes over")
    {
        buff::rules::admit(world, hero, firstId);
        buff::rules::admit(world, hero, secondId);
        REQUIRE(buff_test::findBuff(world, hero, firstId) != nullptr);
        REQUIRE(buff_test::findBuff(world, hero, secondId) != nullptr);
        CHECK(buff_test::findBuff(world, hero, firstId)->latched);
        CHECK_FALSE(buff_test::findBuff(world, hero, secondId)->latched);
        clearGhostPresentation(world);
        CHECK(ghostView(world, hero).ghostActive);
        buff::rules::remove(world, hero, firstId);
        clearGhostPresentation(world);
        CHECK_FALSE(ghostView(world, hero).ghostActive);
        CHECK(cast.crazy);
        tickGhostView(world);
        CHECK_FALSE(buff_test::findBuff(world, hero, secondId)->latched);
        CHECK_FALSE(ghostView(world, hero).ghostActive);
    }
    checkGhostQueryPurity(world);
}

TEST_CASE("GhostPresentationView non one shot End releases ownership while the instance remains")
{
    World world = makeGhostViewWorld();
    const Entity hero = ghostViewHero(world);
    buff_test::BuffDefGuard defs;
    const int32_t id = defs.add(crazyViewBuff(false));
    buff::rules::admit(world, hero, id);
    REQUIRE(buff_test::findBuff(world, hero, id) != nullptr);
    REQUIRE(buff_test::findBuff(world, hero, id)->latched);
    CHECK(ghostView(world, hero).ghostActive);
    buff::rules::fire(world, hero, TriggerPoint::AfterCrazy);
    clearGhostPresentation(world);
    REQUIRE(buff_test::findBuff(world, hero, id) != nullptr);
    CHECK_FALSE(buff_test::findBuff(world, hero, id)->latched);
    CHECK_FALSE(ghostView(world, hero).ghostActive);
    CHECK(world.ecs().get<SkillCastComponent>(hero).crazy);
    checkGhostQueryPurity(world);
    tickGhostView(world);
    CHECK_FALSE(ghostView(world, hero).ghostActive);
}

TEST_CASE("GhostPresentationView clip and Crazy overlap survive either source release order")
{
    for (const bool clipFirst : {false, true})
    {
        CAPTURE(clipFirst);
        World world = makeGhostViewWorld();
        const Entity hero = ghostViewHero(world);
        castGhostViewSkill(world);
        buff::rules::admit(world, hero, 1001);
        clearGhostPresentation(world);
        REQUIRE(buff_test::findBuff(world, hero, 1001) != nullptr);
        REQUIRE(buff_test::findBuff(world, hero, 1001)->latched);
        CHECK(ghostView(world, hero).ghostActive);
        if (clipFirst)
            skill::rules::forceInterrupt(world, hero);
        else
            buff::rules::remove(world, hero, 1001);
        clearGhostPresentation(world);
        CHECK(ghostView(world, hero).ghostActive);
        if (clipFirst)
            buff::rules::remove(world, hero, 1001);
        else
            skill::rules::forceInterrupt(world, hero);
        clearGhostPresentation(world);
        CHECK_FALSE(ghostView(world, hero).ghostActive);
        CHECK(world.ecs().get<SkillCastComponent>(hero).crazy);
        checkGhostQueryPurity(world);
    }
}

TEST_CASE("GhostPresentationView only current lowered active EnterCrazy ops describe acquired latches")
{
    World world = makeGhostViewWorld();
    const Entity hero = ghostViewHero(world);
    buff_test::BuffDefGuard defs;
    auto def = crazyViewBuff(false);
    const int32_t id = defs.add(def);
    auto& list = world.ecs().get<BuffListComponent>(hero);
    // 构造恢复边界：首次配置已失效，当前配置才定义门闩含义。
    BuffInstance instance;
    instance.serial = list.nextSerial++;
    instance.id = id;
    instance.initialId = std::numeric_limits<int32_t>::max();
    instance.latched = true;
    list.instances.push_back(instance);
    CHECK(ghostView(world, hero).ghostActive);
    list.instances.back().removing = true;
    CHECK_FALSE(ghostView(world, hero).ghostActive);
    list.instances.back().removing = false;
    list.instances.back().id = std::numeric_limits<int32_t>::max();
    CHECK_FALSE(ghostView(world, hero).ghostActive);
    list.instances.back().id = id;
    for (const LowerStatus status : {LowerStatus::Noop, LowerStatus::Unsupported})
    {
        def.status = status;
        defs.add(def);
        CHECK_FALSE(ghostView(world, hero).ghostActive);
    }
    def.status = LowerStatus::Lowered;
    for (auto& op : def.onEnter)
        op.effect = OpEffect::NoopArtifact;
    defs.add(def);
    CHECK_FALSE(ghostView(world, hero).ghostActive);
    def.onTick = def.onEnter;
    def.onEnter.clear();
    defs.add(def);
    CHECK_FALSE(ghostView(world, hero).ghostActive);
    checkGhostQueryPurity(world);
}

TEST_CASE("GhostPresentationView freeze and static use paused facts on roles and effects")
{
    for (const bool freeze : {false, true})
    {
        CAPTURE(freeze);
        World world = makeGhostViewWorld();
        const Entity hero = ghostViewHero(world);
        castGhostViewSkill(world);
        EffectGhostFixture fixture(0);
        const Entity effect = fixture.spawn(world, hero);
        const Fixed budget = world.ecs().singleton<WorldClock>().dtMs * "3"_fx;
        for (const Entity entity : {hero, effect})
        {
            auto& pause = world.ecs().get<PauseComponent>(entity);
            (freeze ? pause.freezeMs : pause.staticMs) = budget;
            REQUIRE_FALSE(pause.paused);
            CHECK_FALSE(ghostView(world, entity).ghostSamplingPaused);
        }
        tickGhostView(world);
        for (const Entity entity : {hero, effect})
        {
            CHECK(world.ecs().get<PauseComponent>(entity).paused);
            CHECK(ghostView(world, entity).ghostActive);
            CHECK(ghostView(world, entity).ghostSamplingPaused);
            CHECK(ghostView(world, entity).actionScale == Fixed{});
        }
        tickGhostView(world);
        tickGhostView(world);
        for (const Entity entity : {hero, effect})
        {
            CHECK_FALSE(world.ecs().get<PauseComponent>(entity).paused);
            CHECK_FALSE(ghostView(world, entity).ghostSamplingPaused);
        }
    }
}

TEST_CASE("GhostPresentationView zero animation or stat rates do not pause sampling")
{
    World world = makeGhostViewWorld();
    const Entity hero = ghostViewHero(world);
    castGhostViewSkill(world);
    auto& motion = world.ecs().get<MotionStateComponent>(hero);
    SUBCASE("zero motion rate")
    {
        motion.rate = {};
    }
    SUBCASE("zero action scale stat")
    {
        auto& stats = world.ecs().get<StatsComponent>(hero);
        StatMod mod;
        mod.stat = static_cast<int32_t>(BuffStat::ActionScale);
        mod.value = -stats.finalStat(BuffStat::ActionScale);
        stats.mods.push_back(mod);
    }
    CHECK(ghostView(world, hero).actionScale == Fixed{});
    CHECK(ghostView(world, hero).ghostActive);
    CHECK_FALSE(ghostView(world, hero).ghostSamplingPaused);
    tickGhostView(world);
    CHECK_FALSE(world.ecs().get<PauseComponent>(hero).paused);
    CHECK(ghostView(world, hero).ghostActive);
    CHECK_FALSE(ghostView(world, hero).ghostSamplingPaused);
}

TEST_CASE("GhostPresentationView Boss warning blocks role updates without pausing ghost sampling")
{
    World world = makeGhostViewWorld();
    const Entity hero = ghostViewHero(world);
    castGhostViewSkill(world);
    EffectGhostFixture fixture(0);
    const Entity effect = fixture.spawn(world, hero);
    auto& warning = world.ecs().singleton<sim::RoomState>().warning;
    warning.phase = BossWarningPhase::BossBlocking;
    warning.startFrame = world.frame();
    warning.durationFrames = 3;
    const Fixed roleTime = world.ecs().get<ActionTimelineComponent>(hero).clipMs;
    tickGhostView(world);
    REQUIRE(view::readBossWarning(world).blocking);
    CHECK(world.ecs().get<ActionTimelineComponent>(hero).clipMs == roleTime);
    CHECK(world.ecs().get<ActionTimelineComponent>(effect).clipMs > Fixed{});
    for (const Entity entity : {hero, effect})
    {
        CHECK(ghostView(world, entity).ghostActive);
        CHECK_FALSE(ghostView(world, entity).ghostSamplingPaused);
        CHECK_FALSE(world.ecs().get<PauseComponent>(entity).paused);
    }
    checkGhostQueryPurity(world);
}

TEST_CASE("GhostPresentationView visibility filters hide inactive and despawning ghost owners")
{
    World world = makeGhostViewWorld();
    const Entity hero = ghostViewHero(world);
    castGhostViewSkill(world);
    world.ecs().get<PauseComponent>(hero).freezeMs = "1000"_fx;
    SUBCASE("inactive budgets do not make a hidden entity visible")
    {
        world.ecs().add(hero, InactiveComponent{});
    }
    SUBCASE("pending despawn")
    {
        life::rules::despawn(world, hero, DespawnReason::ClipEnd);
    }
    std::vector<VisualEntityView> views;
    view::collectVisualEntities(world, views);
    CHECK(std::none_of(views.begin(), views.end(), [hero](const auto& item) { return item.entity == hero; }));
    checkGhostQueryPurity(world);
}

TEST_CASE("GhostPresentationView clone and backwards snapshot restore require no presentation events")
{
    for (const int source : {0, 1, 2})
    {
        CAPTURE(source);
        World world = makeGhostViewWorld();
        const Entity hero = ghostViewHero(world);
        if (source != 1)
            castGhostViewSkill(world);
        if (source != 0)
        {
            // 仅狂暴来源的分支需要在完整帧与恢复后继续持有所有权。
            auto& health = world.ecs().get<HealthComponent>(hero);
            health.maxEp = "1000"_fx;
            health.ep = health.maxEp;
            buff::rules::admit(world, hero, 1001);
        }
        EffectGhostFixture fixture(0);
        const Entity effect = fixture.spawn(world, hero);
        world.ecs().get<PauseComponent>(hero).freezeMs = "1000"_fx;
        tickGhostView(world);
        if (source != 0)
        {
            CHECK(world.ecs().get<HealthComponent>(hero).ep > Fixed{});
            CHECK(world.ecs().get<SkillCastComponent>(hero).crazy);
            REQUIRE(buff_test::findBuff(world, hero, 1001) != nullptr);
            CHECK(buff_test::findBuff(world, hero, 1001)->latched);
        }
        REQUIRE(ghostView(world, hero).ghostActive);
        REQUIRE(ghostView(world, hero).ghostSamplingPaused);
        REQUIRE(ghostView(world, effect).ghostActive);
        REQUIRE(view::worldEvents(world).empty());
        checkGhostQueryPurity(world);
        ByteBuffer snapshot;
        world.serialize(snapshot);
        const uint64_t savedHash = world.hash();
        World cloned = world.clone();
        snapshot.resetPosition();
        World restored;
        REQUIRE(restored.deserialize(snapshot));
        for (const World* copy : {&cloned, &restored})
        {
            CHECK(copy->hash() == savedHash);
            CHECK(view::worldEvents(*copy).empty());
            CHECK(ghostView(*copy, hero).ghostActive);
            CHECK(ghostView(*copy, hero).ghostSamplingPaused);
            CHECK(ghostView(*copy, effect).ghostActive);
            checkGhostQueryPurity(*copy);
        }
        world.ecs().get<PauseComponent>(hero) = {};
        skill::rules::forceInterrupt(world, hero);
        buff::rules::remove(world, hero, 1001);
        timeline::rules::exitClip(world, effect);
        tickGhostView(world);
        CHECK_FALSE(ghostView(world, hero).ghostActive);
        REQUIRE(world.frame() > cloned.frame());
        snapshot.resetPosition();
        REQUIRE(world.deserialize(snapshot));
        CHECK(world.hash() == savedHash);
        CHECK(view::worldEvents(world).empty());
        CHECK(ghostView(world, hero).ghostActive);
        CHECK(ghostView(world, hero).ghostSamplingPaused);
        CHECK(ghostView(world, effect).ghostActive);
        tickGhostView(world);
        tickGhostView(cloned);
        tickGhostView(restored);
        if (source != 0)
        {
            CHECK(world.ecs().get<HealthComponent>(hero).ep > Fixed{});
            CHECK(world.ecs().get<SkillCastComponent>(hero).crazy);
            REQUIRE(buff_test::findBuff(world, hero, 1001) != nullptr);
            CHECK(buff_test::findBuff(world, hero, 1001)->latched);
        }
        CHECK(world.hash() == cloned.hash());
        CHECK(world.hash() == restored.hash());
    }
}
