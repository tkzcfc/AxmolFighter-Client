#include "doctest.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/core/serialize/BinaryArchive.h"

#include <array>
#include <utility>

namespace
{
using namespace mugen;
using namespace mugen::conf;
using namespace mugen::conf::battle;

// 独立的最小归档包括两个索引所需的全部角色，不借用已发货配置。
ConfigArchive semanticFixture()
{
    ConfigArchive archive;
    for (int32_t i = 1; i <= 6; ++i)
    {
        BuffDef row;
        row.id = i;
        row.hitProtectRole = static_cast<HitProtectRole>(i);
        row.admission.target = 1;
        archive.battle_buff.push_back(row);
    }
    for (int32_t i = 1; i <= 2; ++i)
    {
        GoodsConfig row;
        row.id = i;
        row.dropRole = static_cast<GoodsDropRole>(i);
        row.relativePosition = {11,22};
        archive.goods.push_back(row);
    }
    ResSpineConfig spine;
    spine.id = 1;
    spine.scale = Fixed::fromRaw(Fixed::kOne / 4);
    archive.res_spine.push_back(spine);
    ClipDef clip;
    clip.id = 1;
    clip.control.mode = ClipControlMode::MoveNoTurn;
    clip.displacementPolicy.wall = ClipWallPolicy::EndClip;
    clip.displacementPolicy.floor = ClipFloorPolicy::EndClip;
    archive.battle_clip.push_back(clip);
    EffectClipDef effectClip;
    effectClip.id = 1;
    effectClip.control.mode = ClipControlMode::TurnOnly;
    effectClip.displacementPolicy.wall = ClipWallPolicy::Pass;
    archive.battle_effect_clip.push_back(effectClip);
    EffectDef effect;
    effect.id = 1;
    effect.hitTarget = -1;
    archive.battle_effect.push_back(effect);
    AbilityDef ability;
    ability.id = 1;
    ability.events = {TriggerPoint::InitAbility, TriggerPoint::HitFly};
    archive.battle_ability.push_back(ability);
    return archive;
}

// 使用真实归档格式走公开加载边界。
std::vector<uint8_t> semanticBytes(const ConfigArchive& archive)
{
    ByteBuffer buffer;
    for (auto byte : kConfigMagic) buffer.writeByte(byte);
    buffer.writeUint32(kConfigVersion);
    buffer.writeUint64(configSchemaHash());
    BinaryWriter writer(buffer);
    if (!writer.write(archive)) return {};
    writer.finish();
    return {buffer.data(), buffer.data() + buffer.len()};
}

// 拷贝公开只读表以比较完整归档，不访问私有状态。
ConfigArchive currentArchive(const Config& config)
{
    ConfigArchive archive;
#define MG_COPY_SEMANTIC_TABLE(kind, Type, Key) archive.kind = config.table<Type>();
    MG_CONFIG_TABLES(MG_COPY_SEMANTIC_TABLE)
#undef MG_COPY_SEMANTIC_TABLE
    return archive;
}

// 每次失败同时检查全部表存储、嵌套存储、旧字节和两个索引。
void rejectedReload(const ConfigArchive& invalid)
{
    Config config;
    const auto original = semanticFixture();
    REQUIRE(config.loadBytes(semanticBytes(original)));
    std::vector<const void*> pointers;
#define MG_SAVE_SEMANTIC_STORAGE(kind, Type, Key) pointers.push_back(config.table<Type>().data());
    MG_CONFIG_TABLES(MG_SAVE_SEMANTIC_STORAGE)
#undef MG_SAVE_SEMANTIC_STORAGE
    const auto* goods = config.find<GoodsConfig>(1);
    REQUIRE(goods != nullptr);
    const auto* nested = goods->relativePosition.data();
    const auto* buff = config.find<BuffDef>(1);
    auto candidate = invalid;
    // 两个候选索引都与旧值不同，语义失败不能泄漏任何候选状态。
    std::swap(candidate.battle_buff[0].hitProtectRole, candidate.battle_buff[1].hitProtectRole);
    std::swap(candidate.goods[0].dropRole, candidate.goods[1].dropRole);
    CHECK_FALSE(config.loadBytes(semanticBytes(candidate)));
    CHECK(config.loaded());
    size_t index = 0;
#define MG_CHECK_SEMANTIC_STORAGE(kind, Type, Key) CHECK(config.table<Type>().data() == pointers[index++]);
    MG_CONFIG_TABLES(MG_CHECK_SEMANTIC_STORAGE)
#undef MG_CHECK_SEMANTIC_STORAGE
    CHECK(config.find<BuffDef>(1) == buff);
    CHECK(config.find<GoodsConfig>(1) == goods);
    if (config.find<GoodsConfig>(1) == goods) CHECK(goods->relativePosition.data() == nested);
    CHECK(semanticBytes(currentArchive(config)) == semanticBytes(original));
    for (int32_t i = 1; i <= 6; ++i) CHECK(config.hitProtectBuffId(static_cast<HitProtectRole>(i)) == i);
    for (int32_t i = 1; i <= 2; ++i) CHECK(config.goodsDropId(static_cast<GoodsDropRole>(i)) == i);
    Config unloaded;
    CHECK_FALSE(unloaded.loadBytes(semanticBytes(candidate)));
    CHECK_FALSE(unloaded.loaded());
}

TEST_CASE("ai archive resolves sparse tree ids and validates every graph before publication")
{
    auto archive = semanticFixture();
    using Kind = AiNodeKind;
    for (int32_t id : {7, 42})
    {
        AiTreeDef tree;
        tree.id = id;
        tree.nodes = {{10, Kind::Selector, {1}}, {20, Kind::Sequence, {2}}, {30, Kind::Idle, {}}};
        archive.battle_ai_tree.push_back(tree);
        AiDef profile;
        profile.id = 100 + id;
        profile.treeId = id;
        archive.battle_ai.push_back(profile);
    }
    auto& trees = archive.battle_ai_tree;
    auto& profiles = archive.battle_ai;
    Config config;
    REQUIRE(config.loadBytes(semanticBytes(archive)));
    CHECK(config.getById<AiDef>(142).treeId == 42);
    CHECK(config.getById<AiTreeDef>(42).nodes.back().id == 30);

    SUBCASE("shared tree and valid unused tree")
    {
        profiles.back().treeId = 7;
        CHECK(config.loadBytes(semanticBytes(archive)));
        return;
    }
    SUBCASE("zero reference") { profiles.back().treeId = 0; }
    SUBCASE("negative reference") { profiles.back().treeId = -1; }
    SUBCASE("dangling reference") { profiles.back().treeId = 41; }
    SUBCASE("absent tree table") { trees.clear(); }
    SUBCASE("zero tree id") { profiles.clear(); trees.front().id = 0; }
    SUBCASE("negative tree id") { profiles.clear(); trees.front().id = -1; }
    SUBCASE("duplicate tree id") { profiles.clear(); trees.back().id = trees.front().id; }
    SUBCASE("unsorted tree ids") { std::swap(trees.front(), trees.back()); }
    SUBCASE("malformed second tree") { trees.back().nodes.back().id = 10; }
    SUBCASE("malformed unused second tree")
    {
        profiles.pop_back();
        trees.back().nodes.clear();
    }
    rejectedReload(archive);
}

// 第九个容器属于 Ability，其余依次覆盖 Buff 的八个操作向量。
std::vector<BuffOp>& operationVector(ConfigArchive& archive, size_t index)
{
    auto& row = archive.battle_buff.front();
    const std::array<std::vector<BuffOp>*, 9> vectors = {
        &row.persistent, &row.onEnter, &row.onTick, &row.onBegin, &row.onEnd,
        &row.onExit, &row.watch, &row.choicePool, &archive.battle_ability.front().ops};
    return *vectors[index];
}
}  // namespace

TEST_CASE("Packed semantics accepts Area selector 10 and rejects 0 and 11 in every operation vector")
{
    for (size_t vector = 0; vector < 9; ++vector)
    {
        CAPTURE(vector);
        auto archive = semanticFixture();
        BuffOp area;
        area.kind = BuffOpKind::Apply;
        area.to = ApplyTo::Area;
        area.i0 = 10;
        area.ids = {2};
        // Ability 的活动 Apply 路由另有更窄边界；空作用仍校验保留载荷。
        if (vector == 8) area.effect = OpEffect::NoopArtifact;
        operationVector(archive, vector) = {area};
        Config config;
        REQUIRE(config.loadBytes(semanticBytes(archive)));
        CHECK(semanticBytes(currentArchive(config)) == semanticBytes(archive));
        for (const int32_t selector : {0, 11})
        {
            CAPTURE(selector);
            operationVector(archive, vector)[0].i0 = selector;
            rejectedReload(archive);
        }
    }
}

TEST_CASE("Packed semantics keeps active Ability Area routing unsupported")
{
    auto archive = semanticFixture();
    BuffOp area;
    area.kind = BuffOpKind::Apply;
    area.to = ApplyTo::Area;
    area.i0 = 10;
    archive.battle_ability[0].ops = {area};
    rejectedReload(archive);
}

TEST_CASE("Packed semantics checks meaningful payloads in every operation vector")
{
    for (size_t vector = 0; vector < 9; ++vector)
    {
        CAPTURE(vector);
        // 有效样本使用稀疏属性、非默认技能目标、非默认主体和表达式资源。
        auto valid = semanticFixture();
        BuffOp op;
        op.kind = BuffOpKind::Stat;
        op.stat = BuffStat::DragonDrop;
        op.value.kind = ValueKind::MaxRatio;
        op.value.res = ResourceId::Ep;
        op.value.a = Fixed::fromRaw(Fixed::kOne / 2);
        op.when.kind = PredKind::Skill;
        op.when.subject = Subject::Applicator;
        op.when.subKind = static_cast<int32_t>(SkillCheck::OnCooldown);
        op.when.targets = {{sim::SkillEntryKind::Command, 0}, {sim::SkillEntryKind::Hotbar, 12}};
        operationVector(valid, vector).push_back(op);
        Config config;
        REQUIRE(config.loadBytes(semanticBytes(valid)));
        CHECK(config.get<ResSpineConfig>(1).scale.raw == Fixed::kOne / 4);
        for (int mutation = 0; mutation < 8; ++mutation)
        {
            CAPTURE(mutation);
            auto invalid = valid;
            auto& bad = operationVector(invalid, vector).front();
            switch (mutation)
            {
            case 0: bad.stat = static_cast<BuffStat>(107); break;
            case 1: bad.when.subKind = 9; break;
            case 2: bad.when.targets[1].value = 13; break;
            case 3: bad.value.res = ResourceId::None; break;
            case 4: bad.kind = static_cast<BuffOpKind>(29); break;
            case 5: bad.when.subject = static_cast<Subject>(3); break;
            case 6: bad.kind = BuffOpKind::Cooldown; bad.cdMode = CdMode::AddBaseRatio; break;
            case 7:
                bad.kind = BuffOpKind::Watch;
                bad.watch = WatchMode::Edge;
                bad.predicates = {bad.when};
                bad.predicates.front().subKind = 9;
                break;
            }
            rejectedReload(invalid);
        }
    }
}

TEST_CASE("Packed semantics rejects retained modes before publishing either index")
{
    auto invalid = semanticFixture();
    SUBCASE("role control") { invalid.battle_clip[0].control.mode = static_cast<ClipControlMode>(4); }
    SUBCASE("effect control") { invalid.battle_effect_clip[0].control.mode = static_cast<ClipControlMode>(-2); }
    SUBCASE("role wall") { invalid.battle_clip[0].displacementPolicy.wall = static_cast<ClipWallPolicy>(4); }
    SUBCASE("effect wall") { invalid.battle_effect_clip[0].displacementPolicy.wall = static_cast<ClipWallPolicy>(-1); }
    SUBCASE("role floor") { invalid.battle_clip[0].displacementPolicy.floor = static_cast<ClipFloorPolicy>(2); }
    SUBCASE("effect floor") { invalid.battle_effect_clip[0].displacementPolicy.floor = static_cast<ClipFloorPolicy>(-1); }
    SUBCASE("hit target") { invalid.battle_effect[0].hitTarget = 3; }
    SUBCASE("cue kind") { invalid.battle_clip[0].cues.resize(1); invalid.battle_clip[0].cues[0].kind = static_cast<ClipCueKind>(12); }
    SUBCASE("zero scale") { invalid.res_spine[0].scale = {}; }
    SUBCASE("negative scale") { invalid.res_spine[0].scale = Fixed::fromRaw(-1); }
    SUBCASE("Buff condition") { Predicate p; p.kind = PredKind::Misc; p.subKind = 4; invalid.battle_buff[0].activation.conditions = {p}; }
    SUBCASE("Ability condition") { Predicate p; p.kind = PredKind::Skill; p.subKind = 9; invalid.battle_ability[0].conditions = {p}; }
    SUBCASE("trigger hole") { invalid.battle_ability[0].events = {static_cast<TriggerPoint>(29)}; }
    rejectedReload(invalid);
}

TEST_CASE("Packed semantics counts StateTimer entries in the full watch mask")
{
    auto archive = semanticFixture();
    BuffOp timer;
    timer.kind = BuffOpKind::StateTimer;
    timer.state = StateKind::HitFly;
    timer.i0 = 13;
    archive.battle_buff[0].watch.assign(32, timer);
    Config config;
    REQUIRE(config.loadBytes(semanticBytes(archive)));
    CHECK(config.get<BuffDef>(1).watch.size() == 32);
    archive.battle_buff[0].watch.push_back(timer);
    rejectedReload(archive);
}

TEST_CASE("Packed semantics distinguishes ordinary child and Ability selector domains")
{
    for (size_t vector = 0; vector < 8; ++vector)
    {
        auto archive = semanticFixture();
        BuffOp child;
        child.kind = BuffOpKind::Kids;
        child.ids = {2,999999}; // 缺失引用仍可保留；存在的子项必须有有效路由。
        operationVector(archive, vector).push_back(child);
        archive.battle_buff[1].admission.target = 2;
        Config config;
        REQUIRE(config.loadBytes(semanticBytes(archive)));
        archive.battle_buff[1].admission.target = 10;
        rejectedReload(archive);
    }
    for (const int32_t selector : {1,4,5,6,7,9})
    {
        auto archive = semanticFixture();
        archive.battle_buff[1].admission.target = selector;
        BuffOp apply;
        apply.kind = BuffOpKind::Apply;
        apply.to = ApplyTo::EventTarget;
        apply.ids = {2};
        archive.battle_ability[0].ops = {apply};
        Config config;
        REQUIRE(config.loadBytes(semanticBytes(archive)));
        archive.battle_buff[1].admission.target = 2;
        rejectedReload(archive);
    }
}

TEST_CASE("Packed semantics accepts nondefault typed targets and preserves SetCost Noop")
{
    auto archive = semanticFixture();
    BuffOp cooldown;
    cooldown.kind = BuffOpKind::Cooldown;
    cooldown.cdTarget = CdTarget::Demand;
    cooldown.cdMode = CdMode::AddBaseRatio;
    cooldown.value.kind = ValueKind::Const;
    cooldown.value.a = Fixed::fromRaw(-Fixed::kOne / 2);
    cooldown.targets = {{sim::SkillEntryKind::BasicAction, 4}, {sim::SkillEntryKind::Hotbar, 1},
                        {sim::SkillEntryKind::Command, 0}, {sim::SkillEntryKind::Monster, 0},
                        {sim::SkillEntryKind::MonsterSpecial, 3}};
    archive.battle_buff[0].onBegin = {cooldown};
    BuffOp cost;
    cost.kind = BuffOpKind::SetCost;
    cost.effect = OpEffect::NoopCrystal;
    cost.res = ResourceId::Crystal;
    archive.battle_buff[0].choicePool = {cost};
    Config config;
    REQUIRE(config.loadBytes(semanticBytes(archive)));
    for (size_t i = 0; i < cooldown.targets.size(); ++i)
    {
        auto invalid = archive;
        invalid.battle_buff[0].onBegin[0].targets[i].value = -1;
        rejectedReload(invalid);
    }
    std::swap(archive.battle_buff[0].hitProtectRole, archive.battle_buff[1].hitProtectRole);
    std::swap(archive.goods[0].dropRole, archive.goods[1].dropRole);
    REQUIRE(config.loadBytes(semanticBytes(archive)));
    CHECK(config.hitProtectBuffId(HitProtectRole::AirJuggle) == 2);
    CHECK(config.goodsDropId(GoodsDropRole::HpPotion) == 2);
    CHECK(semanticBytes(currentArchive(config)) == semanticBytes(archive));
}

TEST_CASE("Packed semantics validates child selectors for supported expression Remove in every Buff vector")
{
    for (size_t vector = 0; vector < 8; ++vector)
    {
        CAPTURE(vector);
        auto archive = semanticFixture();
        BuffOp removal;
        removal.kind = BuffOpKind::Remove;
        removal.by = RemoveBy::Id;
        removal.to = ApplyTo::ByChildTarget;
        removal.stacks = StackSel::Expr;
        removal.value.kind = ValueKind::Const;
        removal.value.a = Fixed::fromInt(2);
        removal.ids = {2,999999};
        operationVector(archive, vector) = {removal};
        // 表达式子移除使用普通路由，2 与两个端点均为有效选择器。
        for (const int32_t selector : {1,2,9})
        {
            archive.battle_buff[1].admission.target = selector;
            Config config;
            REQUIRE(config.loadBytes(semanticBytes(archive)));
            CHECK(semanticBytes(currentArchive(config)) == semanticBytes(archive));
        }
        for (const int32_t selector : {0,10})
        {
            CAPTURE(selector);
            archive.battle_buff[1].admission.target = selector;
            rejectedReload(archive);
        }
        // 缺失子项继续被忽略；相同坏路由在非活动或自身移除路径下不被读取。
        auto missing = archive;
        operationVector(missing, vector)[0].ids = {999999};
        Config missingConfig;
        REQUIRE(missingConfig.loadBytes(semanticBytes(missing)));
        auto inactive = archive;
        operationVector(inactive, vector)[0].effect = OpEffect::NoopArtifact;
        Config inactiveConfig;
        REQUIRE(inactiveConfig.loadBytes(semanticBytes(inactive)));
        for (const auto destination : {ApplyTo::None, ApplyTo::Self})
        {
            auto local = archive;
            auto& op = operationVector(local, vector)[0];
            op.to = destination;
            op.stacks = StackSel::All;
            Config localConfig;
            REQUIRE(localConfig.loadBytes(semanticBytes(local)));
        }
    }
}

TEST_CASE("Packed semantics checks each predicate subdomain with nondefault valid controls")
{
    const std::array<std::pair<PredKind, int32_t>, 10> predicates = {{
        {PredKind::Motion,4}, {PredKind::Ratio,3}, {PredKind::Delta,5}, {PredKind::RoleType,4},
        {PredKind::Skill,12}, {PredKind::Artifact,2}, {PredKind::Event,6}, {PredKind::Timer,3},
        {PredKind::Misc,5}, {PredKind::HasFlag,13}}};
    for (const auto& [kind, code] : predicates)
    {
        auto archive = semanticFixture();
        Predicate predicate;
        predicate.kind = kind;
        predicate.subject = Subject::EventTarget;
        if (kind == PredKind::HasFlag) predicate.id = code;
        else predicate.subKind = code;
        archive.battle_buff[0].activation.conditions = {predicate};
        archive.battle_ability[0].conditions = {predicate};
        Config config;
        REQUIRE(config.loadBytes(semanticBytes(archive)));
        for (int owner = 0; owner < 2; ++owner)
        {
            auto invalid = archive;
            auto& bad = owner == 0 ? invalid.battle_buff[0].activation.conditions[0] : invalid.battle_ability[0].conditions[0];
            if (kind == PredKind::HasFlag) bad.id = 14;
            else bad.subKind = 99;
            rejectedReload(invalid);
        }
    }
}

TEST_CASE("Packed semantics checks operation modes where their payload is consumed")
{
    for (size_t vector = 0; vector < 9; ++vector)
    {
        for (int mode = 0; mode < 10; ++mode)
        {
            auto archive = semanticFixture();
            BuffOp op;
            switch (mode)
            {
            case 0: op.kind = BuffOpKind::Flag; op.flag = BuffFlag::NotSuperArmor; break;
            case 1: op.kind = BuffOpKind::SkillMod; op.field = SkillModField::DisableArtifact; op.scope = SkillScope::ArtifactSlots; break;
            case 2: op.kind = BuffOpKind::Immune; op.immune = ImmuneSel::All; break;
            case 3: op.kind = BuffOpKind::Visual; op.visual = VisualKind::WhiteFrame; break;
            case 4: op.kind = BuffOpKind::Resource; op.res = ResourceId::Anger; break;
            case 5: op.kind = BuffOpKind::Remove; op.by = RemoveBy::Type; op.stacks = StackSel::Listed; break;
            case 6: op.kind = BuffOpKind::Cooldown; op.cdTarget = CdTarget::BaseSkills; op.cdMode = CdMode::AddBaseRatio; break;
            case 7: op.kind = BuffOpKind::Watch; op.watch = WatchMode::Edge; break;
            case 8: op.kind = BuffOpKind::StateTimer; op.state = StateKind::HitFly; break;
            case 9: op.kind = BuffOpKind::Count; op.countBy = CountBy::Rule; op.stackCmp = StackCmp::Below; break;
            }
            operationVector(archive, vector) = {op};
            Config config;
            REQUIRE(config.loadBytes(semanticBytes(archive)));
            auto& bad = operationVector(archive, vector)[0];
            switch (mode)
            {
            case 0: bad.flag = BuffFlag::None; break;
            case 1: bad.scope = static_cast<SkillScope>(6); break;
            case 2: bad.immune = ImmuneSel::None; break;
            case 3: bad.visual = VisualKind::None; break;
            case 4: bad.res = ResourceId::None; break;
            case 5: bad.by = RemoveBy::None; break;
            case 6: bad.cdMode = CdMode::None; break;
            case 7: bad.watch = WatchMode::None; break;
            case 8: bad.state = StateKind::None; break;
            case 9: bad.countBy = CountBy::None; break;
            }
            rejectedReload(archive);
        }
    }
}
