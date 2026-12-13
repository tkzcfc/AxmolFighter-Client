#pragma once
#include "mugen/core/reflect/Reflect.h"
#include "mugen/core/math/FixedVec2.h"
#include <cstdint>
#include <string>
#include <vector>

namespace mugen::sim
{
// 地图上一块矩形可移动区域。
struct MoveRange
{
    // 矩形左下角和尺寸。
    Fixed x, y, width, height;
    MG_REFLECT(MoveRange, x, y, width, height)
};
// 每场世界独有的地图可移动区域集合（移植自旧实现 MapRegion）。
struct MapRegion
{
    // 已加载的地图配置键。
    std::string mapKey;
    // 最近一次成功换房的逻辑帧；初始进入为 0，重载移动区域不修改。
    uint64_t enteredFrame = 0;
    // 角色可移动的矩形区域。
    std::vector<MoveRange> moveRanges;
    // 成功时替换移动范围；失败保留全部旧事实，地图键与进入帧由调用者提交。
    bool load(const std::string& layerFile);
    // 查询点左侧可通行边界。
    Fixed getLeftRegion(FixedVec2 point) const;
    // 查询点右侧可通行边界。
    Fixed getRightRegion(FixedVec2 point) const;
    // 查询点上侧可通行边界。
    Fixed getTopRegion(FixedVec2 point) const;
    // 查询点下侧可通行边界。
    Fixed getBottomRegion(FixedVec2 point) const;
    MG_REFLECT(MapRegion, mapKey, enteredFrame, moveRanges)
};
}  // namespace mugen::sim
