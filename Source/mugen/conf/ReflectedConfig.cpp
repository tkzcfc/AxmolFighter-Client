#include "ReflectedConfig.h"
#include "validation/ConfigSemantics.h"

#include "mugen/core/serialize/BinaryArchive.h"

#include "mugen/core/io/FileUtils.h"
#if !defined(MG_NO_VFS)
#include "vfs/VirtualFileSystem.h"
#endif

#include <vector>

namespace mugen::conf
{
// 返回进程共享的只读配置容器。
Config& Config::instance()
{
    static Config config;
    return config;
}

// 验证文件头和反射归档后替换当前配置。
bool Config::loadBytes(std::vector<uint8_t> bytes)
{
    if (bytes.empty() || bytes.size() > std::numeric_limits<uint32_t>::max())
        return false;

    ByteBuffer buffer(bytes.data(), static_cast<uint32_t>(bytes.size()));
    for (uint8_t expected : kConfigMagic)
    {
        uint8_t actual = 0;
        if (!buffer.getByte(actual) || actual != expected)
            return false;
    }

    uint32_t version    = 0;
    uint64_t schemaHash = 0;
    if (!buffer.getUint32(version) || !buffer.getUint64(schemaHash) || version != kConfigVersion)
        return false;
    if (schemaHash != configSchemaHash())
    {
        MG_LOG_E("config.bin schema mismatch, re-run config_converter");
        return false;
    }

    ConfigArchive archive;
    BinaryReader reader(buffer);
    if (!reader.read(archive) || !reader.ok() || buffer.getPosition() != buffer.getSize())
        return false;
    if (!validateConfigSemantics(archive))
        return false;

    std::array<int32_t, kHitProtectRoleSlots> hitProtectBuffIds{};
    std::array<int32_t, kGoodsDropRoleSlots> goodsDropIds{};
    if (!buildHitProtectIndex(archive, hitProtectBuffIds))
        return false;
    if (!buildGoodsDropIndex(archive, goodsDropIds))
        return false;

    // 所有失败出口均在发布前，保留旧归档的行存储及其借用指针。
    m_archive = std::move(archive);
    m_hitProtectBuffIds = hitProtectBuffIds;
    m_goodsDropIds = goodsDropIds;
    m_loaded  = true;
    return true;
}

// 每个非 None 受击保护角色必须恰好由一行 Buff 承担；转换器已校验，这里拒绝不一致的归档。
bool Config::buildHitProtectIndex(const ConfigArchive& archive,
                                 std::array<int32_t, kHitProtectRoleSlots>& ids)
{
    for (const auto& def : archive.battle_buff)
    {
        if (def.hitProtectRole == battle::HitProtectRole::None)
            continue;
        const auto slot = static_cast<size_t>(def.hitProtectRole);
        if (slot >= ids.size())
        {
            MG_LOG_E("Buff {} has invalid hitProtectRole {}", def.id, slot);
            return false;
        }
        if (ids[slot] != 0)
        {
            MG_LOG_E("hitProtectRole {} is used by buffs {} and {}", slot, ids[slot], def.id);
            return false;
        }
        ids[slot] = def.id;
    }
    for (size_t slot = 1; slot < ids.size(); ++slot)
    {
        if (ids[slot] == 0)
        {
            MG_LOG_E("hitProtectRole {} has no buff", slot);
            return false;
        }
    }
    return true;
}

// 查询加载时建立的受击保护索引。
int32_t Config::hitProtectBuffId(battle::HitProtectRole role) const
{
    const auto slot = static_cast<size_t>(role);
    MG_ASSERT(role != battle::HitProtectRole::None && slot < m_hitProtectBuffIds.size());
    return m_hitProtectBuffIds[slot];
}

// 每个非 None 随机掉落角色必须恰好由一行物品承担；转换器已校验，这里拒绝不一致的归档。
bool Config::buildGoodsDropIndex(const ConfigArchive& archive,
                                std::array<int32_t, kGoodsDropRoleSlots>& ids)
{
    for (const auto& row : archive.goods)
    {
        if (row.dropRole == GoodsDropRole::None)
            continue;
        const auto slot = static_cast<size_t>(row.dropRole);
        if (slot >= ids.size())
        {
            MG_LOG_E("Goods {} has invalid dropRole {}", row.id, slot);
            return false;
        }
        if (ids[slot] != 0)
        {
            MG_LOG_E("dropRole {} is used by goods {} and {}", slot, ids[slot], row.id);
            return false;
        }
        ids[slot] = row.id;
    }
    for (size_t slot = 1; slot < ids.size(); ++slot)
    {
        if (ids[slot] == 0)
        {
            MG_LOG_E("dropRole {} has no goods", slot);
            return false;
        }
    }
    return true;
}

// 查询加载时建立的随机掉落索引。
int32_t Config::goodsDropId(GoodsDropRole role) const
{
    const auto slot = static_cast<size_t>(role);
    MG_ASSERT(role != GoodsDropRole::None && slot < m_goodsDropIds.size());
    return m_goodsDropIds[slot];
}

// 读取文件内容后委托给内存加载流程。
bool Config::load(const std::string& path)
{
#if defined(MG_NO_VFS)
    (void)path;
    return false;
#else
    std::vector<uint8_t> bytes;
    if (io::vfs()->readFile(path, bytes) != vfs::Error::OK)
        return false;
    return loadBytes(std::move(bytes));
#endif
}
}  // namespace mugen::conf
