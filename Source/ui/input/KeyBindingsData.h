#pragma once

#include "mugen/sim/input/InputSampler.h"

#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace gameui
{
// 一个物理键绑定到的逻辑输入：方向键或逻辑按键二选一。
struct BoundInput
{
    // 是否绑定到方向键。
    bool isDirection = false;
    // 方向键（isDirection 为 true 时有效）。
    mugen::sim::DirectionKey direction = mugen::sim::DirectionKey::Left;
    // 逻辑按键（isDirection 为 false 时有效）。
    mugen::sim::InputKey key = mugen::sim::InputKey::None;
};

// 存储使用物理键的规范名，不依赖引擎枚举的数值。
using NamedKeyBindings = std::map<std::string, BoundInput, std::less<>>;

// 读取结果；错误时整套 bindings 为默认值，error 说明重置原因。
struct KeyBindingsLoadResult
{
    // 校验后的整套键位，不与默认值部分合并。
    NamedKeyBindings bindings;
    // 成功时为空；失败时由存储层输出英文日志。
    std::string error;
};

// 默认键位的唯一来源，客户端与无引擎测试共用。
NamedKeyBindings defaultKeyBindings();
// 校验物理键名、单个逻辑输入，以及方向和 Attack/Skill 至少各绑定一次；不修改传入的键位。
bool validateKeyBindings(const NamedKeyBindings& bindings, std::string& error);
// 每行存储 KEY_NAME=InputName；非法数据拒绝保存并返回原因。
std::optional<std::string> serializeKeyBindings(const NamedKeyBindings& bindings, std::string& error);
// 任一重复物理键、未知键名、格式错误或缺少方向/Attack/Skill 均拒绝整套并返回默认值。
KeyBindingsLoadResult parseKeyBindings(std::string_view text);
}  // namespace gameui
