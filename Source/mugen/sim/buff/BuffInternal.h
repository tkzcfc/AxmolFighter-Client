#pragma once
#include "mugen/sim/buff/BuffRules.h"
#include "mugen/sim/World.h"
#include "mugen/conf/battle/AbilityDef.h"

namespace mugen::sim::buff::detail
{
// 单次求值的只读采样；实例始终按身份回查，不跨回调借用。
struct Query
{
    // 只读世界。
    const World& world;
    // Buff 持有者。
    const Entity self;
    // 当前实例序号。
    const uint32_t serial;
    // 本次求值前的寄存器值。
    const Fixed reg;
    // 来自特殊能力。
    const bool fromAbility;
};

// 一次 op 列表的执行环境。寄存器只在这一次列表内有效。
struct Exec
{
    // 世界。
    World* world = nullptr;
    // Buff 持有者。
    Entity self;
    // 当前实例序号。执行中可能被删，用序号回查。
    uint32_t serial = 0;
    // 这一次列表的寄存器。
    Fixed reg;
    // 是否刚把门闩合上。
    bool justLatched = false;
    // 来自特殊能力。
    bool fromAbility = false;
    // 特殊能力的施加者；能力没有 Buff 实例，由触发入口提供。
    Entity abilityApplicator;
    // 特殊能力本次触发的上下文；周期与初始化不保留上次事件目标。
    BuffContext abilityContext;
    // 能力实例身份与 Buff 序号分开，回调后按持有者和序号重查。
    uint32_t abilitySerial = 0;
    // 仅 Enter 钩子提供 DOT 生效时的飘字类型。
    conf::battle::BuffHurtWord enterHurtWord = conf::battle::BuffHurtWord::None;
};

// 只控制本次直接移除的行为脉冲，不传递给 Exit 内嵌套的普通操作。
enum class RemovalPulse
{
    Emit,    // 普通移除保留自身的 RemoveBuff 触发。
    Silent,  // 静默操作仍保留逐层 Exit 与最终 Removed 事实。
};

// 显式停止撤销配置 Buff；释放只回收根，保留普通后继策略。
enum class AbilityEnd
{
    Stop,     // 优先级抢占，实例和根历史保留。
    Dispose,  // 到期或持有者回收，只删除指定序号。
};

// 退出期间仍可按持有者和序号找到实例，回调后须重新查找。
BuffInstance* findInstance(World& world, Entity entity, uint32_t serial);
// 只读求值也可读取正在退出的实例。
const BuffInstance* findInstance(const World& world, Entity entity, uint32_t serial);
// 未登记的 Buff 标识没有对应定义。
const conf::battle::BuffDef* buffDef(int32_t id);
// 子 Buff 按自身选择器分派，持有者是施加者；事件目标仅参与路由。
void admitChild(World& world, Entity holder, Entity eventTarget, int32_t id, BuffContext context = {});
// 实体 Buff 使用接收者的默认准入上下文，不继承调用者的事件身份。
void admitEntityBuff(World& world, Entity holder, int32_t id);
// 子效果按当前目标和优先级移除；返回实际触及的实例数，默认保留普通行为脉冲。
int32_t removeChild(World& world, Entity holder, Entity eventTarget, int32_t id,
                    RemovalPulse pulse = RemovalPulse::Emit);
// 逐层退出并返回实际移除层数；强制计数不受 removeAllStacks 影响。
int32_t removeLayers(World& world, Entity entity, uint32_t serial, int32_t count, bool force,
                     RemovalPulse pulse = RemovalPulse::Emit);
// 层退出保留剩余实例的常驻效果，并执行配置的后代清理。
void dropLayer(World& world, Entity entity, uint32_t serial);
// Exit 清理已触发的状态子效果；层退出还按释放钩子清理 Kids。
void exitChildren(World& world, Entity entity, uint32_t serial, bool layerExit = false);
// 数值表达式读取本次采样的寄存器和实例状态。
Fixed evalValue(const Query& query, const conf::battle::ValueExpr& expr);
// 谓词。种类 None 为真。
bool evalPredicate(const Query& query, const conf::battle::Predicate& pred);
// 仅执行已启用且满足谓词和首次生效限制的操作。
void execOp(Exec& exec, const conf::battle::BuffOp& op);
// 瞬时操作共享局部寄存器，结束后恢复外层值。
void runOps(Exec& exec, const std::vector<conf::battle::BuffOp>& ops);
// 基础推进之后只重试已取得的召唤链接，不借用周期、激活或死亡门控。
void retrySummonBinding(World& world, Entity entity, uint32_t serial);
// 召唤结束先登记一次性事实，再反转本实例保护并执行当前反响。
void summonBye(World& world, Entity entity, uint32_t serial);
// Exit 入口先撤回调；嵌套操作后来安装的回调不由通用撤销再次清理。
void exitSummonCallbacks(World& world, Entity entity, uint32_t serial);
// 按钩子决定首次施加、重复生效和撤销常驻效果的顺序。
void onHook(World& world, Entity entity, uint32_t serial, int32_t hook);
// 按来源撤销常驻效果。removeKids 为假时留下子 Buff（施加器退出钩子不撤子效果）。
void revoke(World& world, Entity entity, uint32_t serial, bool removeKids = true);
// 保护退出回调免于重复删除，擦除后写入 Removed 事实。
void destroySerial(World& world, Entity entity, uint32_t serial, RemovalPulse pulse = RemovalPulse::Emit);
// 世代有效的持有者上按序号查找能力，不跨回调保留返回值。
AbilityInstance* findAbility(World& world, Entity holder, uint32_t serial);
// 授予和丢失恢复共用根特效放置规则，队列保留能力身份供出生时登记。
void queueAbilityRoots(World& world, Entity holder, uint32_t serial, const conf::battle::BuffOp& op, Entity target);
// 普通 Buff 更新结束后按创建顺序推进能力，使用同一帧逻辑秒数。
void tickAbilities(World& world, Fixed seconds);
// 先捕获并取消旧工作，再执行可能重入的停止清理。
void finishAbility(World& world, Entity holder, uint32_t serial, AbilityEnd end, Entity stopTarget = {});
// 只在配置定义的常驻能力门控下恢复整个丢失根组。
void recoverAbilityRoots(World& world, Entity holder, uint32_t serial);
// 事件归属、概率与策略门控共用一个入口；中性事件不制造技能信息。
void triggerAbility(World& world, Entity holder, uint32_t serial, conf::battle::TriggerPoint point,
                    const BuffContext& context = {});
// 命中结束共用普通事件分派，仅能力 AfterHit 可由创建类别抑制。
void fireHitEnded(World& world, Entity holder, const BuffContext& context, bool includeAbilities);
}  // namespace mugen::sim::buff::detail
