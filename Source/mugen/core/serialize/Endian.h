#pragma once

#include <cstdint>

namespace mugen
{

// 从至少两个字节的大端存储读取无符号整数。
inline uint16_t readUint16InBigEndian(const uint8_t* p)
{
    return (((uint16_t)p[0]) << 8) | (((uint16_t)p[1]));
}

// 从至少四个字节的大端存储读取无符号整数。
inline uint32_t readUint32InBigEndian(const uint8_t* p)
{
    return (((uint32_t)p[0]) << 24) | (((uint32_t)p[1]) << 16) | (((uint32_t)p[2]) << 8) | (((uint32_t)p[3]));
}

// 从至少八个字节的大端存储读取无符号整数。
inline uint64_t readUint64InBigEndian(const uint8_t* p)
{
    return (((uint64_t)p[0]) << 56) | (((uint64_t)p[1]) << 48) | (((uint64_t)p[2]) << 40) | (((uint64_t)p[3]) << 32) |
           (((uint64_t)p[4]) << 24) | (((uint64_t)p[5]) << 16) | (((uint64_t)p[6]) << 8) | (((uint64_t)p[7]));
}

// 向至少两个字节的存储写入大端无符号整数。
inline void writeUint16InBigEndian(uint8_t* p, uint16_t value)
{
    p[0] = (uint8_t)(value >> 8);
    p[1] = (uint8_t)(value);
}

// 向至少四个字节的存储写入大端无符号整数。
inline void writeUint32InBigEndian(uint8_t* p, uint32_t value)
{
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)(value);
}

// 向至少八个字节的存储写入大端无符号整数。
inline void writeUint64InBigEndian(uint8_t* p, uint64_t value)
{
    p[0] = (uint8_t)(value >> 56);
    p[1] = (uint8_t)(value >> 48);
    p[2] = (uint8_t)(value >> 40);
    p[3] = (uint8_t)(value >> 32);
    p[4] = (uint8_t)(value >> 24);
    p[5] = (uint8_t)(value >> 16);
    p[6] = (uint8_t)(value >> 8);
    p[7] = (uint8_t)(value);
}

}
