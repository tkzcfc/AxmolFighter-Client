#pragma once

#include "mugen/sim/WorldSetup.h"
#include "mugen/sim/input/FrameInput.h"
#include "mugen/core/serialize/BinaryArchive.h"

namespace mugen::sim
{
// 回放要求版本完全匹配；v26 扩展普通装配栏输入域至 16 键，拒绝旧域回放。
inline constexpr uint32_t kReplayVersion = 26;

// 回放二进制顺序：MGRP、版本、配置模式哈希、世界配置、帧输入、终局哈希。
struct Replay
{
    // 写入时使用的配置模式哈希。
    uint64_t configSchemaHash = 0;
    // 重建世界所需的初始配置。
    WorldSetup setup;
    // 从第一逻辑帧开始连续保存的输入。
    std::vector<FrameInput> frames;
    // 最后一帧结束后的世界哈希，重放完成后才能核对。
    uint64_t finalWorldHash = 0;

    // 将回放编码为确定性二进制数据。
    void serialize(ByteBuffer& buffer) const;
    // 整份回放通过版本、配置模式、初始配置和连续输入校验后才替换当前数据。
    bool deserialize(ByteBuffer& buffer, uint64_t loadedSchemaHash, std::string& error);
    // 编码回放并写入指定文件。
    bool save(const std::string& path, std::string& error) const;
    // 从指定文件读取并校验回放。
    bool load(const std::string& path, uint64_t loadedSchemaHash, std::string& error);
};
}  // namespace mugen::sim
