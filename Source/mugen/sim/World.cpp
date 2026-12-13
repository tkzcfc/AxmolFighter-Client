#include "mugen/sim/World.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/core/MacroDefinition.h"
#include "mugen/sim/Schedule.h"

namespace mugen::sim
{
// 重置 ECS 并按配置初始化本场世界。
bool World::init(const WorldSetup& setup)
{
    std::string setupError;
    if (!validateWorldSetup(setup, setupError))
    {
        MG_LOG_E("{}", setupError);
        *this = World{};
        return false;
    }
    m_initialized = false;
    m_ecs   = WorldECS{};
    m_setup = setup;
    clearTraceLines();
    clearDebugLines();
    m_ecs.singleton<RngState>().random.seed(m_setup.seed);
    auto& region = m_ecs.singleton<MapRegion>();
    region.enteredFrame = 0;
    if (setup.roomId > 0)
    {
        const auto& config = conf::Config::instance();
        region.mapKey = setup.mode == WorldMode::Battle ? config.get<conf::RoomConfig>(setup.roomId).mapKey
                                                       : config.get<conf::TownConfig>(setup.roomId).mapKey;
        if (!region.mapKey.empty() &&
            !region.load(region.mapKey.ends_with(".layer") ? region.mapKey : "/mugen/map/" + region.mapKey + ".layer"))
        {
            *this = World{};
            return false;
        }
    }
    m_initialized = true;
    m_input       = nullptr;
    return true;
}

// 校验并推进一帧确定性输入。
bool World::tick(const FrameInput& input)
{
    const bool nextFrame = m_initialized && input.frame == frame() + 1;
    if (!nextFrame)
    {
        MG_LOG_E("FrameInput frame must be the next world frame");
        MG_ASSERT(nextFrame && "FrameInput frame must be the next world frame");
        return false;
    }
    if (!isValidFrameInput(input))
        return false;
    m_input = &input;
    clearDebugLines();
    runSchedule(*this, kSchedule);
    m_input = nullptr;
    return true;
}

// 写入快照：版本、配置、初始化标志与 ECS。
void World::serialize(ByteBuffer& buffer) const
{
    BinaryWriter writer(buffer);
    writer.write(kWorldSnapshotVersion);
    writer.write(m_setup);
    writer.write(m_initialized);
    m_ecs.serialize(buffer);
}

// 仅在完整有效快照通过校验时提交恢复后的世界。
bool World::deserialize(ByteBuffer& buffer)
{
    World restored;
    BinaryReader reader(buffer);
    uint32_t version = 0;
    if (!reader.read(version) || version != kWorldSnapshotVersion || !reader.read(restored.m_setup) ||
        !reader.read(restored.m_initialized) || !restored.m_ecs.deserialize(buffer) ||
        buffer.getPosition() != buffer.getSize())
        return false;
    std::string mapKey;
    std::string setupError;
    if (!validateWorldSetup(restored.m_setup, setupError))
        return false;
    if (restored.m_initialized)
    {
        if (restored.m_setup.mode == WorldMode::Battle)
        {
            const auto& room = restored.m_ecs.singleton<RoomState>();
            if (room.enabled)
            {
                const auto* config = conf::Config::instance().find<conf::RoomConfig>(room.roomId);
                if (!config)
                    return false;
                mapKey = config->mapKey;
            }
            else if (restored.m_setup.roomId > 0)
                mapKey = conf::Config::instance().get<conf::RoomConfig>(restored.m_setup.roomId).mapKey;
        }
        else if (restored.m_setup.roomId > 0)
            mapKey = conf::Config::instance().get<conf::TownConfig>(restored.m_setup.roomId).mapKey;
        if (restored.m_ecs.singleton<MapRegion>().mapKey != mapKey)
            return false;
    }
    *this = std::move(restored);
    return true;
}

// 复制可序列化状态。抽样策略、追踪行、诊断行与输入指针属于调试/驱动状态，不进入副本。
World World::clone() const
{
    World copy       = *this;
    copy.m_input     = nullptr;
    copy.m_drawPolicy = nullptr;
    copy.m_traceLines.clear();
    copy.m_debugLines.clear();
    copy.m_buffChain = {};
    return copy;
}

// 对规范序列化的世界状态计算 xxh64 哈希。
uint64_t World::hash() const
{
    ByteBuffer buffer;
    serialize(buffer);
    return xxh64(buffer.data(), buffer.len());
}
}  // namespace mugen::sim
