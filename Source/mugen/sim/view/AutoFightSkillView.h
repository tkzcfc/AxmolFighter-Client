#pragma once

#include "mugen/core/ecs/Entity.h"
#include "mugen/core/math/FixedVec3.h"
#include "mugen/conf/battle/CommandDef.h"
#include "mugen/conf/SkillEntryKey.h"
#include <cstdint>
#include <optional>
#include <vector>

namespace mugen::sim
{
class World;
enum class InputKey : uint32_t;
enum class InputDirection : uint8_t;

namespace view
{
// 普通按键的只读决策，神器由调用方独立调度。
struct AutoFightSkill
{
    InputKey key{};                    // 射程内的首选键，空值为 None。
    bool continuing = false;           // 选中当前槽位的下一段。
    bool pending = false;              // 已预约下一招，本帧不再发键。
    std::optional<Fixed> approachGap;   // 就绪技能可达的最大横向间距，进入射程后仍保留。
    bool casting = false;              // 当前正在施放技能。
};

// 单个通过玩家施放检查的按键候选；AI 计时、次数与概率留给本地自动控制器。
struct AutoFightSkillOption
{
    InputKey key{};                         // 普通按键或指令终键。
    SkillEntryKey entry;                    // 技能簿条目键。
    conf::SkillLeafId leafId = conf::SkillLeafId::None; // 来源叶子。
    int32_t skillIndex = -1;                // 已解析的技能运行下标。
    int32_t skillId = -1;                   // 当前段技能配置标识。
    int32_t aiConfigId = -1;                // 当前段 SkillAi 配置标识。
    int32_t probability = 100;              // 配置概率。
    int32_t loadCdMs = 0;                   // SkillAi 加载等待。
    int64_t checkCdMs = 0;                  // SkillAi 每次尝试后的等待。
    int32_t useCount = -1;                  // SkillAi 成功使用次数，-1 为不限。
    bool inRange = true;                     // 当前目标满足 AI 空间条件。
    Fixed maxGap = {};                       // 即使超距也保留可追击横向上限。
    bool command = false;                   // 是否需生成编译后的指令步骤。
    bool continuing = false;                // 当前槽位发生步进或换链。
    std::vector<conf::battle::CommandStep> steps; // 已编译指令步骤。
};

// 调用前由目标视图确认敌人有效且玩家可攻击。纵深尚未对齐时仍提供追击距离。
AutoFightSkill readAutoFightSkill(const World& world, Entity player, Entity target);
// 读取当前目标上可检查的普通键与已装配指令；不消耗世界状态或随机数。
std::vector<AutoFightSkillOption> readAutoFightSkillOptions(const World& world, Entity player, Entity target);
// 当前已激活的配置技能。连续施放同段还需比较前帧进度。
bool didAutoFightSkillBegin(const World& world, Entity player, int32_t skillId);
// 上帧仍可观察的施放进度，用于区分持续施放和同段重新起手。
struct AutoFightCastFacts
{
    int32_t skill = -1; // 当前运行下标。
    int32_t charges = 0; // 当前段剩余次数。
    int32_t clip = 0; // 片段序号。
    Fixed clipMs; // 片段进度。
};
// 读取本地策略所需的模拟时钟、帧、种子和玩家位置/朝向/续段事实。
struct AutoFightPlayerFacts
{
    Fixed dtMs; // 当前逻辑帧长度。
    FixedVec3 position; // 玩家位置。
    int32_t towardX = 1; // 当前朝向。
    int32_t nextSkill = -1; // 当前已解析的下一段。
    uint64_t frame = 0; // 当前帧。
    uint64_t seed = 0; // 世界初始种子。
    AutoFightCastFacts cast; // 当前施放。
    InputKey bufferedKey{}; // 暂停期间缓存的请求。
    InputDirection direction{}; // 当前实际按住方向。
    uint64_t historySerial = 0; // 最近一项输入历史序号。
    uint64_t historyFloor = 0; // 尚未被指令消费的最早序号。
    uint64_t historyFrame = 0; // 最近一项输入历史帧。
    int32_t historyFacing = 1; // 记录该项时的朝向。
    InputKey historyKey{}; // 方向变化为 None。
    uint64_t commandStepFrames = 0; // 每步允许的等待帧数。
};
std::optional<AutoFightPlayerFacts> readAutoFightPlayerFacts(const World& world, Entity player);
}  // namespace view
}  // namespace mugen::sim
