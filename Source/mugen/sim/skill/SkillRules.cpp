#include "mugen/sim/skill/SkillRules.h"
#include "mugen/sim/skill/SkillRulesInternal.h"
#include "mugen/sim/skill/TimelineRules.h"
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/motion/DisplacementRules.h"
#include "mugen/sim/base/Rng.h"
#include "mugen/sim/role/RoleState.h"
#include "mugen/sim/life/EntityFactory.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/ProfessionRules.h"
#include "mugen/conf/tables/LoadoutTables.h"
#include "mugen/conf/tables/SkillTables.h"
#include "mugen/conf/GameDef.h"
#include "mugen/conf/BattleConst.h"
#include "mugen/conf/battle/AiDef.h"
#include "mugen/conf/battle/EffectDef.h"
#include "mugen/conf/battle/RoleDef.h"
#include "mugen/conf/battle/CommandDef.h"
#include "mugen/conf/tables/InputTables.h"
#include <algorithm>
#include <optional>
#include <string>

namespace mugen::sim
{
// SkillBookComponent::find 实现：按条目键 + 步骤 + 链 + 模式查找技能下标。
int32_t SkillBookComponent::find(SkillEntryKey slot, int32_t step, int32_t link, int32_t mode) const
{
    for (size_t i = 0; i < skills.size(); ++i)
        if (entries[static_cast<size_t>(skills[i].slot)] == slot && skills[i].step == step &&
            skills[i].link == link && skills[i].mode == mode)
            return static_cast<int32_t>(i);
    return kNoSkill;
}

namespace
{
using namespace skill::rules::detail;

// 指令按键 → 逻辑键。
InputKey commandKey(conf::battle::CommandKey key)
{
    switch (key)
    {
    case conf::battle::CommandKey::Attack:
        return InputKey::Attack;
    case conf::battle::CommandKey::Jump:
        return InputKey::Jump;
    case conf::battle::CommandKey::Skill:
        return InputKey::Skill;
    }
    return InputKey::None;
}

// 指令方向 → 屏幕绝对方向；facing 为首步那一帧的朝向（-1 或 1），横向分量随朝向翻转。
InputDirection absoluteDirection(conf::battle::CommandDirection direction, int32_t facing)
{
    const bool right = facing >= 0;
    switch (direction)
    {
    case conf::battle::CommandDirection::Up:
        return InputDirection::Up;
    case conf::battle::CommandDirection::Down:
        return InputDirection::Down;
    case conf::battle::CommandDirection::Back:
        return right ? InputDirection::Left : InputDirection::Right;
    case conf::battle::CommandDirection::Forward:
        return right ? InputDirection::Right : InputDirection::Left;
    case conf::battle::CommandDirection::UpBack:
        return right ? InputDirection::UpLeft : InputDirection::UpRight;
    case conf::battle::CommandDirection::UpForward:
        return right ? InputDirection::UpRight : InputDirection::UpLeft;
    case conf::battle::CommandDirection::DownBack:
        return right ? InputDirection::DownLeft : InputDirection::DownRight;
    case conf::battle::CommandDirection::DownForward:
        return right ? InputDirection::DownRight : InputDirection::DownLeft;
    }
    return InputDirection::Neutral;
}

// 是否斜向。
bool isDiagonal(InputDirection direction)
{
    switch (direction)
    {
    case InputDirection::UpRight:
    case InputDirection::DownRight:
    case InputDirection::DownLeft:
    case InputDirection::UpLeft:
        return true;
    case InputDirection::Neutral:
    case InputDirection::Up:
    case InputDirection::Right:
    case InputDirection::Down:
    case InputDirection::Left:
        return false;
    }
    return false;
}

// 历史第 age 新的条目（0 为最新）。
const InputHistoryEntry& historyAt(const PlayerInputStateComponent& input, uint32_t age)
{
    const uint32_t index = (input.historyHead + kInputHistoryCapacity - 1 - age) % kInputHistoryCapacity;
    return input.history[index];
}

// 按假定首步朝向从指定按下边沿向前匹配；历史序号同时隔离冻结期间的后续输入。
std::optional<uint64_t> matchCommandFacing(const PlayerInputStateComponent& input, const conf::battle::CommandDef& def,
                                          InputKey endKey, uint64_t serial, uint64_t floor, uint64_t stepFrames, int32_t facing)
{
    if (serial == 0 || serial < floor || serial >= input.nextHistorySerial ||
        input.nextHistorySerial - 1 - serial >= input.historyCount)
        return std::nullopt;
    uint32_t age = static_cast<uint32_t>(input.nextHistorySerial - 1 - serial);
    if (historyAt(input, age).key != endKey)
        return std::nullopt;
    const uint64_t endFrame     = historyAt(input, age).frame;
    uint64_t laterFrame         = endFrame;
    uint64_t directionEndFrame = endFrame;
    int32_t firstFacing         = historyAt(input, age).facing;
    ++age;
    for (size_t step = def.steps.size() - 1; step-- > 0;)
    {
        const auto& want             = def.steps[step];
        const bool repeatedDirection = want.kind == conf::battle::CommandStepKind::Direction &&
                                       def.steps[step + 1].kind == conf::battle::CommandStepKind::Direction &&
                                       want.direction == def.steps[step + 1].direction;
        bool neutralBetween = false;
        bool found          = false;
        for (; age < input.historyCount; ++age)
        {
            const auto& entry = historyAt(input, age);
            if (input.nextHistorySerial - 1 - age < floor)
                return std::nullopt;
            // 方向持续到下一次方向变化；仍按住时以后一指令步骤为界。等待窗从前一步完成算起，
            // 不把按住方向的时长算成等待；按键步骤是瞬时边沿。只读终键之前的历史，避免冻结后借用未来输入。
            const uint64_t completionFrame =
                entry.key == InputKey::None ? std::min(laterFrame, directionEndFrame) : entry.frame;
            if (entry.key == InputKey::None)
                directionEndFrame = entry.frame;
            if (want.kind == conf::battle::CommandStepKind::Key)
            {
                if (entry.key == commandKey(want.key))
                {
                    if (laterFrame - completionFrame > stepFrames)
                        return std::nullopt;
                    found = true;
                    break;
                }
                continue;  // 方向变化与其他按键都不打断按键步骤。
            }
            if (entry.key != InputKey::None)
                continue;  // 按键条目不打断方向步骤。
            const InputDirection target = absoluteDirection(want.direction, facing);
            if (entry.direction == target)
            {
                if ((repeatedDirection && !neutralBetween) || laterFrame - completionFrame > stepFrames)
                    return std::nullopt;
                found = true;
                break;
            }
            // 连续相同方向必须经 Neutral 松开；任何不同的非 Neutral 方向都打断，斜向绕回不能算双击。
            // 不同方向之间仍可跳过未要求的斜向，允许键盘从下转前时经过右下。
            if (entry.direction == InputDirection::Neutral)
            {
                neutralBetween = true;
                continue;
            }
            const bool requiredDiagonal = std::any_of(def.steps.begin(), def.steps.end(), [&](const auto& step) {
                return step.kind == conf::battle::CommandStepKind::Direction &&
                       absoluteDirection(step.direction, facing) == entry.direction;
            });
            if (!repeatedDirection && isDiagonal(entry.direction) && !requiredDiagonal)
                continue;
            return std::nullopt;
        }
        if (!found)
            return std::nullopt;
        laterFrame  = historyAt(input, age).frame;
        firstFacing = historyAt(input, age).facing;
        ++age;
    }
    // 朝向在首步那一帧锁定。
    if (firstFacing != facing)
        return std::nullopt;
    return serial;
}

// 首步的朝向只有左右两种，匹配完成后用首步记录验证假定值。
std::optional<uint64_t> matchCommand(const PlayerInputStateComponent& input, const conf::battle::CommandDef& def,
                                     InputKey endKey, uint64_t serial, uint64_t floor, uint64_t stepFrames)
{
    if (const auto frame = matchCommandFacing(input, def, endKey, serial, floor, stepFrames, 1))
        return frame;
    return matchCommandFacing(input, def, endKey, serial, floor, stepFrames, -1);
}

// 最后创建且仍有效的控制特效对应角色当前控制；不持久保存额外句柄。
Entity currentControlledEffect(const World& world, Entity owner)
{
    Entity controlled;
    world.ecs().each<EffectInfoComponent>([&](Entity effect, const EffectInfoComponent& info) {
        if (info.owner != owner || world.ecs().has<DespawningComponent>(effect) ||
            world.ecs().has<InactiveComponent>(effect))
            return;
        const auto* def = conf::Config::instance().find<conf::battle::EffectDef>(info.configId);
        if (def && def->control == 1)
            controlled = effect;
    });
    return controlled;
}

// 接受 Dodge 的释放不进入后继链；旧片段退出可能已经为该实体排队回收。
void releaseControlledEffect(World& world, Entity controlled)
{
    if (controlled.value == 0)
        return;
    world.ecs().get<EffectInfoComponent>(controlled).next = false;
    life::rules::despawn(world, controlled, DespawnReason::Interrupted);
}


// 技能动作列使用五个相对方向：前/后共用第 0 列，前上/后上共用第 1 列，前下/后下共用第 2 列，
// 上和下分别使用第 3、4 列。无摇杆输入也使用第 0 列。
enum class RelativeDirection : uint8_t
{
    None,
    Front,
    FrontUp,
    FrontDown,
    Up,
    Down,
    Back,
    BackUp,
    BackDown,
};

// 将当前摇杆意图按角色朝向转换为相对方向。
RelativeDirection relativeDirection(const MoveIntent& move, int32_t towardX)
{
    if (move.quadrant == ControlQuadrant::None)
        return RelativeDirection::None;

    const bool horizontal = hasHorizontal(move.angle);
    const bool vertical   = hasVertical(move.angle);
    const int32_t x       = horizontal ? vectorX(move.quadrant) * (towardX < 0 ? -1 : 1) : 0;
    const int32_t z       = vertical ? vectorZ(move.quadrant) : 0;
    if (x > 0 && z > 0)
        return RelativeDirection::FrontUp;
    if (x > 0 && z < 0)
        return RelativeDirection::FrontDown;
    if (x < 0 && z > 0)
        return RelativeDirection::BackUp;
    if (x < 0 && z < 0)
        return RelativeDirection::BackDown;
    if (x > 0)
        return RelativeDirection::Front;
    if (x < 0)
        return RelativeDirection::Back;
    return z > 0 ? RelativeDirection::Up : RelativeDirection::Down;
}

// 选择 action_ids 的零基方向列。多数技能只配置第 0 列；摇杆带竖直分量时列缺失则回退到第 0 列，避免已扣资源却没有动作。
// sequences 完全为空是配置错误，由 converter 拒绝，sim 不发明时间轴。
std::optional<size_t> pickSequenceColumn(const conf::battle::SkillDef& def, RelativeDirection direction)
{
    size_t column = 0;
    switch (direction)
    {
    case RelativeDirection::None:
    case RelativeDirection::Front:
    case RelativeDirection::Back:
        column = 0;
        break;
    case RelativeDirection::FrontUp:
    case RelativeDirection::BackUp:
        column = 1;
        break;
    case RelativeDirection::FrontDown:
    case RelativeDirection::BackDown:
        column = 2;
        break;
    case RelativeDirection::Up:
        column = 3;
        break;
    case RelativeDirection::Down:
        column = 4;
        break;
    }
    if (def.sequences.empty())
        return std::nullopt;
    if (column >= def.sequences.size())
        column = 0;
    return column;
}


// 开始冷却：PVP 取 pvpCd，次数制且已在冷却时只续计时。
void startCooldown(World& world, Entity entity, SkillRuntime& skill, const SkillBookComponent& book)
{
    const auto* def = conf::Config::instance().find<conf::battle::SkillDef>(skill.configId);
    Fixed cdScale   = Fixed::fromInt(1);
    for (const auto& mod : book.mods)
        if (mod.field == conf::battle::SkillModField::CdScale &&
            buff::rules::skillInScope(book, skill, mod, boundSkillForMod(world, entity, mod)))
            cdScale += mod.value;
    const int64_t cdMs = def ? (world.setup().pvp ? def->pvpCdMs : def->cdMs) : 0;
    skill.coldMaxTime = Fixed::fromInt(cdMs) * cdScale;
    skill.timing      = true;
    if (!(skill.cd > Fixed{} && skill.releaseMax > 1))
        skill.cd = skill.coldMaxTime;
    if (!(skill.coldMaxTime > Fixed{} || skill.cd > Fixed{}))
        skill.timing = false;
}

// 给同槽技能追加冷却。
void addColdTime(SkillRuntime& skill, Fixed time)
{
    time *= conf::kColdTimeSale;
    skill.timing = true;
    skill.cd += time;
    skill.coldMaxTime += time;
}

}  // namespace

namespace skill::rules
{
using namespace detail;

bool acceptRun(World& world, Entity entity)
{
    if (const auto* pause = world.ecs().tryGet<PauseComponent>(entity); pause && pause->paused)
        return false;
    if (world.ecs().singleton<RoomState>().paused)
        return false;
    auto& cast = world.ecs().get<SkillCastComponent>(entity);
    if (cast.skill == kNoSkill)
        return false;
    const auto& intent = world.ecs().get<IntentComponent>(entity);
    bool runRequested = intent.move.mode == MoveMode::Run;
    const auto* input = world.ecs().tryGet<PlayerInputStateComponent>(entity);
    const auto* control = world.ecs().tryGet<PlayerControlComponent>(entity);
    const auto* flags = world.ecs().tryGet<StatusFlagsComponent>(entity);
    if (input && control && flags && flags->canControl() && input->direction != InputDirection::Neutral &&
        (control->clickMode == ClickRunMode::Run || input->inRunning))
        runRequested = true;
    if (!runRequested)
        return false;
    const auto& book = world.ecs().get<SkillBookComponent>(entity);
    const auto& current = book.skills[static_cast<size_t>(cast.skill)];
    const auto* def = conf::Config::instance().find<conf::battle::SkillDef>(current.configId);
    if (!def)
        return false;
    if (def->sorder > 30 && !cast.allowInterrupt)
        return false;
    if (def->sorder > 30 && !hasSorderControl(def, 1))
        return false;
    cast.nextRun = true;
    cast.nextSkill = kNoSkill;
    return true;
}

// 按 SkillAi 配置初始化技能运行数据的 AI 闸门字段。
void initSkillAiRuntime(World& world, Entity entity, SkillRuntime& rt, int32_t aiId, bool useRunRate)
{
    const auto* aiRow = aiId > 0 ? conf::Config::instance().find<conf::battle::SkillAiDef>(aiId) : nullptr;
    if (!aiRow)
    {
        rt.aiConfigId = -1;
        return;
    }
    rt.aiConfigId = aiId;
    rt.aiLoadCd   = Fixed::fromInt(aiRow->loadCd);
    rt.aiCheckCd  = {};
    rt.aiUseCount = aiRow->useCount;
    const auto* identity = world.ecs().tryGet<IdentityComponent>(entity);
    const auto* roleDef =
        identity ? conf::Config::instance().find<conf::battle::RoleDef>(identity->configId) : nullptr;
    const Fixed velocity = roleDef ? roleDef->velocity : Fixed{};
    rt.aiMoveDistanceFrame =
        velocity * (useRunRate ? conf::kRunRate : conf::kWalkRate) * kLogicDtMs;
}

// 玩家按键施法被拒绝的诊断（写入 World 调试渠道与 MG_LOG_D；不进快照/哈希）。
void logPlayerCastReject(World& world, Entity entity, InputKey key, const char* reason)
{
    std::string line = "player cast rejected entity ";
    line += std::to_string(entity.value);
    line += " key ";
    line += std::to_string(static_cast<uint32_t>(key));
    line += " reason ";
    line += reason;
    MG_LOG_D("{}", line);
    world.appendDebug(std::move(line));
}

namespace
{
// 仅为地面玩家英雄的按下沿保留一次真实技能拒绝反馈；不改变施法判定状态。
void emitCastRejected(World& world, Entity entity, InputKey key, KeyEdge edge, CastSource source, int32_t skillIndex,
                      CastAvailability availability)
{
    if (source != CastSource::PlayerKey || edge != KeyEdge::Pressed || skillIndex == kNoSkill ||
        availability == CastAvailability::Ok)
        return;
    const auto& identity  = world.ecs().get<IdentityComponent>(entity);
    const auto& state     = world.ecs().get<RoleStateComponent>(entity);
    const auto& cast      = world.ecs().get<SkillCastComponent>(entity);
    const auto& transform = world.ecs().get<TransformComponent>(entity);
    if (identity.kind != SpawnKind::Role || identity.roleType != EntityRoleType::kHero || !identity.playerSlot ||
        transform.position.y != Fixed{} || cast.skill != kNoSkill || cast.nextSkill != kNoSkill)
        return;
    if (state.state != RoleStateId::Idle && state.state != RoleStateId::Walk && state.state != RoleStateId::Run)
        return;
    CueEvent event;
    event.entity = entity;
    event.kind   = CueKind::CastRejected;
    event.param  = static_cast<int32_t>(key);
    world.ecs().singleton<EventQueue<CueEvent>>().push(event);
}
}  // namespace

namespace
{
// 施放查询失败原因的稳定英文名，供调试日志使用。
const char* castAvailabilityName(CastAvailability value)
{
    switch (value)
    {
    case CastAvailability::Ok:
        return "Ok";
    case CastAvailability::NoSkill:
        return "NoSkill";
    case CastAvailability::CrazyActive:
        return "CrazyActive";
    case CastAvailability::CrazyCasting:
        return "CrazyCasting";
    case CastAvailability::PvpForbidden:
        return "PvpForbidden";
    case CastAvailability::HitRestricted:
        return "HitRestricted";
    case CastAvailability::CannotBreak:
        return "CannotBreak";
    case CastAvailability::CannotControl:
        return "CannotControl";
    case CastAvailability::Silenced:
        return "Silenced";
    case CastAvailability::Cooldown:
        return "Cooldown";
    case CastAvailability::SlotDisabled:
        return "SlotDisabled";
    case CastAvailability::InsufficientMp:
        return "InsufficientMp";
    case CastAvailability::InsufficientEp:
        return "InsufficientEp";
    case CastAvailability::SkillAiRejected:
        return "SkillAiRejected";
    }
    return "Unknown";
}
}  // namespace


// 松开发起施法的键：HoldRelease 条目切到松开动作序列（方向列与按下段同规则选取）。
void releaseHeldCast(World& world, Entity entity, InputKey key)
{
    auto& cast = world.ecs().get<SkillCastComponent>(entity);
    if (cast.nextCastKey == key && key != InputKey::None)
        cast.nextKeyReleased = true;
    if (cast.skill == kNoSkill || cast.castKey != key)
        return;
    cast.castKey     = InputKey::None;
    const auto& book = world.ecs().get<SkillBookComponent>(entity);
    const auto& skill = book.skills[static_cast<size_t>(cast.skill)];
    const conf::SkillLeafId leafId = skill.leafId;
    if (leafId == conf::SkillLeafId::None ||
        conf::Config::instance().getById<conf::SkillLeafConfig>(leafId).castMode != conf::EnumSkillCastMode::HoldRelease)
        return;
    const auto& def = conf::Config::instance().getById<conf::battle::SkillDef>(skill.configId);
    timeline::rules::exitClip(world, entity);
    ActionTimelineComponent timeline;
    const auto& intent    = world.ecs().get<IntentComponent>(entity);
    const auto& transform = world.ecs().get<TransformComponent>(entity);
    const RelativeDirection direction = relativeDirection(intent.move, transform.towardX);
    if (const auto column = pickSequenceColumn(def, direction); column && *column < def.releaseSequences.size())
        timeline.clips = def.releaseSequences[*column];
    world.ecs().get<ActionTimelineComponent>(entity) = std::move(timeline);
    auto& clips = world.ecs().get<ActionTimelineComponent>(entity).clips;
    if (clips.empty() || !timeline::rules::enterClip(world, entity, clips.front(), false, true))
        endCast(world, entity);
}

// 指令识别：key 的按下边沿上，按已排好的候选顺序取第一个匹配且可施放的指令；命中后消耗参与匹配的历史。
bool tryCommand(World& world, Entity entity, InputKey key, uint64_t serial)
{
    auto* input = world.ecs().tryGet<PlayerInputStateComponent>(entity);
    if (!input)
        return false;
    const auto& config      = conf::Config::instance();
    const uint64_t stepFrames = static_cast<uint64_t>(config.getById<conf::InputRuleConfig>(conf::kInputRuleId).commandStepFrames);
    auto& book = world.ecs().get<SkillBookComponent>(entity);
    for (size_t i = 0; i < book.commands.size(); ++i)
    {
        const CommandCandidate candidate = book.commands[i];
        const auto& def = config.getById<conf::battle::CommandDef>(candidate.leafId);
        if (commandKey(def.steps.back().key) != key)
            continue;
        const auto endSerial = matchCommand(*input, def, key, serial, book.commandHistoryFloor, stepFrames);
        if (!endSerial)
            continue;
        const int32_t next = resolveCastSkill(world, entity, book.entries[static_cast<size_t>(candidate.slot)]);
        const auto prepared = prepareCast(world, entity, next, CastSource::Command, key);
        if (!prepared)
            continue;
        if (commitCast(world, entity, *prepared))
        {
            book.commandHistoryFloor = *endSerial + 1;
            return true;
        }
    }
    return false;
}

// 按键请求 → 槽位处理（唯一入口）：松开边沿只处理 HoldRelease；按下边沿先查指令，再查键的本义；
// 普攻在跑动或冲刺未结束时改走冲刺槽。
bool resolveKeyPress(World& world, Entity entity, InputKey key, KeyEdge edge, CastSource source, uint64_t historySerial)
{
    switch (edge)
    {
    case KeyEdge::Released:
        releaseHeldCast(world, entity, key);
        return false;
    case KeyEdge::Pressed:
        if (source != CastSource::AiDirect && tryCommand(world, entity, key, historySerial))
            return true;
        break;
    case KeyEdge::Held:
        break;
    }
    auto slot = inputEntryKey(key);
    if (!slot)
    {
        if (source != CastSource::AiDirect && edge == KeyEdge::Pressed)
            logPlayerCastReject(world, entity, key, "UnmappedKey");
        return false;
    }
    auto& cast = world.ecs().get<SkillCastComponent>(entity);
    auto& book = world.ecs().get<SkillBookComponent>(entity);
    if (edge == KeyEdge::Held && cast.skill != kNoSkill && cast.castKey == key)
    {
        const conf::SkillLeafId leafId = book.skills[static_cast<size_t>(cast.skill)].leafId;
        if (leafId != conf::SkillLeafId::None && conf::Config::instance().getById<conf::SkillLeafConfig>(leafId).castMode ==
                               conf::EnumSkillCastMode::HoldRelease)
            return false;
    }
    const auto& state = world.ecs().get<RoleStateComponent>(entity);
    if (key == InputKey::Attack)
    {
        const bool sprint = cast.skill != kNoSkill &&
                            book.entries[static_cast<size_t>(book.skills[static_cast<size_t>(cast.skill)].slot)] ==
                                basicActionKey(conf::EnumBasicAction::Sprint) &&
                            !book.skills[static_cast<size_t>(cast.skill)].finally;
        if (sprint || state.state == RoleStateId::Run)
            slot = basicActionKey(conf::EnumBasicAction::Sprint);
    }
    const int32_t next = resolveCastSkill(world, entity, *slot);
    const auto prepared = prepareCast(world, entity, next, source, key);
    if (!prepared)
    {
        // 只记录按下沿：按住重复每帧都会被拒绝（施法中、冷却、沉默等），记录会刷屏。
        if (source != CastSource::AiDirect && edge == KeyEdge::Pressed)
        {
            const auto reason = queryCastAvailability(world, entity, next, source);
            logPlayerCastReject(world, entity, key, castAvailabilityName(reason));
            emitCastRejected(world, entity, key, edge, source, next, reason);
        }
        return false;
    }
    if (!commitCast(world, entity, *prepared))
    {
        if (source != CastSource::AiDirect && edge == KeyEdge::Pressed)
            logPlayerCastReject(world, entity, key, "CommitRejected");
        return false;
    }
    return true;
}

// 准备事件可以改变资源或技能修正，因此可施放性必须在事件之后重新查询。
std::optional<PreparedCast> prepareCast(World& world, Entity entity, int32_t next, CastSource source, InputKey key)
{
    if (queryCastEntry(world, entity, next) != CastAvailability::Ok)
        return std::nullopt;
    const auto& book = world.ecs().get<SkillBookComponent>(entity);
    BuffContext prepare;
    prepare.target  = entity;
    prepare.skillId = book.skills[static_cast<size_t>(next)].configId;
    buff::rules::fire(world, entity, conf::battle::TriggerPoint::BeforePrepareSkill, prepare);
    if (queryCastAvailability(world, entity, next, source) != CastAvailability::Ok)
        return std::nullopt;
    switch (source)
    {
    case CastSource::PlayerKey:
    case CastSource::Command:
        break;
    case CastSource::AiDirect:
    {
        // 抽样、检查间隔和剩余次数属于施放尝试，纯查询不能提前消耗。
        auto& skill = world.ecs().get<SkillBookComponent>(entity).skills[static_cast<size_t>(next)];
        const auto* row = conf::Config::instance().find<conf::battle::SkillAiDef>(skill.aiConfigId);
        if (row)
        {
            skill.aiCheckCd = Fixed::fromInt(row->checkCd);
            if (!(rng::draw(world, rng::DrawKind::SkillAiProb) < Fixed::fromInt(row->prob)))
                return std::nullopt;
            if (skill.aiUseCount > 0)
                --skill.aiUseCount;
        }
        break;
    }
    }
    return PreparedCast{next, key};
}

// 提交已预检的技能下标。
bool commitCast(World& world, Entity entity, const PreparedCast& prepared)
{
    const int32_t next = prepared.skillIndex;
    const InputKey key = prepared.key;
    auto& cast = world.ecs().get<SkillCastComponent>(entity);
    auto& book = world.ecs().get<SkillBookComponent>(entity);
    const bool dodge = slotOf(book, book.skills[static_cast<size_t>(next)]) ==
                       basicActionKey(conf::EnumBasicAction::Dodge);
    const Entity controlled = dodge ? currentControlledEffect(world, entity) : Entity{};
    if (cast.skill == kNoSkill)
    {
        cast.nextCastKey = key;
        cast.nextKeyReleased = false;
        beginCast(world, entity, next);
        if (dodge)
            releaseControlledEffect(world, controlled);
        return true;
    }
    const int32_t current = cast.skill;
    const auto& curSkill  = book.skills[static_cast<size_t>(current)];
    const bool same       = book.skills[static_cast<size_t>(next)].slot == curSkill.slot;
    if (cast.allowInterrupt && isPriority(world, entity, next, current))
    {
        cast.nextSkill   = next;
        cast.nextCastKey = key;
        cast.switched    = true;
    }
    else
    {
        if (same && slotOf(book, curSkill) == basicActionKey(conf::EnumBasicAction::Dodge))
            return false;
        cast.nextSkill   = next;
        cast.nextCastKey = key;
    }
    cast.nextKeyReleased = false;
    if (dodge)
        releaseControlledEffect(world, controlled);
    return true;
}

// 开始一次施法。deferFirstClip 为 true 时本帧时间轴不推进首片段。
void beginCast(World& world, Entity entity, int32_t index, bool deferFirstClip)
{
    auto& book = world.ecs().get<SkillBookComponent>(entity);
    auto& cast = world.ecs().get<SkillCastComponent>(entity);
    auto& skill = book.skills[static_cast<size_t>(index)];
    const auto* def = conf::Config::instance().find<conf::battle::SkillDef>(skill.configId);
    timeline::rules::exitClip(world, entity);
    BuffContext castCtx;
    castCtx.target  = entity;
    castCtx.skillId = skill.configId;
    if (skill.step == 1)
        buff::rules::fire(world, entity, conf::battle::TriggerPoint::BeforeNextSkill, castCtx);
    startCooldown(world, entity, skill, book);
    skill.releaseCount = std::max(0, skill.releaseCount - 1);
    if (skill.step == 1)
        for (auto& other : book.skills)
            if (other.slot == skill.slot && other.link == skill.link && other.mode != skill.mode)
            {
                other.releaseCount = std::max(0, other.releaseCount - 1);
                startCooldown(world, entity, other, book);
            }
    if (skill.link > 1 || skill.step > 1)
        for (size_t i = 0; i < book.skills.size(); ++i)
        {
            if (static_cast<int32_t>(i) == index)
                continue;
            auto& other = book.skills[i];
            if (other.slot == skill.slot && other.link == 1)
                addColdTime(other, skill.cd);
        }
    cast.skill            = index;
    const bool keyReleased = cast.nextKeyReleased;
    cast.nextKeyReleased = false;
    cast.castKey          = cast.nextCastKey;
    cast.nextCastKey      = InputKey::None;
    cast.nextSkill        = kNoSkill;
    cast.nextRun          = false;
    cast.allowInterrupt   = false;
    cast.allowExtraInterrupt = false;
    cast.switched           = false;
    cast.interrupted      = false;
    if (def && !cast.crazy && world.ecs().has<HealthComponent>(entity))
    {
        const SkillCost cost = skillCost(world, entity, book, skill, *def);
        {
            auto& health = world.ecs().get<HealthComponent>(entity);
            if (cost.mp > Fixed{})
                health.mp = std::max(Fixed{}, health.mp - cost.mp);
            if (cost.ep > Fixed{})
                health.ep = std::max(Fixed{}, health.ep - cost.ep);
        }
        castCtx.tpSpent = cost.mp;
        buff::rules::fire(world, entity, conf::battle::TriggerPoint::UseTp, castCtx);
        if (cost.ep > Fixed{})
            buff::rules::fire(world, entity, conf::battle::TriggerPoint::UseEp, castCtx);
    }
    buff::rules::fire(world, entity, conf::battle::TriggerPoint::SkillColdStart, castCtx);
    BuffContext beforeCast = castCtx;
    beforeCast.skillId = linkFirstSkillId(world, entity, index);
    buff::rules::fire(world, entity, conf::battle::TriggerPoint::BeforeCastSkill, beforeCast);
    // 建立动作时间轴：玩家按相对朝向选择方向列，AI 与无摇杆输入使用第 0 列。
    ActionTimelineComponent timeline;
    if (def)
    {
        RelativeDirection direction = RelativeDirection::None;
        const auto& intent          = world.ecs().get<IntentComponent>(entity);
        const auto& transform       = world.ecs().get<TransformComponent>(entity);
        if (intent.castSource != CastSource::AiDirect)
            direction = relativeDirection(intent.move, transform.towardX);
        if (const auto column = pickSequenceColumn(*def, direction))
            timeline.clips = def->sequences[*column];
    }
    timeline.index    = 0;
    timeline.finished = false;
    world.ecs().get<ActionTimelineComponent>(entity) = std::move(timeline);
    CastEvent event;
    event.entity  = entity;
    {
        const auto& currentBook = world.ecs().get<SkillBookComponent>(entity);
        const auto& currentSkill = currentBook.skills[static_cast<size_t>(index)];
        event.skillId = currentSkill.configId;
        event.slot = slotOf(currentBook, currentSkill);
    }
    event.phase   = CastPhase::Began;
    world.ecs().singleton<EventQueue<CastEvent>>().push(event);
    auto& clips = world.ecs().get<ActionTimelineComponent>(entity).clips;
    if (clips.empty() || !timeline::rules::enterClip(world, entity, clips.front(), false, deferFirstClip))
        endCast(world, entity);
    else if (keyReleased)
        releaseHeldCast(world, entity, world.ecs().get<SkillCastComponent>(entity).castKey);
}

// 结束当前施法：同步退出当前片段；有缓存下一招则同帧接续。
void endCast(World& world, Entity entity, bool deferNext)
{
    auto& book = world.ecs().get<SkillBookComponent>(entity);
    auto& cast = world.ecs().get<SkillCastComponent>(entity);
    if (cast.skill == kNoSkill)
        return;
    timeline::rules::exitClip(world, entity);
    const auto& skill = book.skills[static_cast<size_t>(cast.skill)];
    BuffContext castCtx;
    castCtx.target  = entity;
    castCtx.skillId = skill.configId;
    BuffContext afterCast = castCtx;
    afterCast.skillId = linkFirstSkillId(world, entity, cast.skill);
    buff::rules::fire(world, entity, conf::battle::TriggerPoint::AfterCastSkill, afterCast);
    if (skill.finally || skill.step >= skill.stepCount)
        buff::rules::fire(world, entity, conf::battle::TriggerPoint::AfterNextSkill, castCtx);
    CastEvent event;
    event.entity  = entity;
    event.skillId = skill.configId;
    event.slot    = slotOf(book, skill);
    event.phase   = CastPhase::Ended;
    world.ecs().singleton<EventQueue<CastEvent>>().push(event);
    int32_t next = cast.nextSkill;
    if (next != kNoSkill)
    {
        cast.nextSkill = kNoSkill;
        const auto& queued = book.skills[static_cast<size_t>(next)];
        if (!cast.crazy && queued.mode == 2 && slotOf(book, queued) == basicActionKey(conf::EnumBasicAction::Attack))
            next = book.find(slotOf(book, queued), queued.step, queued.link, 1);
    }
    if (next != kNoSkill)
    {
        // RoleFsm 在 Timeline 之前切招须 deferNext=true，否则本帧 Timeline 会推进新技首片段。
        beginCast(world, entity, next, deferNext);
    }
    else
    {
        cast.skill  = kNoSkill;
        cast.castKey = InputKey::None;
        cast.nextCastKey = InputKey::None;
        cast.nextKeyReleased = false;
        cast.switched = false;
        auto& timeline = world.ecs().get<ActionTimelineComponent>(entity);
        timeline.finished     = true;
        timeline.deferAdvance = false;
    }
}

// 强制中断当前施法：退出片段 Buff，并立即销毁 autoRelease=0 的特效。
void forceInterrupt(World& world, Entity entity)
{
    if (!world.ecs().has<SkillBookComponent>(entity) || !world.ecs().has<SkillCastComponent>(entity))
        return;
    auto& book = world.ecs().get<SkillBookComponent>(entity);
    auto& cast = world.ecs().get<SkillCastComponent>(entity);
    if (cast.skill == kNoSkill)
        return;
    timeline::rules::exitClip(world, entity);
    displacement::rules::reset(world, entity);
    const auto& skill = book.skills[static_cast<size_t>(cast.skill)];
    const int32_t skillId = skill.configId;
    CastEvent event;
    event.entity  = entity;
    event.skillId = skillId;
    event.slot    = slotOf(book, skill);
    event.phase   = CastPhase::Cancelled;
    world.ecs().singleton<EventQueue<CastEvent>>().push(event);
    cast.skill       = kNoSkill;
    cast.nextSkill   = kNoSkill;
    cast.castKey     = InputKey::None;
    cast.nextCastKey = InputKey::None;
    cast.nextKeyReleased = false;
    cast.switched      = false;
    cast.interrupted = true;
    auto& timeline = world.ecs().get<ActionTimelineComponent>(entity);
    timeline.finished     = true;
    timeline.deferAdvance = false;
    world.ecs().each<EffectInfoComponent, LifetimeComponent>([&](Entity effect, const EffectInfoComponent& info, const LifetimeComponent& life) {
        if (info.owner == entity && info.baseSkillId == skillId && life.autoRelease == 0 &&
            !world.ecs().has<DespawningComponent>(effect))
        {
            world.ecs().add(effect, DespawningComponent{});
            world.ecs().singleton<EventQueue<DespawnRequest>>().push({effect, DespawnReason::Interrupted});
        }
    });
}
}  // namespace skill::rules
}  // namespace mugen::sim
