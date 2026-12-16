#include "mugen/sim/World.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/core/MacroDefinition.h"
#include "mugen/sim/Schedule.h"
#include "mugen/sim/artifact/ArtifactRules.h"

namespace mugen::sim
{
namespace
{
// 变身旧形态仍保留槽位，按玩家身份校验；只比较出生身份，不重建运行时计时和计数。
bool validateRestoredArtifactSlots(const WorldSetup& setup, const WorldECS& ecs)
{
    bool valid = true;
    ecs.each<ArtifactSlotsComponent>([&](Entity entity, const ArtifactSlotsComponent& actual) {
        const auto* identity = ecs.tryGet<IdentityComponent>(entity);
        const auto* control = ecs.tryGet<PlayerControlComponent>(entity);
        std::optional<uint32_t> playerSlot = identity ? identity->playerSlot : std::nullopt;
        if (control)
        {
            if (playerSlot && *playerSlot != control->slot)
            {
                valid = false;
                return;
            }
            playerSlot = control->slot;
        }
        const auto* player = playerSlot ? findPlayerSetup(setup, *playerSlot) : nullptr;
        const auto expected = player ? artifact::rules::buildSlots(*player) : ArtifactSlotsComponent{};
        for (size_t i = 0; i < kArtifactSlotCount; ++i)
        {
            const auto& source = expected.slots[i];
            const auto& slot = actual.slots[i];
            if (slot.armamentId != source.armamentId || slot.occupation != source.occupation ||
                slot.star != source.star || slot.skillId != source.skillId)
                valid = false;
        }
    });
    return valid;
}
}  // namespace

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
    m_ecs.writeSnapshot(writer);
    writer.finish();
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
    if (!validateWorldSetup(restored.m_setup, setupError) ||
        !validateRestoredArtifactSlots(restored.m_setup, restored.m_ecs))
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

// 仅复制快照中的持久状态，遍历深度与本帧借用的输入留在原世界。
World World::clone() const
{
    World copy;
    copy.m_setup       = m_setup;
    copy.m_initialized = m_initialized;
    copy.m_ecs         = m_ecs.clone();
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
