#include "mugen/sim/motion/MapRegion.h"
#include "mugen/conf/LayerLoader.h"

namespace mugen::sim
{
// 完整读取成功后才发布新区域，空范围也是有效地图。
bool MapRegion::load(const std::string& layerFile)
{
    const auto layer = LayerLoader::load(layerFile);
    if (layer.status != LayerLoadStatus::Success)
        return false;
    std::vector<MoveRange> ranges;
    ranges.reserve(layer.moveRanges.size());
    for (const auto& range : layer.moveRanges)
        ranges.push_back({range.x, range.y, range.width, range.height});
    moveRanges = std::move(ranges);
    return true;
}
namespace
{
// 边线也可通行。优先采用与探测点同一行或列的区域，均不相交时才用其余区域的外沿。
Fixed boundary(const MapRegion& region, FixedVec2 point, bool horizontal, bool lower)
{
    for (const auto& range : region.moveRanges)
    {
        const bool insideX = point.x >= range.x && point.x <= range.x + range.width;
        const bool insideY = point.y >= range.y && point.y <= range.y + range.height;
        if (insideX && insideY)
            return horizontal ? point.x : point.y;
    }
    const Fixed value = horizontal ? point.x : point.y;
    const Fixed cross = horizontal ? point.y : point.x;
    Fixed fallback    = value;
    Fixed result      = value;
    bool matched      = false;
    for (const auto& range : region.moveRanges)
    {
        const Fixed start  = horizontal ? range.y : range.x;
        const Fixed length = horizontal ? range.height : range.width;
        const Fixed edge   = (horizontal ? range.x : range.y) +
                           (lower ? Fixed{} : horizontal ? range.width : range.height);
        if (cross >= start && cross <= start + length)
        {
            matched = true;
            if ((lower ? value < edge : value > edge) && (result == value || (lower ? edge < result : edge > result)))
                result = edge;
        }
        else if (fallback == value || (lower ? edge < fallback : edge > fallback))
            fallback = edge;
    }
    if (matched)
        return result;
    return (lower ? value < fallback : value > fallback) ? fallback : value;
}
}  // namespace
// 返回点左侧边界。
Fixed MapRegion::getLeftRegion(FixedVec2 point) const
{
    return boundary(*this, point, true, true);
}
// 返回点右侧边界。
Fixed MapRegion::getRightRegion(FixedVec2 point) const
{
    return boundary(*this, point, true, false);
}
// 返回点上侧边界。
Fixed MapRegion::getTopRegion(FixedVec2 point) const
{
    return boundary(*this, point, false, false);
}
// 返回点下侧边界。
Fixed MapRegion::getBottomRegion(FixedVec2 point) const
{
    return boundary(*this, point, false, true);
}
}  // namespace mugen::sim
