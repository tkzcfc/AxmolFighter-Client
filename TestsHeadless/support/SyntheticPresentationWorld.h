#pragma once

#include "mugen/avatar/data/AvatarAssetArchive.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/core/serialize/BinaryArchive.h"
#include "mugen/sim/World.h"
#include "mugen/sim/present/PresentationEvent.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace mugen::test
{

inline constexpr int32_t kDeliveryRoleId = 910001;
inline constexpr int32_t kDeliverySpineId = 910002;
inline constexpr int32_t kDeliveryPetId = 910010;
inline constexpr const char* kDeliverySkeleton = "/mugen/spine/q06_delivery/body.json";
inline constexpr const char* kDeliveryAtlas = "/mugen/spine/q06_delivery/body.atlas";
inline constexpr const char* kDeliveryMotion = "/mugen/motion/q06_delivery/body.motion";

// 填满 loadBytes 要求的受击保护与药品掉落槽；空归档无法通过索引校验。
inline conf::ConfigArchive syntheticPresentationConfigArchive()
{
    conf::ConfigArchive archive;
    using Role = conf::battle::HitProtectRole;
    const Role roles[] = {Role::AirJuggle, Role::PvpHit, Role::GetUp, Role::Frame, Role::Revive, Role::Wake};
    for (int32_t i = 0; i < 6; ++i)
    {
        conf::battle::BuffDef def;
        def.id = i + 1;
        def.hitProtectRole = roles[i];
        archive.battle_buff.push_back(def);
    }
    conf::GoodsConfig hp;
    hp.id = 1;
    hp.dropRole = conf::GoodsDropRole::HpPotion;
    archive.goods.push_back(hp);
    conf::GoodsConfig ep;
    ep.id = 2;
    ep.dropRole = conf::GoodsDropRole::EpPotion;
    archive.goods.push_back(ep);

    conf::battle::RoleDef role;
    role.id = kDeliveryRoleId;
    role.resSpineId = kDeliverySpineId;
    role.roleType = static_cast<int32_t>(EntityRoleType::kMonster);
    role.tier = 2;
    archive.battle_role.push_back(role);
    conf::ResSpineConfig spine;
    spine.id = kDeliverySpineId;
    spine.fileName = kDeliverySkeleton;
    spine.scale = Fixed::fromInt(1);
    archive.res_spine.push_back(spine);
    // 显式外观让普通 Role 使用真实异步独占身体，不依赖职业或会话状态。
    conf::AvatarClassConfig avatarClass;
    avatarClass.id = static_cast<int32_t>(CharacterClass::kUnknown);
    avatarClass.defaultBody = 910003;
    archive.avatar_class.push_back(avatarClass);
    conf::ResFashionConfig fashion;
    fashion.id = 910003;
    fashion.spine = std::string(kDeliveryAtlas);
    archive.res_fashion.push_back(fashion);
    conf::PetConfig pet;
    pet.id = kDeliveryPetId;
    pet.spineId = kDeliverySpineId;
    archive.pet.push_back(pet);
    return archive;
}

inline AvatarAssetArchive syntheticPresentationAvatarArchive()
{
    AvatarAssetArchive archive;
    const std::string box = "/mugen/motion/q06_delivery/idle.box";
    CombatTimeline timeline;
    timeline.duration = 1000;
    timeline.sourcePath = box;
    archive.combatTimelines.emplace(box, std::move(timeline));
    MotionMap motions;
    motions.sourcePath = kDeliveryMotion;
    MotionEntry entry;
    entry.id = "idle";
    entry.type = MotionEntryType::kSpine;
    entry.source = "idle";
    entry.boxPath = box;
    motions.defs.push_back({"idle", {entry}});
    archive.motionMaps.emplace(kDeliveryMotion, std::move(motions));
    return archive;
}

// 移走原存储以保持已有时间轴借用地址；REQUIRE 抛出时析构同样恢复。
class ScopedPresentationSingletons
{
public:
    ScopedPresentationSingletons()
        : m_config(std::move(conf::Config::instance()))
        , m_avatars(std::move(*AvatarAssetCache::getInstance()))
    {}
    ~ScopedPresentationSingletons()
    {
        *AvatarAssetCache::getInstance() = std::move(m_avatars);
        conf::Config::instance() = std::move(m_config);
    }
    ScopedPresentationSingletons(const ScopedPresentationSingletons&) = delete;
    ScopedPresentationSingletons& operator=(const ScopedPresentationSingletons&) = delete;

private:
    conf::Config m_config;
    AvatarAssetCache m_avatars;
};

inline std::vector<uint8_t> serializeConfigArchive(const conf::ConfigArchive& archive)
{
    ByteBuffer buffer;
    for (const auto value : conf::kConfigMagic)
        buffer.writeByte(value);
    buffer.writeUint32(conf::kConfigVersion);
    buffer.writeUint64(conf::configSchemaHash());
    BinaryWriter writer(buffer);
    if (!writer.write(archive))
        return {};
    writer.finish();
    return {buffer.data(), buffer.data() + buffer.len()};
}

inline std::vector<uint8_t> serializeAvatarArchive(const AvatarAssetArchive& archive)
{
    ByteBuffer buffer;
    for (uint8_t byte : kAvatarMagic)
        buffer.writeByte(byte);
    buffer.writeUint32(kAvatarVersion);
    buffer.writeUint64(avatarSchemaHash());
    BinaryWriter writer(buffer);
    if (!writer.write(archive))
        return {};
    writer.finish();
    return {buffer.data(), buffer.data() + buffer.len()};
}

// 通过生产 loadBytes 边界装入合成归档；失败保留原配置。
inline bool loadSyntheticConfigArchive()
{
    return conf::Config::instance().loadBytes(serializeConfigArchive(syntheticPresentationConfigArchive()));
}

inline bool initEmptyPresentationWorld(sim::World& world)
{
    sim::WorldSetup setup;
    setup.roomId = 0;
    setup.copyId = 0;
    setup.mode = sim::WorldMode::Battle;
    setup.aiEnabled = false;
    return world.init(setup);
}

inline void setMapIdentity(sim::World& world, std::string mapKey, int32_t roomId, uint64_t enteredFrame)
{
    auto& region = world.ecs().singleton<sim::MapRegion>();
    region.mapKey = std::move(mapKey);
    region.enteredFrame = enteredFrame;
    world.ecs().singleton<sim::RoomState>().roomId = roomId;
}

inline void setWorldFrame(sim::World& world, uint64_t frame)
{
    world.ecs().singleton<sim::WorldClock>().frame = frame;
}

inline void pushPresentationEvent(sim::World& world, sim::PresentationEvent event)
{
    auto& queue = world.ecs().singleton<sim::PresentationEvents>();
    event.seq = queue.nextSeq++;
    queue.events.push_back(std::move(event));
}

inline Entity addPresentationRole(sim::World& world)
{
    auto& ecs = world.ecs();
    const Entity entity = ecs.create();
    sim::IdentityComponent identity;
    identity.configId = kDeliveryRoleId;
    identity.roleType = EntityRoleType::kMonster;
    ecs.add(entity, identity);
    sim::TransformComponent transform;
    transform.position.x = Fixed::fromInt(100);
    ecs.add(entity, transform);
    sim::MotionStateComponent motion;
    motion.motionFile = kDeliveryMotion;
    motion.motionName = "idle";
    motion.timeMs = Fixed::fromInt(120);
    ecs.add(entity, motion);
    sim::HealthComponent health;
    health.hp = health.maxHp = Fixed::fromInt(100);
    ecs.add(entity, health);
    return entity;
}

}  // namespace mugen::test
