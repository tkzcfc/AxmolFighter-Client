#pragma once

namespace mugen
{

// 城镇显式登记的远端角色表现精度，不改变模拟状态。
enum class TownRemoteDetail
{
    Hidden,   // 休眠，不创建或推进表现节点。
    Reduced,  // 保留换装，降低骨骼与挂件求姿态频率。
    Full,     // 每个渲染帧正常求姿态。
};

// 城镇名单分配给单个远端角色的表现预算。
struct TownRemotePresentation
{
    TownRemoteDetail detail = TownRemoteDetail::Hidden;  // 身体表现精度。
    bool decorations = false;                          // 宠物、光环与轨迹装饰开关。
};

}  // namespace mugen
