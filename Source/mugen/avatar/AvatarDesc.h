#pragma once

#include "mugen/conf/GameDef.h"
#include "mugen/core/StdC.h"

#include <optional>

NS_MG_BEGIN

// 挂件槽位：独立 spine，与身体同节点叠放（武器/翅膀同时嫁接到身体插槽）
enum class AvatarAccessorySlot : int32_t
{
    kWeapon    = 0,
    kWing      = 1,
    kHaloBack  = 2,  // 光环后层（与 kHaloFront 同一资源，不同动画）
    kHaloFront = 3,
    kCount     = 4,
};

// 幻影的独立骨架资源与职业动画，不参与身体图集合并。
struct AvatarPhantomDesc
{
    // 已校验的 ResSpine 资源 id，由渲染侧统一加载。
    int32_t resourceId = 0;
    // 移动时生成地面幻影的间隔，单位毫秒。
    int32_t intervalMs = 0;
    // 常驻幻影是否显示在角色身体前方。
    bool foreground = false;
    // 常驻幻影的待机循环动画名。
    std::string idleAnimation;
    // 地面幻影的移动非循环动画名。
    std::string moveAnimation;
    // 从移动回到待机时的消散非循环动画名。
    std::string fadeAnimation;
};

// 渲染一个角色所需的全部资源描述（逻辑侧可构造，不依赖渲染）
struct AvatarDesc
{
    // spine 骨架路径
    std::string skeleton;
    // 合并加载的图集列表；为空取骨架同名 .atlas
    std::vector<std::string> atlases;
    // spine 皮肤名；为空不切换
    std::string skin;
    // spine 缩放
    float scale = 1.0f;
    // .motion 文件（动作名 → spine 动画 + .box 时间轴）
    std::string motionFile;
    // 各挂件的 ResSpine id（0 = 无）
    std::array<int32_t, static_cast<size_t>(AvatarAccessorySlot::kCount)> accessories = {};
    // 仅已装备幻影时存在的独立表现描述。
    std::optional<AvatarPhantomDesc> phantom;
    // 职业（决定挂件插槽名与 z-order）
    CharacterClass characterClass = CharacterClass::kUnknown;

    // 返回指定槽位的挂件资源 id。
    int32_t accessory(AvatarAccessorySlot slot) const { return accessories[static_cast<size_t>(slot)]; }
    // 设置指定槽位的挂件资源 id。
    void setAccessory(AvatarAccessorySlot slot, int32_t resSpineId)
    {
        accessories[static_cast<size_t>(slot)] = resSpineId;
    }
};

NS_MG_END
