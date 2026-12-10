#include "mugen/sim/skill/SkillRules.h"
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
// 条目是否可经指令释放（写了指令）。
bool hasCommand(conf::SkillLeafId leafId)
{
    return conf::Config::instance().findById<conf::battle::CommandDef>(leafId) != nullptr;
}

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

// 把一个模式的 next 链加入同一槽位与连携，保留该模式自己的连段长度。
void addModeChain(World& world, Entity entity, SkillBookComponent& book, int32_t slotIndex, int32_t firstId,
                  conf::SkillLeafId leafId, int32_t link, int32_t mode)
{
    int32_t id    = firstId;
    int32_t step  = 1;
    const size_t start = book.skills.size();
    while (id != -1)
    {
        const auto* def = conf::Config::instance().find<conf::battle::SkillDef>(id);
        if (!def)
            break;
        SkillRuntime rt;
        rt.slot         = slotIndex;
        rt.configId     = id;
        rt.leafId       = leafId;
        rt.step         = step;
        rt.link         = link;
        rt.mode         = mode;
        rt.releaseMax   = def->charges == -1 ? 1 : std::max(1, def->charges);
        rt.releaseCount = rt.releaseMax;
        rt.coldMaxTime  = Fixed::fromInt(def->cdMs);
        rt.cd           = {};
        book.skills.push_back(rt);
        if (rt.mode == 1 && def->aiGate > 0)
            skill::rules::initSkillAiRuntime(world, entity, book.skills.back(), def->aiGate, true);
        ++step;
        id = def->next;
    }
    for (size_t i = start; i < book.skills.size(); ++i)
        book.skills[i].stepCount = step - 1;
    if (start < book.skills.size())
        book.skills.back().finally = true;
}

// 同名条目追加连携；Attack 的 Crazy 链共用槽位和连携，仅模式不同。
int32_t addSlotChain(World& world, Entity entity, SkillBookComponent& book, SkillEntryKey slot, int32_t firstId,
                     conf::SkillLeafId leafId)
{
    int32_t slotIndex = kNoSkill;
    int32_t link = 1;
    for (size_t i = 0; i < book.entries.size(); ++i)
    {
        if (book.entries[i] != slot)
            continue;
        slotIndex = static_cast<int32_t>(i);
        for (const auto& skill : book.skills)
            if (skill.slot == slotIndex)
                link = std::max(link, skill.link + 1);
        break;
    }
    if (slotIndex == kNoSkill)
    {
        slotIndex = static_cast<int32_t>(book.entries.size());
        book.entries.emplace_back(slot);
    }
    for (auto& skill : book.skills)
        if (skill.slot == slotIndex)
            skill.finally = false;
    addModeChain(world, entity, book, slotIndex, firstId, leafId, link, 1);
    if (slot == basicActionKey(conf::EnumBasicAction::Attack))
    {
        const auto* def = conf::Config::instance().find<conf::battle::SkillDef>(firstId);
        if (def && def->crazyVariantSkillId > 0)
            addModeChain(world, entity, book, slotIndex, def->crazyVariantSkillId, leafId, link, 2);
    }
    return slotIndex;
}

// 技能配置是否带指定 sorderControl。
bool hasSorderControl(const conf::battle::SkillDef* def, int32_t value)
{
    if (!def)
        return false;
    return std::find(def->sorderControl.begin(), def->sorderControl.end(), value) != def->sorderControl.end();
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

// 技能所属条目键。
SkillEntryKey slotOf(const SkillBookComponent& book, const SkillRuntime& skill)
{
    return book.entries[static_cast<size_t>(skill.slot)];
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

// 从技能修正来源实例取得绑定技能。
int32_t boundSkillForMod(const World& world, Entity entity, const SkillMod& mod)
{
    if (mod.source == 0 || !world.ecs().has<BuffListComponent>(entity))
        return -1;
    for (const auto& instance : world.ecs().get<BuffListComponent>(entity).instances)
        if (instance.serial == mod.source && !instance.removing)
            return instance.boundSkill;
    return -1;
}

// 计算一次技能施放实际消耗的资源，预检与扣费必须共用这条规则。
// MP：技能倍率与实体倍率按增量相加；rate = (技能-1)+(实体-1)+(连携? 连锁倍率-1 : 0)，cost = mp*(1+rate)。
// 连携下标是 SkillRuntime::link（1 起的槽内连携序号）；step 是同链 next 段，不参与此倍率。
// EP：ep * 技能倍率 * 实体倍率 + 范围内 EpPlus（技能附加与全局附加合并为同一 SkillMod 字段）。
struct SkillCost
{
    Fixed mp;
    Fixed ep;
};

SkillCost skillCost(const World& world, Entity entity, const SkillBookComponent& book, const SkillRuntime& skill,
                    const conf::battle::SkillDef& def)
{
    const Fixed one = Fixed::fromInt(1);
    Fixed skillMpScale = one;
    Fixed skillEpScale = one;
    Fixed epPlus;
    for (const auto& mod : book.mods)
    {
        if (!buff::rules::skillInScope(book, skill, mod, boundSkillForMod(world, entity, mod)))
            continue;
        switch (mod.field)
        {
        case conf::battle::SkillModField::None:
        case conf::battle::SkillModField::CdScale:
        case conf::battle::SkillModField::DisableSlot:
        case conf::battle::SkillModField::DisableArtifact:
            break;
        case conf::battle::SkillModField::MpCostScale:
            skillMpScale += mod.value;
            break;
        case conf::battle::SkillModField::EpPlus:
            epPlus += mod.value;
            break;
        }
    }

    Fixed entityMpScale = one;
    Fixed entityEpScale = one;
    if (world.ecs().has<StatsComponent>(entity))
    {
        const auto& stats = world.ecs().get<StatsComponent>(entity);
        entityMpScale = stats.finalStat(conf::battle::BuffStat::MpCostScale);
        entityEpScale = stats.finalStat(conf::battle::BuffStat::EpCostScale);
    }

    Fixed mpRate = (skillMpScale - one) + (entityMpScale - one);
    if (skill.link > 1)
        mpRate += conf::kLinkSkillMpRate - one;
    const Fixed mpCost = Fixed::fromInt(def.costMp) * (one + mpRate);
    const Fixed epCost = Fixed::fromInt(def.costEp) * skillEpScale * entityEpScale + epPlus;
    return {mpCost, epCost};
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

// 目标是否可作为 SkillAi 对手：存活、有坐标、未回收。
bool skillAiTargetValid(const World& world, Entity self, Entity opp)
{
    if (opp.value == 0 || opp == self || !world.ecs().alive(opp))
        return false;
    if (world.ecs().has<DespawningComponent>(opp) || world.ecs().has<InactiveComponent>(opp))
        return false;
    if (world.ecs().tryGet<TransformComponent>(opp) == nullptr)
        return false;
    if (const auto* health = world.ecs().tryGet<HealthComponent>(opp))
        if (health::rules::isDead(*health))
            return false;
    return true;
}

// SkillAi 状态码：-1 恒真，1 受击，2 浮空，3 下落，4 倒地，5 起身，6 攻击。
bool matchesStatus(const World& world, Entity entity, int32_t code)
{
    if (code == -1)
        return true;
    const auto* state = world.ecs().tryGet<RoleStateComponent>(entity);
    if (!state)
        return false;
    switch (code)
    {
    case 1:
        return state->state == RoleStateId::Hit;
    case 2:
        return state->state == RoleStateId::HitUp;
    case 3:
        return state->state == RoleStateId::HitDown;
    case 4:
        return state->state == RoleStateId::HitFloor;
    case 5:
        return state->state == RoleStateId::Wake;
    case 6:
        return state->state == RoleStateId::Attack;
    default:
        return false;
    }
}

// 求定点绝对值。
Fixed absFixed(Fixed value)
{
    return value < Fixed{} ? -value : value;
}

// 检查自动施放闸门；未绑定配置时放行。
bool checkSkillAi(const World& world, Entity self, const SkillRuntime& skill)
{
    if (skill.aiConfigId <= 0)
        return true;
    const auto* row = conf::Config::instance().find<conf::battle::SkillAiDef>(skill.aiConfigId);
    if (!row)
        return true;
    if (skill.aiLoadCd > Fixed{})
        return false;
    if (skill.aiUseCount != -1 && skill.aiUseCount <= 0)
        return false;
    if (skill.aiCheckCd > Fixed{})
        return false;

    Entity opp;
    if (const auto* intent = world.ecs().tryGet<IntentComponent>(self))
        opp = intent->target;
    const bool oppValid = skillAiTargetValid(world, self, opp);
    const auto* selfPos = world.ecs().tryGet<TransformComponent>(self);
    const auto* oppPos  = oppValid ? world.ecs().tryGet<TransformComponent>(opp) : nullptr;

    const auto evalCond = [&](int32_t cond) -> bool {
        switch (cond)
        {
        case 1:
        {
            if (!oppValid || !selfPos || !oppPos || row->oppDisX.size() < 2)
                return false;
            const Fixed ox = absFixed(oppPos->position.x - selfPos->position.x);
            return Fixed::fromInt(row->oppDisX[0]) - skill.aiMoveDistanceFrame <= ox &&
                   ox <= Fixed::fromInt(row->oppDisX[1]) + skill.aiMoveDistanceFrame;
        }
        case 2:
        {
            if (!oppValid || !selfPos || !oppPos || row->oppDisZ.size() < 2)
                return false;
            const Fixed oz = absFixed(oppPos->position.z - selfPos->position.z);
            return Fixed::fromInt(row->oppDisZ[0]) - skill.aiMoveDistanceFrame <= oz &&
                   oz <= Fixed::fromInt(row->oppDisZ[1]) + skill.aiMoveDistanceFrame;
        }
        case 3:
            return oppValid && matchesStatus(world, opp, row->oppStatus);
        case 4:
        {
            if (row->oppCombo == -1)
                return true;
            if (!oppValid)
                return false;
            const auto* oppState = world.ecs().tryGet<RoleStateComponent>(opp);
            const auto* oppCast  = world.ecs().tryGet<SkillCastComponent>(opp);
            const auto* oppBook  = world.ecs().tryGet<SkillBookComponent>(opp);
            if (!oppState || !oppCast || !oppBook || oppState->state != RoleStateId::Attack ||
                oppCast->skill < 0 || static_cast<size_t>(oppCast->skill) >= oppBook->skills.size())
                return false;
            return oppBook->skills[static_cast<size_t>(oppCast->skill)].step > 1;
        }
        case 5:
        {
            if (row->oppSkillId == -1)
                return true;
            if (!oppValid)
                return false;
            const auto* oppState = world.ecs().tryGet<RoleStateComponent>(opp);
            const auto* oppCast  = world.ecs().tryGet<SkillCastComponent>(opp);
            const auto* oppBook  = world.ecs().tryGet<SkillBookComponent>(opp);
            if (!oppState || !oppCast || !oppBook || oppState->state != RoleStateId::Attack ||
                oppCast->skill < 0 || static_cast<size_t>(oppCast->skill) >= oppBook->skills.size())
                return false;
            return oppBook->skills[static_cast<size_t>(oppCast->skill)].configId == row->oppSkillId;
        }
        case 6:
        {
            if (row->selfHp.size() < 2)
                return false;
            const auto* health = world.ecs().tryGet<HealthComponent>(self);
            if (!health || health->maxHp <= Fixed{})
                return false;
            const Fixed per = Fixed::fromInt(100) * health->hp / health->maxHp;
            return Fixed::fromInt(row->selfHp[0]) <= per && per <= Fixed::fromInt(row->selfHp[1]);
        }
        case 7:
            return matchesStatus(world, self, row->selfStatus);
        default:
            return false;
        }
    };

    for (const int32_t c : row->mustAll)
        if (c != -1 && !evalCond(c))
            return false;
    if (!row->mustAny.empty())
    {
        bool any = false;
        for (const int32_t c : row->mustAny)
            if (c == -1 || evalCond(c))
            {
                any = true;
                break;
            }
        if (!any)
            return false;
    }

    return true;
}
}  // namespace

namespace skill::rules
{
// 来源叶子是普通技能组的唯一权威，位置、步骤和模式不影响归属。
bool isBaseSkill(const SkillRuntime& skill)
{
    return skill.leafId != conf::SkillLeafId::None && conf::Config::instance().getById<conf::SkillLeafConfig>(skill.leafId).baseSkill;
}

bool canCastWhileHit(const SkillRuntime& skill)
{
    return skill.leafId != conf::SkillLeafId::None && conf::Config::instance().getById<conf::SkillLeafConfig>(skill.leafId).castWhileHit;
}

// 只读身份、角色难度与已降低的摇杆技能集合。
bool isJoystickSkill(const World& world, Entity entity, int32_t configSkillId)
{
    if (configSkillId <= 0 || !conf::Config::instance().find<conf::battle::SkillDef>(configSkillId))
        return false;
    const auto* identity = world.ecs().tryGet<IdentityComponent>(entity);
    if (!identity)
        return false;
    const auto* role = conf::Config::instance().find<conf::battle::RoleDef>(identity->configId);
    if (!role || role->aiId.empty())
        return false;
    const size_t difficulty = identity->aiDifficulty > 0 &&
                                      static_cast<size_t>(identity->aiDifficulty) <= role->aiId.size()
                                  ? static_cast<size_t>(identity->aiDifficulty - 1)
                                  : role->aiId.size() - 1;
    const auto* ai = conf::Config::instance().find<conf::battle::AiDef>(role->aiId[difficulty]);
    if (!ai)
        return false;
    for (const auto& group : ai->joystickSkillIds)
        if (std::find(group.begin(), group.end(), configSkillId) != group.end())
            return true;
    return false;
}

// 施放事件与片段绑定共用首步骤身份，模式必须保留以区分爆气链。
int32_t linkFirstSkillId(const World& world, Entity entity, int32_t skillIndex)
{
    const auto* book = world.ecs().tryGet<SkillBookComponent>(entity);
    if (!book || skillIndex < 0 || static_cast<size_t>(skillIndex) >= book->skills.size())
        return -1;
    const auto& current = book->skills[static_cast<size_t>(skillIndex)];
    const int32_t first = book->find(slotOf(*book, current), 1, current.link, current.mode);
    return first == kNoSkill ? -1 : book->skills[static_cast<size_t>(first)].configId;
}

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

std::vector<LoadoutSlotEntry> loadoutEntries(const PlayerSetup& setup)
{
    const auto& config = conf::Config::instance();
    const auto learned = profession::learnedLeafIds(setup.professionId);
    std::vector<LoadoutSlotEntry> entries;

    for (const conf::SkillLeafId leafId : learned)
    {
        const auto& leaf = config.getById<conf::SkillLeafConfig>(leafId);
        if (leaf.basicAction == conf::EnumBasicAction::None || leaf.skillId <= 0)
            continue;
        entries.push_back({basicActionKey(leaf.basicAction), leafId, leaf.skillId, leaf.basicAction, -1});
    }

    const size_t hotbarCount = config.table<conf::HotbarSlotConfig>().size();
    MG_ASSERT(setup.hotbarLeafIds.size() == hotbarCount && "Loadout must pass loadout::validate");
    for (size_t i = 0; i < hotbarCount; ++i)
    {
        const conf::SkillLeafId leafId = setup.hotbarLeafIds[i];
        if (leafId == conf::SkillLeafId::None)
            continue;
        const auto& leaf = config.getById<conf::SkillLeafConfig>(leafId);
        if (leaf.skillId <= 0)
            continue;
        entries.push_back({hotbarEntryKeyAtIndex(i), leafId, leaf.skillId, conf::EnumBasicAction::None, static_cast<int32_t>(i)});
    }

    for (const conf::SkillLeafId leafId : learned)
    {
        if (!hasCommand(leafId))
            continue;
        if (std::find(setup.hotbarLeafIds.begin(), setup.hotbarLeafIds.end(), leafId) != setup.hotbarLeafIds.end())
            continue;
        const auto& leaf = config.getById<conf::SkillLeafConfig>(leafId);
        entries.push_back({SkillEntryKey{SkillEntryKind::Command, static_cast<int32_t>(leafId)}, leafId, leaf.skillId, conf::EnumBasicAction::None, -1});
    }
    return entries;
}

void buildSkillBook(World& world, Entity entity, const PlayerSetup& setup)
{
    SkillBookComponent book;
    book.hotbar.assign(conf::Config::instance().table<conf::HotbarSlotConfig>().size(), kNoSkill);
    for (const auto& entry : loadoutEntries(setup))
    {
        const int32_t slotIndex = addSlotChain(world, entity, book, entry.key, entry.skillId, entry.leafId);
        if (entry.hotbarIndex >= 0)
            book.hotbar[static_cast<size_t>(entry.hotbarIndex)] = slotIndex;
        if (hasCommand(entry.leafId))
            book.commands.push_back({entry.leafId, slotIndex});
    }
    // 同序候选保留学习顺序，使所有平台上的等价项裁决也确定。
    const auto& config = conf::Config::instance();
    std::stable_sort(book.commands.begin(), book.commands.end(), [&](const CommandCandidate& a, const CommandCandidate& b) {
        const auto& da = config.getById<conf::battle::CommandDef>(a.leafId);
        const auto& db = config.getById<conf::battle::CommandDef>(b.leafId);
        if (da.priority != db.priority)
            return da.priority > db.priority;
        if (da.steps.size() != db.steps.size())
            return da.steps.size() > db.steps.size();
        return da.skillId < db.skillId;
    });
    world.ecs().add(entity, std::move(book));
    world.ecs().add(entity, SkillCastComponent{});
    world.ecs().add(entity, ActionTimelineComponent{});
}

// 由输入槽位解析下一个可施放技能下标。
int32_t resolveCastSkill(const World& world, Entity entity, SkillEntryKey slot)
{
    const auto& book = world.ecs().get<SkillBookComponent>(entity);
    const auto& cast = world.ecs().get<SkillCastComponent>(entity);
    int32_t link = 1, mode = 1, step = 1;
    if (cast.skill != kNoSkill)
    {
        const auto& current = book.skills[static_cast<size_t>(cast.skill)];
        if (slot == book.entries[static_cast<size_t>(current.slot)])
        {
            link = current.link;
            mode = current.mode;
            step = current.step;
            if (current.releaseMax <= 1 || current.releaseCount == 0)
            {
                if (step < current.stepCount)
                    ++step;
                else
                {
                    ++link;
                    step = 1;
                    mode = 1;
                }
            }
        }
    }
    if (slot == basicActionKey(conf::EnumBasicAction::Attack))
    {
        mode = cast.crazy ? 2 : 1;
        const int32_t selected = book.find(slot, step, link, mode);
        if (selected != kNoSkill || mode == 1)
            return selected;
        return book.find(slot, step, link, 1);
    }
    return book.find(slot, step, link, mode);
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

// 这些条件在准备事件之前判定，避免不存在或禁止的条目触发 Buff。
static CastAvailability queryCastEntry(const World& world, Entity entity, int32_t index)
{
    if (index == kNoSkill)
        return CastAvailability::NoSkill;
    const auto& book = world.ecs().get<SkillBookComponent>(entity);
    const auto& cast = world.ecs().get<SkillCastComponent>(entity);
    const auto& skill = book.skills[static_cast<size_t>(index)];
    if (slotOf(book, skill) == basicActionKey(conf::EnumBasicAction::Crazy))
    {
        if (cast.crazy)
            return CastAvailability::CrazyActive;
        if (cast.skill != kNoSkill && slotOf(book, book.skills[static_cast<size_t>(cast.skill)]) == basicActionKey(conf::EnumBasicAction::Crazy))
            return CastAvailability::CrazyCasting;
    }
    if (world.setup().pvp && skill.leafId != conf::SkillLeafId::None &&
        conf::Config::instance().getById<conf::SkillLeafConfig>(skill.leafId).pvpForbidden)
        return CastAvailability::PvpForbidden;
    return CastAvailability::Ok;
}

// 检查技能是否可施放。晶体消耗首批不做，不拦、不扣。
CastAvailability queryCastAvailability(const World& world, Entity entity, int32_t index, CastSource source)
{
    const auto entry = queryCastEntry(world, entity, index);
    if (entry != CastAvailability::Ok)
        return entry;
    const auto& book  = world.ecs().get<SkillBookComponent>(entity);
    const auto& skill = book.skills[static_cast<size_t>(index)];
    const auto* def   = conf::Config::instance().find<conf::battle::SkillDef>(skill.configId);
    const auto& state = world.ecs().get<RoleStateComponent>(entity);
    if (def && def->type == -1)
    {
        const bool castWhileHit = canCastWhileHit(skill);
        if (role::isTobeHit(state.state) && !castWhileHit)
            return CastAvailability::HitRestricted;
        if (castWhileHit && !role::isCanBreak(state.state))
            return CastAvailability::CannotBreak;
    }
    if (world.ecs().has<StatusFlagsComponent>(entity))
    {
        const auto& flags = world.ecs().get<StatusFlagsComponent>(entity);
        if (!flags.canControl())
            return CastAvailability::CannotControl;
        if (flags.active(mugen::ExtraState::Silence))
            return CastAvailability::Silenced;
    }
    if (skill.releaseCount == 0 && skill.cd > Fixed{})
        return CastAvailability::Cooldown;
    for (const auto& mod : book.mods)
        if (mod.field == conf::battle::SkillModField::DisableSlot && mod.value > Fixed{} &&
            buff::rules::skillInScope(book, skill, mod, boundSkillForMod(world, entity, mod)))
            return CastAvailability::SlotDisabled;
    const auto& health = world.ecs().get<HealthComponent>(entity);
    if (def)
    {
        const SkillCost cost = skillCost(world, entity, book, skill, *def);
        if (cost.mp > health.mp)
            return CastAvailability::InsufficientMp;
        if (cost.ep > health.ep)
            return CastAvailability::InsufficientEp;
    }
    switch (source)
    {
    case CastSource::PlayerKey:
    case CastSource::Command:
        break;
    case CastSource::AiDirect:
        if (!checkSkillAi(world, entity, skill))
            return CastAvailability::SkillAiRejected;
        break;
    }
    return CastAvailability::Ok;
}

// 当前施法条目键是否为指定槽。
bool isCastingEntry(World& world, Entity entity, SkillEntryKey slot)
{
    if (!world.ecs().has<SkillCastComponent>(entity) || !world.ecs().has<SkillBookComponent>(entity))
        return false;
    const auto& cast = world.ecs().get<SkillCastComponent>(entity);
    const auto& book = world.ecs().get<SkillBookComponent>(entity);
    if (cast.skill == kNoSkill || cast.skill < 0 || static_cast<size_t>(cast.skill) >= book.skills.size())
        return false;
    return slotOf(book, book.skills[static_cast<size_t>(cast.skill)]) == slot;
}

// 目标是否正在施放闪避动作。
bool isDodging(World& world, Entity entity)
{
    return isCastingEntry(world, entity, basicActionKey(conf::EnumBasicAction::Dodge));
}

// sorder 优先级：任一方为 −1，或 next ≥ current。
bool isPriority(World& world, Entity entity, int32_t next, int32_t current)
{
    const auto& book = world.ecs().get<SkillBookComponent>(entity);
    const auto* a = conf::Config::instance().find<conf::battle::SkillDef>(book.skills[static_cast<size_t>(next)].configId);
    const auto* b =
        conf::Config::instance().find<conf::battle::SkillDef>(book.skills[static_cast<size_t>(current)].configId);
    const int32_t sa = a ? a->sorder : 0;
    const int32_t sb = b ? b->sorder : 0;
    return sa == -1 || sb == -1 || sa >= sb;
}

// 至尊窗：当前技能普通窗已开且含控制 1，或下一招至尊窗已开且含控制 2。
bool isSuperPriority(World& world, Entity entity, int32_t next, int32_t current)
{
    const auto& book = world.ecs().get<SkillBookComponent>(entity);
    const auto& cast = world.ecs().get<SkillCastComponent>(entity);
    const auto* nextDef =
        conf::Config::instance().find<conf::battle::SkillDef>(book.skills[static_cast<size_t>(next)].configId);
    const auto* curDef =
        conf::Config::instance().find<conf::battle::SkillDef>(book.skills[static_cast<size_t>(current)].configId);
    return (cast.allowInterrupt && hasSorderControl(curDef, 1)) ||
           (cast.allowExtraInterrupt && hasSorderControl(nextDef, 2));
}

// 取消判定：普通窗同槽或 isPriority；至尊窗走 isSuperPriority（同槽需控制 2）。
bool canCancel(World& world, Entity entity, int32_t next, int32_t current, bool extra)
{
    const auto& book = world.ecs().get<SkillBookComponent>(entity);
    const auto& src  = book.skills[static_cast<size_t>(current)];
    const auto& dst  = book.skills[static_cast<size_t>(next)];
    const bool sameSlot = src.slot == dst.slot;
    if (!extra)
        return sameSlot || isPriority(world, entity, next, current);
    const auto* def = conf::Config::instance().find<conf::battle::SkillDef>(dst.configId);
    if (sameSlot)
        return next != current && hasSorderControl(def, 2);
    return isSuperPriority(world, entity, next, current);
}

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
