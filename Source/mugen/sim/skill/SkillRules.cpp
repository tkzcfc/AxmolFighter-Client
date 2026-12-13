#include "mugen/sim/skill/SkillRules.h"
#include "mugen/sim/skill/CastQuery.h"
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
// 同一条目可有多条连携，按步骤、连携和模式定位具体招式。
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

// 将指令终键和中间按键映射到输入历史的逻辑键。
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

// 匹配不同方向时允许跳过指令未要求的斜向。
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
    if (firstFacing != facing)
        return std::nullopt;
    return serial;
}

// 首步的朝向只有左右两种，匹配完成后用首步记录验证假定值。
std::optional<uint64_t> matchCommand(const PlayerInputStateComponent& input, const conf::battle::CommandDef& def,
                                     InputKey endKey, uint64_t serial, uint64_t floor, uint64_t stepFrames)
{
    if (const auto endSerial = matchCommandFacing(input, def, endKey, serial, floor, stepFrames, 1))
        return endSerial;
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

// 闪避获准后禁止受控特效派生后继。旧片段退出时可能已经申请回收该特效。
void releaseControlledEffect(World& world, Entity controlled)
{
    if (controlled.value == 0)
        return;
    world.ecs().get<EffectInfoComponent>(controlled).next = false;
    life::rules::despawn(world, controlled, DespawnReason::Interrupted);
}

// 选取动作序列时使用的相对方向，前后镜像共用一列。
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

// 缺少对应方向时选首列。整组动作为空时交给施法结束分支处理。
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

// 按对战模式和技能修正计算充能周期。多次技能保留已在进行的本轮倒计时。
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

// 跑动获准后顶替排队招式，是否结束当前片段由取消窗口决定。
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

// 初始化 AI 技能的等待时间、次数和单帧距离容差。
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

// 蓄力技能按住时不重复施放，松开时改播释放段。
bool usesHoldRelease(conf::SkillLeafId leafId)
{
    return leafId != conf::SkillLeafId::None &&
           conf::Config::instance().getById<conf::SkillLeafConfig>(leafId).castMode == conf::EnumSkillCastMode::HoldRelease;
}

// 非末段冲刺中的普攻继续走冲刺条目。
bool continuingSprint(const SkillBookComponent& book, int32_t currentIndex)
{
    if (currentIndex == kNoSkill)
        return false;
    const auto& current = book.skills[static_cast<size_t>(currentIndex)];
    return slotOf(book, current) == basicActionKey(conf::EnumBasicAction::Sprint) && !current.finally;
}
}  // namespace

// 按键预检和实际请求必须选择同一条目，才能检查对应连段的消耗。
std::optional<SkillEntryKey> resolvePlayerKeyEntry(const World& world, Entity entity, InputKey key)
{
    if (key == InputKey::Attack)
    {
        const auto& ecs = world.ecs();
        if (continuingSprint(ecs.get<SkillBookComponent>(entity), ecs.get<SkillCastComponent>(entity).skill) ||
            ecs.get<RoleStateComponent>(entity).state == RoleStateId::Run)
            return basicActionKey(conf::EnumBasicAction::Sprint);
    }
    return inputEntryKey(key);
}

// 同键可能同时对应排队招和当前招。先记下排队期间的松开，再处理当前招的释放段。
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
    if (!usesHoldRelease(skill.leafId))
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

// 按技能簿顺序尝试匹配的指令。只有提交成功才消耗截至终键的输入历史。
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

// 仅按下沿尝试指令。指令均未提交时，按键本义仍可发起施法。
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
    const bool reportRejection = source != CastSource::AiDirect && edge == KeyEdge::Pressed;
    const auto slot = resolvePlayerKeyEntry(world, entity, key);
    if (!slot)
    {
        if (reportRejection)
            logPlayerCastReject(world, entity, key, "UnmappedKey");
        return false;
    }
    const auto& cast = world.ecs().get<SkillCastComponent>(entity);
    const auto& book = world.ecs().get<SkillBookComponent>(entity);
    if (edge == KeyEdge::Held && cast.skill != kNoSkill && cast.castKey == key &&
        usesHoldRelease(book.skills[static_cast<size_t>(cast.skill)].leafId))
        return false;

    const int32_t next = resolveCastSkill(world, entity, *slot);
    const auto prepared = prepareCast(world, entity, next, source, key);
    if (!prepared)
    {
        // 准备回调可能改变拒绝原因，按回调后的状态给出反馈。
        if (reportRejection)
        {
            const auto reason = queryCastAvailability(world, entity, next, source);
            logPlayerCastReject(world, entity, key, castAvailabilityName(reason));
            emitCastRejected(world, entity, key, edge, source, next, reason);
        }
        return false;
    }
    if (!commitCast(world, entity, *prepared))
    {
        if (reportRejection)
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

namespace
{
// 一次施法操作只持有角色句柄，连招、按键和计时都由组件保留。
class SkillCaster
{
public:
    // 不提前取组件，强制打断也可能针对没有技能簿的实体。
    SkillCaster(World& world, Entity entity) : m_world(world), m_entity(entity) {}

    // 闪避先记住受控特效，获准后再释放。开始新招时退出旧片段可能已申请回收它。
    bool commit(const PreparedCast& prepared)
    {
        const int32_t requestedIndex = prepared.skillIndex;
        const InputKey requestedKey = prepared.key;
        auto& cast = m_world.ecs().get<SkillCastComponent>(m_entity);
        const auto& book = m_world.ecs().get<SkillBookComponent>(m_entity);
        const auto& requested = book.skills[static_cast<size_t>(requestedIndex)];
        const bool dodge = slotOf(book, requested) == basicActionKey(conf::EnumBasicAction::Dodge);
        const Entity controlled = dodge ? currentControlledEffect(m_world, m_entity) : Entity{};
        if (cast.skill == kNoSkill)
        {
            cast.nextCastKey = requestedKey;
            cast.nextKeyReleased = false;
            begin(requestedIndex, true);
        }
        else
        {
            const int32_t currentIndex = cast.skill;
            const auto& current = book.skills[static_cast<size_t>(currentIndex)];
            const bool sameSlot = requested.slot == current.slot;
            const bool switchAccepted = cast.allowInterrupt && isPriority(m_world, m_entity, requestedIndex, currentIndex);
            if (!switchAccepted && sameSlot && slotOf(book, current) == basicActionKey(conf::EnumBasicAction::Dodge))
                return false;

            cast.nextSkill = requestedIndex;
            cast.nextCastKey = requestedKey;
            // 普通排队保留此前已获准的切招标志。
            if (switchAccepted)
                cast.switched = true;
            cast.nextKeyReleased = false;
        }
        if (dodge)
            releaseControlledEffect(m_world, controlled);
        return true;
    }

    // 先结算次数与资源，再进入首片段。只有进入成功才补交排队期间的松开。
    void begin(int32_t index, bool deferFirstClip)
    {
        auto& book = m_world.ecs().get<SkillBookComponent>(m_entity);
        auto& cast = m_world.ecs().get<SkillCastComponent>(m_entity);
        auto& skill = book.skills[static_cast<size_t>(index)];
        const auto* def = conf::Config::instance().find<conf::battle::SkillDef>(skill.configId);
        timeline::rules::exitClip(m_world, m_entity);

        BuffContext castCtx;
        castCtx.target = m_entity;
        castCtx.skillId = skill.configId;
        if (skill.step == 1)
            buff::rules::fire(m_world, m_entity, conf::battle::TriggerPoint::BeforeNextSkill, castCtx);
        consumeCharges(book, skill, index);
        const bool releasedWhileQueued = activate(cast, index);
        if (def && !cast.crazy && m_world.ecs().has<HealthComponent>(m_entity))
            spendResources(book, skill, *def, castCtx);

        buff::rules::fire(m_world, m_entity, conf::battle::TriggerPoint::SkillColdStart, castCtx);
        BuffContext beforeCast = castCtx;
        beforeCast.skillId = linkFirstSkillId(m_world, m_entity, index);
        buff::rules::fire(m_world, m_entity, conf::battle::TriggerPoint::BeforeCastSkill, beforeCast);

        installTimeline(def);
        emitBegan(index);
        const auto& clips = m_world.ecs().get<ActionTimelineComponent>(m_entity).clips;
        if (clips.empty() || !timeline::rules::enterClip(m_world, m_entity, clips.front(), false, deferFirstClip))
        {
            end(false);
            return;
        }
        if (releasedWhileQueued)
        {
            const InputKey currentKey = m_world.ecs().get<SkillCastComponent>(m_entity).castKey;
            releaseHeldCast(m_world, m_entity, currentKey);
        }
    }

    // 自然结束先发布旧招的结束事实。接招时把首片段的推迟策略交给新招。
    void end(bool deferNext)
    {
        auto& book = m_world.ecs().get<SkillBookComponent>(m_entity);
        auto& cast = m_world.ecs().get<SkillCastComponent>(m_entity);
        if (cast.skill == kNoSkill)
            return;
        timeline::rules::exitClip(m_world, m_entity);
        notifyEnded(book, cast);
        const int32_t queuedIndex = takeQueuedSkill(book, cast);
        if (queuedIndex != kNoSkill)
        {
            begin(queuedIndex, deferNext);
            return;
        }

        cast.skill = kNoSkill;
        cast.castKey = InputKey::None;
        cast.nextCastKey = InputKey::None;
        cast.nextKeyReleased = false;
        cast.switched = false;
        finishTimeline();
    }

    // 强制打断不触发自然结束回调，也不接续排队招式。
    void interrupt()
    {
        if (!m_world.ecs().has<SkillBookComponent>(m_entity) || !m_world.ecs().has<SkillCastComponent>(m_entity))
            return;
        auto& book = m_world.ecs().get<SkillBookComponent>(m_entity);
        auto& cast = m_world.ecs().get<SkillCastComponent>(m_entity);
        if (cast.skill == kNoSkill)
            return;
        timeline::rules::exitClip(m_world, m_entity);
        displacement::rules::reset(m_world, m_entity);
        const auto& skill = book.skills[static_cast<size_t>(cast.skill)];
        const int32_t skillId = skill.configId;
        CastEvent event;
        event.entity  = m_entity;
        event.skillId = skillId;
        event.slot    = slotOf(book, skill);
        event.phase   = CastPhase::Cancelled;
        m_world.ecs().singleton<EventQueue<CastEvent>>().push(event);
        cast.skill           = kNoSkill;
        cast.nextSkill       = kNoSkill;
        cast.castKey         = InputKey::None;
        cast.nextCastKey     = InputKey::None;
        cast.nextKeyReleased = false;
        cast.switched        = false;
        cast.interrupted     = true;
        finishTimeline();
        cancelLinkedEffects(skillId);
    }

private:
    // 首段同步消耗同链其他模式的次数。后续连携或连段还要给本槽首链追加冷却。
    void consumeCharges(SkillBookComponent& book, SkillRuntime& skill, int32_t index)
    {
        startCooldown(m_world, m_entity, skill, book);
        skill.releaseCount = std::max(0, skill.releaseCount - 1);
        if (skill.step == 1)
        {
            for (auto& other : book.skills)
            {
                if (other.slot != skill.slot || other.link != skill.link || other.mode == skill.mode)
                    continue;
                other.releaseCount = std::max(0, other.releaseCount - 1);
                startCooldown(m_world, m_entity, other, book);
            }
        }
        if (skill.link <= 1 && skill.step <= 1)
            return;
        for (size_t i = 0; i < book.skills.size(); ++i)
        {
            if (static_cast<int32_t>(i) == index)
                continue;
            auto& other = book.skills[i];
            if (other.slot == skill.slot && other.link == 1)
                addColdTime(other, skill.cd);
        }
    }

    // 将排队键交给当前招，把提前松开的事实留给首片段进入之后处理。
    bool activate(SkillCastComponent& cast, int32_t index)
    {
        cast.skill = index;
        const bool releasedWhileQueued = cast.nextKeyReleased;
        cast.nextKeyReleased     = false;
        cast.castKey             = cast.nextCastKey;
        cast.nextCastKey         = InputKey::None;
        cast.nextSkill           = kNoSkill;
        cast.nextRun             = false;
        cast.allowInterrupt      = false;
        cast.allowExtraInterrupt = false;
        cast.switched            = false;
        cast.interrupted         = false;
        return releasedWhileQueued;
    }

    // 扣费后同步触发消耗事件。零魔力消耗也触发 UseTp，UseEp 仅在能量消耗为正时触发。
    void spendResources(const SkillBookComponent& book, const SkillRuntime& skill, const conf::battle::SkillDef& def,
                        BuffContext& castCtx)
    {
        const SkillCost cost = skillCost(m_world, m_entity, book, skill, def);
        {
            auto& health = m_world.ecs().get<HealthComponent>(m_entity);
            if (cost.mp > Fixed{})
                health.mp = std::max(Fixed{}, health.mp - cost.mp);
            if (cost.ep > Fixed{})
                health.ep = std::max(Fixed{}, health.ep - cost.ep);
        }
        castCtx.tpSpent = cost.mp;
        buff::rules::fire(m_world, m_entity, conf::battle::TriggerPoint::UseTp, castCtx);
        if (cost.ep > Fixed{})
            buff::rules::fire(m_world, m_entity, conf::battle::TriggerPoint::UseEp, castCtx);
    }

    // 在施法回调后读取摇杆与朝向，AI 直发始终选首列。
    void installTimeline(const conf::battle::SkillDef* def)
    {
        ActionTimelineComponent timeline;
        if (def)
        {
            RelativeDirection direction = RelativeDirection::None;
            const auto& intent          = m_world.ecs().get<IntentComponent>(m_entity);
            const auto& transform       = m_world.ecs().get<TransformComponent>(m_entity);
            if (intent.castSource != CastSource::AiDirect)
                direction = relativeDirection(intent.move, transform.towardX);
            if (const auto column = pickSequenceColumn(*def, direction))
                timeline.clips = def->sequences[*column];
        }
        timeline.index    = 0;
        timeline.finished = false;
        m_world.ecs().get<ActionTimelineComponent>(m_entity) = std::move(timeline);
    }

    // 回调后重新取得技能簿，记录实际步骤的配置和条目。
    void emitBegan(int32_t index)
    {
        CastEvent event;
        event.entity  = m_entity;
        {
            const auto& currentBook = m_world.ecs().get<SkillBookComponent>(m_entity);
            const auto& currentSkill = currentBook.skills[static_cast<size_t>(index)];
            event.skillId = currentSkill.configId;
            event.slot = slotOf(currentBook, currentSkill);
        }
        event.phase   = CastPhase::Began;
        m_world.ecs().singleton<EventQueue<CastEvent>>().push(event);
    }

    // 施法回调用链首身份。是否触发连段结束，在施法回调后按当前步骤判断。
    void notifyEnded(const SkillBookComponent& book, const SkillCastComponent& cast)
    {
        const auto& skill = book.skills[static_cast<size_t>(cast.skill)];
        BuffContext castCtx;
        castCtx.target  = m_entity;
        castCtx.skillId = skill.configId;
        BuffContext afterCast = castCtx;
        afterCast.skillId = linkFirstSkillId(m_world, m_entity, cast.skill);
        buff::rules::fire(m_world, m_entity, conf::battle::TriggerPoint::AfterCastSkill, afterCast);
        if (skill.finally || skill.step >= skill.stepCount)
            buff::rules::fire(m_world, m_entity, conf::battle::TriggerPoint::AfterNextSkill, castCtx);
        CastEvent event;
        event.entity  = m_entity;
        event.skillId = skill.configId;
        event.slot    = slotOf(book, skill);
        event.phase   = CastPhase::Ended;
        m_world.ecs().singleton<EventQueue<CastEvent>>().push(event);
    }

    // 出队时若爆气已结束，按同一连携和步骤查找普通攻击，缺失即不接招。
    int32_t takeQueuedSkill(const SkillBookComponent& book, SkillCastComponent& cast)
    {
        int32_t next = cast.nextSkill;
        if (next != kNoSkill)
        {
            cast.nextSkill = kNoSkill;
            const auto& queued = book.skills[static_cast<size_t>(next)];
            if (!cast.crazy && queued.mode == 2 && slotOf(book, queued) == basicActionKey(conf::EnumBasicAction::Attack))
                next = book.find(slotOf(book, queued), queued.step, queued.link, 1);
        }
        return next;
    }

    // 无接招时结束时间轴，清除尚未消费的首帧推迟标记。
    void finishTimeline()
    {
        auto& timeline = m_world.ecs().get<ActionTimelineComponent>(m_entity);
        timeline.finished = true;
        timeline.deferAdvance = false;
    }

    // 片段退出已申请回收的特效不重复入队。
    void cancelLinkedEffects(int32_t skillId)
    {
        m_world.ecs().each<EffectInfoComponent, LifetimeComponent>(
            [&](Entity effect, const EffectInfoComponent& info, const LifetimeComponent& life) {
                if (info.owner != m_entity || info.baseSkillId != skillId || life.autoRelease != 0 ||
                    m_world.ecs().has<DespawningComponent>(effect))
                    return;
                m_world.ecs().add(effect, DespawningComponent{});
                m_world.ecs().singleton<EventQueue<DespawnRequest>>().push({effect, DespawnReason::Interrupted});
            });
    }

    World& m_world;   // 本次操作所在的战斗世界。
    Entity m_entity;  // 施法角色。
};
}  // namespace

// 提交已准备的请求，不重复准备事件和 AI 抽样。
bool commitCast(World& world, Entity entity, const PreparedCast& prepared)
{
    return SkillCaster(world, entity).commit(prepared);
}

// 在本帧时间轴之前起招时，可推迟首片段的首次推进。
void beginCast(World& world, Entity entity, int32_t index, bool deferFirstClip)
{
    SkillCaster(world, entity).begin(index, deferFirstClip);
}

// 自然结束允许同帧接招。
void endCast(World& world, Entity entity, bool deferNext)
{
    SkillCaster(world, entity).end(deferNext);
}

// 强制取消当前招和排队招。
void forceInterrupt(World& world, Entity entity)
{
    SkillCaster(world, entity).interrupt();
}
}  // namespace skill::rules
}  // namespace mugen::sim
