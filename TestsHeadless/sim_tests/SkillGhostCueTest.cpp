#include "doctest.h"
#include "../support/ContentVfs.h"
#include "InputTestSupport.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/battle/ClipDef.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/SkillDef.h"
#include "mugen/core/serialize/Hash.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/sim/skill/TimelineRules.h"

#include <algorithm>
#include <utility>
#include <vector>

using namespace mugen;
using namespace mugen::sim;

namespace
{
// 读取正式配置与动作资源，不改写配置表。
void loadGhostAssets()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
}

// 保留正常玩家装配与帧调度，关闭 AI 以隔离施法表现。
World makeGhostWorld()
{
    loadGhostAssets();
    World world;
    WorldSetup setup;
    setup.seed      = 31;
    setup.mode      = WorldMode::Battle;
    setup.roomId    = 2071501;
    setup.aiEnabled = false;
    PlayerSetup player = loadout::defaultSetup(*character_class::defaultRoleId(CharacterClass::kSwordman));
    player.level = 1;
    player.camp  = 2;
    player.slot  = 0;
    player.isAi  = false;
    setup.players.push_back(player);
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world;
}

// 使用玩家映射，避免依赖实体创建顺序。
Entity ghostHero(World& world)
{
    const auto& players = world.ecs().singleton<PlayerSlots>().entities;
    REQUIRE(players.contains(0));
    return players.at(0);
}

// 找出正式装配中的基础技能运行下标。
int32_t baseGhostSkill(World& world, Entity hero)
{
    const auto& skills = world.ecs().get<SkillBookComponent>(hero).skills;
    for (size_t i = 0; i < skills.size(); ++i)
        if (skills[i].configId == 920180)
            return static_cast<int32_t>(i);
    FAIL("Expected skill 920180 in the default loadout");
    return kNoSkill;
}

// 按原队列顺序读取当前角色的残影开关。
std::vector<int32_t> ghostCues(World& world, Entity hero)
{
    std::vector<int32_t> values;
    for (const auto& event : world.ecs().singleton<EventQueue<CueEvent>>().items)
        if (event.entity == hero && event.kind == CueKind::AfterImage)
            values.push_back(event.param);
    return values;
}

// 只统计当前角色的动作退出，验证重复退出没有副作用。
size_t actionEnds(World& world, Entity hero)
{
    const auto& events = world.ecs().singleton<EventQueue<ActionEvent>>().items;
    return static_cast<size_t>(std::count_if(events.begin(), events.end(), [hero](const ActionEvent& event) {
        return event.entity == hero && event.phase == ActionPhase::End;
    }));
}

// 帧调度会清理事实队列，端到端用表现载荷收集残影顺序。
void appendPresentedGhosts(World& world, Entity hero, std::vector<Fixed>& values)
{
    for (const auto& event : world.ecs().singleton<PresentationEvents>().events)
        if (event.entity == hero)
            if (const auto* ghost = std::get_if<Ghost>(&event.payload))
                values.push_back(ghost->durationMs);
}

// 精确定位中断边界；第二段仍使用正式片段与施法上下文。
void beginGhostFixture(World& world, Entity hero, int32_t clipId, bool deferAdvance)
{
    // 越过出生帧的阶段门槛，让直接系统调用只受片段边界控制。
    world.ecs().singleton<WorldClock>().frame = 1;
    world.ecs().get<RoleStateComponent>(hero).state = RoleStateId::Attack;
    world.ecs().singleton<EventQueue<CueEvent>>().clear();
    world.ecs().singleton<EventQueue<ActionEvent>>().clear();
    skill::rules::beginCast(world, hero, baseGhostSkill(world, hero), deferAdvance);
    if (clipId != 920980)
    {
        timeline::rules::exitClip(world, hero);
        world.ecs().singleton<EventQueue<CueEvent>>().clear();
        world.ecs().singleton<EventQueue<ActionEvent>>().clear();
        world.ecs().get<ActionTimelineComponent>(hero).index = 1;
        REQUIRE(timeline::rules::enterClip(world, hero, clipId, false, deferAdvance));
    }
    world.ecs().singleton<EventQueue<CastEvent>>().clear();
}

// 只在用例作用域内覆盖特效片段，保持按键排序并在断言提前退出时恢复整表。
class ScopedGhostEffectClip
{
public:
    // 保存正式表并安装合成片段，不改动同 id 的角色片段。
    explicit ScopedGhostEffectClip(conf::battle::EffectClipDef clip) : m_original(rows())
    {
        auto& table = rows();
        std::erase_if(table, [id = clip.id](const auto& row) { return row.id == id; });
        table.push_back(std::move(clip));
        std::sort(table.begin(), table.end(), [](const auto& left, const auto& right) { return left.id < right.id; });
    }

    // 精确恢复覆盖前的行与顺序，避免影响其它配置用例。
    ~ScopedGhostEffectClip() { rows() = std::move(m_original); }
    ScopedGhostEffectClip(const ScopedGhostEffectClip&) = delete;
    ScopedGhostEffectClip& operator=(const ScopedGhostEffectClip&) = delete;

private:
    // 配置仅在测试作用域内可写。
    static std::vector<conf::battle::EffectClipDef>& rows()
    {
        return const_cast<std::vector<conf::battle::EffectClipDef>&>(
            conf::Config::instance().table<conf::battle::EffectClipDef>());
    }

    // 覆盖前的完整特效片段表。
    std::vector<conf::battle::EffectClipDef> m_original;
};
}  // namespace

TEST_CASE("skill ghost cues retain zero and positive values while sentinel clips have no cue")
{
    loadGhostAssets();
    const auto& config = conf::Config::instance();
    const auto& base   = config.get<conf::battle::SkillDef>(920180);
    const auto& variant = config.get<conf::battle::SkillDef>(940080);
    const auto& effect = config.get<conf::battle::EffectDef>(920520);
    REQUIRE(base.sequences.size() == 1);
    CHECK(base.sequences.front() == std::vector<int32_t>{920980, 920990, 921000});
    REQUIRE_FALSE(variant.sequences.empty());
    REQUIRE_FALSE(variant.sequences.front().empty());
    CHECK(variant.sequences.front().front() == 940300);

    for (const int32_t clipId : {920980, 920990, 940300, 930780, 921000})
    {
        CAPTURE(clipId);
        const auto& clip = config.get<conf::battle::ClipDef>(clipId);
        size_t count = 0;
        for (const auto& cue : clip.cues)
        {
            if (cue.kind != conf::battle::ClipCueKind::Ghost)
                continue;
            ++count;
            CHECK(cue.frame == 0);
            CHECK(cue.value == (clipId == 930780 ? 1 : 0));
        }
        CHECK(count == (clipId == 921000 ? 0u : 1u));
    }
    REQUIRE_FALSE(effect.clips.empty());
    for (const int32_t clipId : effect.clips)
    {
        const auto& cues = config.get<conf::battle::EffectClipDef>(clipId).cues;
        CHECK(std::none_of(cues.begin(), cues.end(), [](const conf::battle::ClipCue& cue) {
            return cue.kind == conf::battle::ClipCueKind::Ghost;
        }));
    }
}

TEST_CASE("skill ghost cues follow the full input cast through both clips and normal recovery")
{
    World world = makeGhostWorld();
    const Entity hero = ghostHero(world);
    const int32_t index = baseGhostSkill(world, hero);
    const auto& def = conf::Config::instance().get<conf::battle::SkillDef>(920180);
    const auto before = world.ecs().get<HealthComponent>(hero);
    const int32_t chargesBefore = world.ecs().get<SkillBookComponent>(hero).skills[static_cast<size_t>(index)].releaseCount;

    world.tick(inputtest::frameWith(1, inputtest::tapInput(0, InputKey::Hotbar4)));
    REQUIRE(world.ecs().get<SkillCastComponent>(hero).skill == index);
    const auto& health = world.ecs().get<HealthComponent>(hero);
    CHECK(health.mp == before.mp - Fixed::fromInt(def.costMp));
    CHECK(health.ep == before.ep - Fixed::fromInt(def.costEp));
    const auto& runtime = world.ecs().get<SkillBookComponent>(hero).skills[static_cast<size_t>(index)];
    CHECK(runtime.releaseCount == chargesBefore - 1);
    CHECK(runtime.timing);
    CHECK(runtime.cd > Fixed{});

    std::vector<Fixed> ghosts;
    appendPresentedGhosts(world, hero, ghosts);
    CHECK(ghosts == std::vector<Fixed>{"-1"_fx});
    const auto& entered = world.ecs().get<ActionTimelineComponent>(hero);
    CHECK(entered.clipId == 920980);
    CHECK(entered.clipMs == Fixed{});
    CHECK(entered.nextCue == 0);

    std::vector<int32_t> clips{entered.clipId};
    for (int step = 0; step < 600 && world.ecs().get<SkillCastComponent>(hero).skill != kNoSkill; ++step)
    {
        world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
        std::vector<Fixed> frameGhosts;
        appendPresentedGhosts(world, hero, frameGhosts);
        ghosts.insert(ghosts.end(), frameGhosts.begin(), frameGhosts.end());
        const auto& timeline = world.ecs().get<ActionTimelineComponent>(hero);
        const int32_t clipId = timeline.clipId;
        if (clipId != 0 && clips.back() != clipId)
        {
            CHECK(timeline.clipMs == Fixed{});
            CHECK(timeline.nextCue == 0);
            if (clipId == 920990)
                CHECK(frameGhosts == std::vector<Fixed>{Fixed{}, "-1"_fx});
            else
                CHECK(frameGhosts == std::vector<Fixed>{Fixed{}});
            clips.push_back(clipId);
        }
        else
            CHECK(frameGhosts.empty());
    }
    CHECK(world.ecs().get<SkillCastComponent>(hero).skill == kNoSkill);
    CHECK(world.ecs().get<ActionTimelineComponent>(hero).clipId == 0);
    CHECK(clips == std::vector<int32_t>{920980, 920990, 921000});
    CHECK(ghosts == std::vector<Fixed>{"-1"_fx, Fixed{}, "-1"_fx, Fixed{}});

    world.tick(FrameInput{world.frame() + 1, {}, {}, {}});
    std::vector<Fixed> afterEnd;
    appendPresentedGhosts(world, hero, afterEnd);
    CHECK(afterEnd.empty());
}

TEST_CASE("skill ghost cues start once on entry for zero and positive clips without advancing other cues")
{
    for (const int32_t clipId : {920980, 920990, 940300, 930780})
    {
        CAPTURE(clipId);
        World world = makeGhostWorld();
        const Entity hero = ghostHero(world);
        const auto& clip = conf::Config::instance().get<conf::battle::ClipDef>(clipId);
        const auto transform = hashCanonical(world.ecs().get<TransformComponent>(hero));
        const auto resources = hashCanonical(world.ecs().get<HealthComponent>(hero));
        const auto skills = hashCanonical(world.ecs().get<SkillBookComponent>(hero));
        const auto random = hashCanonical(world.ecs().singleton<RngState>());
        world.ecs().singleton<EventQueue<CueEvent>>().clear();
        world.ecs().singleton<EventQueue<SpawnRequest>>().clear();
        REQUIRE(timeline::rules::enterClip(world, hero, clipId, false, true));
        CHECK(ghostCues(world, hero) == std::vector<int32_t>{1});
        CHECK(world.ecs().singleton<EventQueue<CueEvent>>().size() == 1);
        CHECK(world.ecs().singleton<EventQueue<SpawnRequest>>().empty());
        const auto& timeline = world.ecs().get<ActionTimelineComponent>(hero);
        CHECK(timeline.deferAdvance);
        CHECK(timeline.clipMs == Fixed{});
        CHECK(timeline.nextCue == 0);

        runPresentation(world);
        std::vector<Fixed> firstPresentation;
        appendPresentedGhosts(world, hero, firstPresentation);
        CHECK(firstPresentation == std::vector<Fixed>{"-1"_fx});
        CHECK(timeline.clipMs == Fixed{});
        CHECK(timeline.nextCue == 0);

        // 直接规则调用不消费 deferAdvance；该标记由时间轴系统处理。
        timeline::rules::advanceClip(world, hero);
        CHECK(ghostCues(world, hero) == std::vector<int32_t>{1});
        // 其它零帧 cue 仍到第一次推进才触发，保持原有特效和音效顺序。
        std::vector<int32_t> expectedEffects;
        std::vector<int32_t> actualEffects;
        std::vector<std::vector<int32_t>> expectedSounds;
        std::vector<std::vector<int32_t>> actualSounds;
        std::vector<int32_t> expectedDialogs;
        std::vector<int32_t> actualDialogs;
        for (const auto& cue : clip.cues)
        {
            if (cue.frame != 0)
                continue;
            if (cue.kind == conf::battle::ClipCueKind::SpawnEffect && cue.effectId != 0)
                expectedEffects.push_back(cue.effectId);
            if (cue.kind == conf::battle::ClipCueKind::Sound && !cue.soundIds.empty())
                expectedSounds.push_back(cue.soundIds);
            if (cue.kind == conf::battle::ClipCueKind::Dialog && cue.value > 0)
                expectedDialogs.push_back(cue.value);
        }
        for (const auto& request : world.ecs().singleton<EventQueue<SpawnRequest>>().items)
            if (request.owner == hero && request.kind == SpawnKind::Effect)
                actualEffects.push_back(request.configId);
        for (const auto& cue : world.ecs().singleton<EventQueue<CueEvent>>().items)
        {
            if (cue.entity != hero)
                continue;
            if (cue.kind == CueKind::Sound)
                actualSounds.push_back(cue.candidates);
            if (cue.kind == CueKind::Dialogue)
                actualDialogs.push_back(cue.id);
        }
        CHECK(actualEffects == expectedEffects);
        CHECK(actualSounds == expectedSounds);
        CHECK(actualDialogs == expectedDialogs);
        timeline::rules::advanceClip(world, hero);
        CHECK(ghostCues(world, hero) == std::vector<int32_t>{1});
        CHECK(hashCanonical(world.ecs().get<TransformComponent>(hero)) == transform);
        CHECK(hashCanonical(world.ecs().get<HealthComponent>(hero)) == resources);
        CHECK(hashCanonical(world.ecs().get<SkillBookComponent>(hero)) == skills);
        CHECK(hashCanonical(world.ecs().singleton<RngState>()) == random);

        timeline::rules::exitClip(world, hero);
        CHECK(ghostCues(world, hero) == std::vector<int32_t>{1, 0});
        CHECK(world.ecs().get<ActionTimelineComponent>(hero).clipId == 0);
        CHECK(actionEnds(world, hero) == 1);
        timeline::rules::exitClip(world, hero);
        CHECK(ghostCues(world, hero) == std::vector<int32_t>{1, 0});
        CHECK(actionEnds(world, hero) == 1);
    }
}

TEST_CASE("skill ghost cues remain absent throughout sentinel recovery")
{
    World world = makeGhostWorld();
    const Entity hero = ghostHero(world);
    Entity entity = hero;
    SUBCASE("role recovery")
    {
        REQUIRE(timeline::rules::enterClip(world, hero, 921000, false, false));
    }
    SUBCASE("actual effect clip")
    {
        SpawnRequest request;
        request.kind = SpawnKind::Effect;
        request.configId = 920520;
        request.owner = hero;
        request.position = world.ecs().get<TransformComponent>(hero).position;
        entity = life::rules::materialize(world, request, SpawnStage::Lifecycle);
        REQUIRE(entity.value != 0);
        CHECK(world.ecs().has<EffectInfoComponent>(entity));
    }
    CHECK(world.ecs().get<ActionTimelineComponent>(entity).clipMs == Fixed{});
    CHECK(world.ecs().get<ActionTimelineComponent>(entity).nextCue == 0);
    CHECK(ghostCues(world, entity).empty());
    runPresentation(world);
    std::vector<Fixed> firstPresentation;
    appendPresentedGhosts(world, entity, firstPresentation);
    CHECK(firstPresentation.empty());
    timeline::rules::advanceClip(world, entity);
    timeline::rules::advanceClip(world, entity);
    timeline::rules::exitClip(world, entity);
    timeline::rules::exitClip(world, entity);
    CHECK(ghostCues(world, entity).empty());
    CHECK(actionEnds(world, entity) == 1);
}

TEST_CASE("skill ghost cues stop once when either active base clip is interrupted")
{
    for (const int32_t clipId : {920980, 920990})
    {
        CAPTURE(clipId);
        World world = makeGhostWorld();
        const Entity hero = ghostHero(world);
        beginGhostFixture(world, hero, clipId, false);
        CHECK(ghostCues(world, hero) == std::vector<int32_t>{1});
        CHECK(world.ecs().get<ActionTimelineComponent>(hero).nextCue == 0);
        runTimelineRoles(world);
        CHECK(ghostCues(world, hero) == std::vector<int32_t>{1});
        const auto resources = hashCanonical(world.ecs().get<HealthComponent>(hero));
        const auto skills = hashCanonical(world.ecs().get<SkillBookComponent>(hero));
        const auto transform = hashCanonical(world.ecs().get<TransformComponent>(hero));
        const auto random = hashCanonical(world.ecs().singleton<RngState>());

        skill::rules::forceInterrupt(world, hero);
        CHECK(ghostCues(world, hero) == std::vector<int32_t>{1, 0});
        CHECK(world.ecs().get<SkillCastComponent>(hero).skill == kNoSkill);
        CHECK(world.ecs().get<SkillCastComponent>(hero).interrupted);
        CHECK(world.ecs().get<ActionTimelineComponent>(hero).finished);
        CHECK(world.ecs().get<ActionTimelineComponent>(hero).clipId == 0);
        const auto& casts = world.ecs().singleton<EventQueue<CastEvent>>().items;
        REQUIRE(casts.size() == 1);
        CHECK(casts.front().phase == CastPhase::Cancelled);
        CHECK(casts.front().skillId == 920180);
        CHECK(hashCanonical(world.ecs().get<HealthComponent>(hero)) == resources);
        CHECK(hashCanonical(world.ecs().get<SkillBookComponent>(hero)) == skills);
        CHECK(hashCanonical(world.ecs().get<TransformComponent>(hero)) == transform);
        CHECK(hashCanonical(world.ecs().singleton<RngState>()) == random);

        skill::rules::forceInterrupt(world, hero);
        timeline::rules::exitClip(world, hero);
        runTimelineRoles(world);
        CHECK(ghostCues(world, hero) == std::vector<int32_t>{1, 0});
        CHECK(actionEnds(world, hero) == 1);
        CHECK(casts.size() == 1);
    }
}

TEST_CASE("skill ghost cues cancel before first advance with ordered start and stop")
{
    for (const int32_t clipId : {920980, 920990})
    {
        for (const bool consumeDefer : {false, true})
        {
            CAPTURE(clipId);
            CAPTURE(consumeDefer);
            World world = makeGhostWorld();
            const Entity hero = ghostHero(world);
            beginGhostFixture(world, hero, clipId, true);
            auto& timeline = world.ecs().get<ActionTimelineComponent>(hero);
            CHECK(timeline.deferAdvance);
            CHECK(timeline.clipMs == Fixed{});
            CHECK(timeline.nextCue == 0);
            CHECK(ghostCues(world, hero) == std::vector<int32_t>{1});
            const auto resources = hashCanonical(world.ecs().get<HealthComponent>(hero));
            const auto skills = hashCanonical(world.ecs().get<SkillBookComponent>(hero));
            const auto transform = hashCanonical(world.ecs().get<TransformComponent>(hero));
            const auto random = hashCanonical(world.ecs().singleton<RngState>());
            if (consumeDefer)
            {
                runTimelineRoles(world);
                CHECK_FALSE(timeline.deferAdvance);
                CHECK(timeline.clipMs == Fixed{});
                CHECK(timeline.nextCue == 0);
                CHECK(ghostCues(world, hero) == std::vector<int32_t>{1});
            }

            // 同次表现提交可同时包含开始和停止，不要求两者之间发生绘制。
            skill::rules::forceInterrupt(world, hero);
            CHECK(ghostCues(world, hero) == std::vector<int32_t>{1, 0});
            CHECK(timeline.clipId == 0);
            CHECK(timeline.finished);
            CHECK(timeline.clipMs == Fixed{});
            CHECK(timeline.nextCue == 0);
            runPresentation(world);
            std::vector<Fixed> presented;
            appendPresentedGhosts(world, hero, presented);
            CHECK(presented == std::vector<Fixed>{"-1"_fx, Fixed{}});
            CHECK(hashCanonical(world.ecs().get<HealthComponent>(hero)) == resources);
            CHECK(hashCanonical(world.ecs().get<SkillBookComponent>(hero)) == skills);
            CHECK(hashCanonical(world.ecs().get<TransformComponent>(hero)) == transform);
            CHECK(hashCanonical(world.ecs().singleton<RngState>()) == random);
            skill::rules::forceInterrupt(world, hero);
            timeline::rules::exitClip(world, hero);
            runTimelineRoles(world);
            CHECK(ghostCues(world, hero) == std::vector<int32_t>{1, 0});
            CHECK(actionEnds(world, hero) == 1);
        }
    }
}

TEST_CASE("skill ghost cues on synthetic effect clips start immediately and stop once without replaying frame zero")
{
    for (const int32_t ghostValue : {0, 1})
    {
        for (const bool exitBeforeAdvance : {false, true})
        {
            CAPTURE(ghostValue);
            CAPTURE(exitBeforeAdvance);
            World world = makeGhostWorld();
            const Entity hero = ghostHero(world);
            const auto& config = conf::Config::instance();
            const auto& effectDef = config.get<conf::battle::EffectDef>(920520);
            REQUIRE_FALSE(effectDef.clips.empty());

            // 角色命名空间的同 id 行没有 Ghost，错误读表会丢掉开始或停止。
            const int32_t clipId = 921000;
            const auto& roleClip = config.get<conf::battle::ClipDef>(clipId);
            REQUIRE(std::none_of(roleClip.cues.begin(), roleClip.cues.end(), [](const auto& cue) {
                return cue.kind == conf::battle::ClipCueKind::Ghost;
            }));
            const auto originalRoleClip = hashCanonical(roleClip);
            const auto originalEffectClips = hashCanonical(config.table<conf::battle::EffectClipDef>());

            conf::battle::EffectClipDef clip;
            clip.id = clipId;
            clip.motion = config.get<conf::battle::EffectClipDef>(effectDef.clips.front()).motion;
            clip.rate = "1"_fx;
            clip.loops = "-1"_fx;
            clip.displacementId = -1;
            conf::battle::ClipCue sound;
            sound.kind = conf::battle::ClipCueKind::Sound;
            sound.soundIds = {5204, 5206};
            conf::battle::ClipCue ghost;
            ghost.kind = conf::battle::ClipCueKind::Ghost;
            ghost.value = ghostValue;
            conf::battle::ClipCue child;
            child.kind = conf::battle::ClipCueKind::SpawnEffect;
            child.effectId = effectDef.id;
            clip.cues = {sound, ghost, child};

            SpawnRequest request;
            request.kind = SpawnKind::Effect;
            request.configId = effectDef.id;
            request.owner = hero;
            request.position = world.ecs().get<TransformComponent>(hero).position;
            const Entity effect = life::rules::materialize(world, request, SpawnStage::Lifecycle);
            REQUIRE(effect.value != 0);
            REQUIRE(world.ecs().has<EffectInfoComponent>(effect));
            CHECK(world.ecs().get<IdentityComponent>(effect).kind == SpawnKind::Effect);
            CHECK(world.ecs().get<EffectInfoComponent>(effect).owner == hero);
            timeline::rules::exitClip(world, effect);
            world.ecs().singleton<EventQueue<CueEvent>>().clear();
            world.ecs().singleton<EventQueue<ActionEvent>>().clear();
            world.ecs().singleton<EventQueue<SpawnRequest>>().clear();
            const auto resources = hashCanonical(world.ecs().get<HealthComponent>(hero));
            const auto skills = hashCanonical(world.ecs().get<SkillBookComponent>(hero));
            const auto transform = hashCanonical(world.ecs().get<TransformComponent>(effect));
            const auto ownership = hashCanonical(world.ecs().get<EffectInfoComponent>(effect));
            const auto random = hashCanonical(world.ecs().singleton<RngState>());

            {
                ScopedGhostEffectClip overrideClip(clip);
                CHECK(hashCanonical(config.get<conf::battle::EffectClipDef>(clipId)) == hashCanonical(clip));
                CHECK(hashCanonical(config.get<conf::battle::ClipDef>(clipId)) == originalRoleClip);
                auto& timeline = world.ecs().get<ActionTimelineComponent>(effect);
                timeline.clips = {clipId};
                timeline.index = 0;
                REQUIRE(timeline::rules::enterClip(world, effect, clipId, true, true));
                CHECK(timeline.clipId == clipId);
                CHECK(timeline.clipMs == Fixed{});
                CHECK(timeline.nextCue == 0);
                CHECK(timeline.deferAdvance);
                CHECK(ghostCues(world, effect) == std::vector<int32_t>{1});
                CHECK(world.ecs().singleton<EventQueue<CueEvent>>().size() == 1);
                CHECK(world.ecs().singleton<EventQueue<SpawnRequest>>().empty());
                runPresentation(world);
                std::vector<Fixed> firstPresentation;
                appendPresentedGhosts(world, effect, firstPresentation);
                CHECK(firstPresentation == std::vector<Fixed>{"-1"_fx});
                CHECK(timeline.nextCue == 0);

                if (!exitBeforeAdvance)
                {
                    CHECK_FALSE(timeline::rules::advanceClip(world, effect));
                    CHECK(ghostCues(world, effect) == std::vector<int32_t>{1});
                    CHECK(timeline.nextCue == static_cast<int32_t>(clip.cues.size()));
                    const auto& cues = world.ecs().singleton<EventQueue<CueEvent>>().items;
                    REQUIRE(cues.size() == 2);
                    CHECK(cues.back().entity == effect);
                    CHECK(cues.back().kind == CueKind::Sound);
                    CHECK(cues.back().candidates == sound.soundIds);
                    CHECK(cues.back().param == clipId);
                    CHECK_FALSE(cues.back().stopLoop);
                    const auto& children = world.ecs().singleton<EventQueue<SpawnRequest>>().items;
                    REQUIRE(children.size() == 1);
                    CHECK(children.front().kind == SpawnKind::Effect);
                    CHECK(children.front().configId == child.effectId);
                    CHECK(children.front().owner == hero);
                    for (int advance = 0; advance < 3; ++advance)
                    {
                        CHECK_FALSE(timeline::rules::advanceClip(world, effect));
                        CHECK(ghostCues(world, effect) == std::vector<int32_t>{1});
                        CHECK(cues.size() == 2);
                        CHECK(children.size() == 1);
                    }
                }
                else
                {
                    CHECK(timeline.clipMs == Fixed{});
                    CHECK(timeline.nextCue == 0);
                }

                timeline::rules::exitClip(world, effect);
                CHECK(ghostCues(world, effect) == std::vector<int32_t>{1, 0});
                CHECK(timeline.clipId == 0);
                CHECK(actionEnds(world, effect) == 1);
                const auto cueCount = world.ecs().singleton<EventQueue<CueEvent>>().size();
                timeline::rules::exitClip(world, effect);
                CHECK(ghostCues(world, effect) == std::vector<int32_t>{1, 0});
                CHECK(world.ecs().singleton<EventQueue<CueEvent>>().size() == cueCount);
                CHECK(actionEnds(world, effect) == 1);
                CHECK(hashCanonical(world.ecs().get<HealthComponent>(hero)) == resources);
                CHECK(hashCanonical(world.ecs().get<SkillBookComponent>(hero)) == skills);
                CHECK(hashCanonical(world.ecs().get<TransformComponent>(effect)) == transform);
                CHECK(hashCanonical(world.ecs().get<EffectInfoComponent>(effect)) == ownership);
                CHECK(hashCanonical(world.ecs().singleton<RngState>()) == random);
            }
            CHECK(hashCanonical(config.table<conf::battle::EffectClipDef>()) == originalEffectClips);
            CHECK(hashCanonical(config.get<conf::battle::ClipDef>(clipId)) == originalRoleClip);
        }
    }
}
