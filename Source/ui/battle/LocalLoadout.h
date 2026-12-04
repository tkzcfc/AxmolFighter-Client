#pragma once

#include "mugen/sim/WorldSetup.h"

#include <cstdint>
#include <optional>
#include <unordered_map>

namespace gameui
{

// 按创角职业 + 当前 profession 构造装配；profession 必须属于该职业。
std::optional<mugen::sim::PlayerSetup> makeProfessionPlayerSetup(int32_t classId, int32_t professionId);
// 离线显式指定角色：创角职业的基础默认装配。
std::optional<mugen::sim::PlayerSetup> makeExplicitOfflinePlayerSetup(int32_t roleId);
// 用本地栏位覆盖 setup.hotbarLeafIds（按 hotbar_slot 表顺序）。
void applyHotbarLeaves(mugen::sim::PlayerSetup& setup, const std::unordered_map<int32_t, int32_t>& slotToLeaf);
// 本机会话角色：当前职业默认装配叠服务端确认的栏位；level 必须为正，无默认 overload。
std::optional<mugen::sim::PlayerSetup> makeSessionPlayerSetup(int32_t classId, int32_t professionId,
                                                              const std::unordered_map<int32_t, int32_t>& slotToLeaf,
                                                              int32_t level);
// 按 classId 预热：与本机会话同职业则用当前 profession+栏位，否则用该职业基础默认。
std::optional<mugen::sim::PlayerSetup> makeClassPlayerSetup(int32_t classId, int32_t sessionClassId,
                                                            int32_t sessionProfessionId,
                                                            const std::unordered_map<int32_t, int32_t>* sessionSlots);

}  // namespace gameui
