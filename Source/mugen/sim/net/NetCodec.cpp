#include "NetCodec.h"

#include "mugen/core/serialize/BinaryArchive.h"

#include <string>
#include <utility>

namespace mugen::sim::net
{
namespace
{
// 带版本的世界配置封套标识，与旧的裸 WorldSetup 字节区分。
constexpr uint32_t kWorldSetupMagic = 0x57535450;
// 将反射值编码为确定性字节串。
template <class T>
std::string encode(const T& value)
{
    ByteBuffer buffer;
    BinaryWriter writer(buffer);
    writer.write(value);
    writer.finish();
    return std::string(reinterpret_cast<const char*>(buffer.data()), buffer.len());
}
// 从完整字节串解码反射值；载荷耗尽且无残留时返回 true。
template <class T>
bool decode(const std::string& bytes, T& value)
{
    ByteBuffer buffer;
    for (uint8_t byte : bytes)
        buffer.writeByte(byte);
    buffer.writeFinish();
    BinaryReader reader(buffer);
    T result{};
    if (!reader.read(result))
        return false;
    if (buffer.getPosition() != buffer.getSize())
        return false;
    value = std::move(result);
    return true;
}
}  // namespace

std::string encodeWorldSetup(const WorldSetup& setup)
{
    ByteBuffer buffer;
    BinaryWriter writer(buffer);
    writer.write(kWorldSetupMagic);
    writer.write(kWorldSetupCodecVersion);
    writer.write(setup);
    writer.finish();
    return std::string(reinterpret_cast<const char*>(buffer.data()), buffer.len());
}
bool decodeWorldSetup(const std::string& bytes, WorldSetup& setup)
{
    ByteBuffer buffer;
    for (uint8_t byte : bytes)
        buffer.writeByte(byte);
    buffer.writeFinish();
    BinaryReader reader(buffer);
    uint32_t magic = 0;
    uint32_t version = 0;
    WorldSetup result;
    if (!reader.read(magic) || magic != kWorldSetupMagic || !reader.read(version) ||
        version != kWorldSetupCodecVersion || !reader.read(result) || buffer.getPosition() != buffer.getSize())
        return false;
    std::string error;
    if (!validateWorldSetup(result, error))
        return false;
    setup = std::move(result);
    return true;
}
std::string encodePlayerInput(const PlayerInput& input)
{
    return encode(input);
}
bool decodePlayerInput(const std::string& bytes, PlayerInput& input)
{
    PlayerInput decoded;
    if (!decode(bytes, decoded) || !isValidPlayerInput(decoded))
        return false;
    input = std::move(decoded);
    return true;
}
std::string encodeFrameInput(const FrameInput& input)
{
    return encode(input);
}
bool decodeFrameInput(const std::string& bytes, FrameInput& input)
{
    FrameInput decoded;
    if (!decode(bytes, decoded))
        return false;
    if (!isValidFrameInput(decoded))
        return false;
    input = std::move(decoded);
    return true;
}
}  // namespace mugen::sim::net
