#pragma once
#include "Components.h"
#include "Singletons.h"
#include "WorldSetup.h"
#include "DrawPolicy.h"
#include "input/FrameInput.h"
#include "view/WorldFacts.h"
#include "mugen/core/ecs/ECSManager.h"
#include "mugen/core/serialize/BinaryArchive.h"
#include <string>
#include <vector>

namespace mugen::sim
{
namespace debug
{
// 外部持有的 AI 追踪接收器。
class AiTraceSink;
// 负责成对挂载和恢复接收器。
class ScopedAiTrace;
}
// 同步触发链的重入状态。不进快照、哈希与克隆。
struct BuffDispatch
{
    // 当前链深度。
    int32_t depth = 0;
    // 按实例序号和触发点去重，在条件求值前登记，最外层派发结束后清空。
    std::vector<uint64_t> seen;
};
// 世界使用的组件与单例 ECS 存储类型。
using WorldECS = ECSManager<Components, Singletons>;
// 世界快照格式版本，反序列化要求完全一致。
inline constexpr uint32_t kWorldSnapshotVersion = 30;
// 持有单场战斗全部可变状态，并按 kSchedule 固定顺序推进一帧。
class World
{
public:
    // 校验配置引用并重置 ECS；非法房间/城镇或副本选择返回 false。
    bool init(const WorldSetup& setup);
    // 只接受紧接当前帧的合法输入。校验通过后才借用输入，调度结束即释放借用。
    bool tick(const FrameInput& input);
    // 将可序列化世界状态写入快照缓冲区。
    void serialize(ByteBuffer& buffer) const;
    // 仅在完整有效快照时替换当前世界状态。
    bool deserialize(ByteBuffer& buffer);
    // 复制可续跑的世界状态。输入借用、抽样策略、追踪、诊断和同步触发链留在原世界。
    World clone() const;
    // 对规范序列化的世界状态计算 xxh64 哈希。
    uint64_t hash() const;
    // 当前已推进的逻辑帧号。
    uint64_t frame() const { return m_ecs.singleton<WorldClock>().frame; }
    // 是否已经初始化。
    bool initialized() const { return m_initialized; }
    // 初始化时传入的配置。
    const WorldSetup& setup() const { return m_setup; }
    WorldECS& ecs() { return m_ecs; }
    const WorldECS& ecs() const { return m_ecs; }
    // 挂载抽样策略，传入空指针即恢复使用世界随机数。
    void setDrawPolicy(const DrawPolicy* policy) { m_drawPolicy = policy; }
    // 返回当前抽样策略，未设置时为空。
    const DrawPolicy* drawPolicy() const { return m_drawPolicy; }
    // 仅供当前决策同步借用，未开启追踪时为空。
    debug::AiTraceSink* aiTraceSink() const { return m_aiTraceSink; }
    // P11 重新生成本帧追踪，P12 换房还可补记出生事实。摘要在 tick 结束后读取。
    const std::vector<std::string>& traceLines() const { return m_traceLines; }
    // 追加一条本帧追踪记录。
    void appendTrace(std::string line) { m_traceLines.push_back(std::move(line)); }
    // 清空追踪行（DebugSinkSystem 调用）。
    void clearTraceLines() { m_traceLines.clear(); }
    // 玩家施法拒绝诊断独立于快照、哈希和摘要，下一帧输入通过校验后清空。
    const std::vector<std::string>& debugLines() const { return m_debugLines; }
    // 追加一条诊断行。
    void appendDebug(std::string line) { m_debugLines.push_back(std::move(line)); }
    // 清空诊断行。
    void clearDebugLines() { m_debugLines.clear(); }
    // 同步触发链重入状态。不进快照。
    BuffDispatch& buffChain() { return m_buffChain; }

private:
    // 仅在调度期间借用本帧输入。
    friend const FrameInput& view::readTickInput(const World& world);

    // 初始化时传入的世界配置。
    WorldSetup m_setup;
    // 本场独占的实体、组件与单例。
    WorldECS m_ecs;
    // 是否已经完成初始化。
    bool m_initialized = false;
    // tick 期间指向本帧输入的非拥有指针，不参与快照与克隆。
    const FrameInput* m_input = nullptr;
    // 抽样策略，非拥有、不参与快照/哈希/克隆。
    const DrawPolicy* m_drawPolicy = nullptr;
    // 仅调试作用域可更换接收器。
    friend class debug::ScopedAiTrace;
    // 借用期间禁止移动或替换世界，指针不参与快照、哈希与克隆。
    debug::AiTraceSink* m_aiTraceSink = nullptr;
    // DebugSinkSystem 追踪行。不参与快照、哈希与克隆。
    std::vector<std::string> m_traceLines;
    // 玩家施法拒绝诊断行。不参与快照、哈希与克隆。
    std::vector<std::string> m_debugLines;
    // 同步触发链。不进快照、哈希与克隆。
    BuffDispatch m_buffChain;
};
}  // namespace mugen::sim
