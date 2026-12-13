#pragma once
#include "mugen/core/ecs/Entity.h"
#include "mugen/core/math/Fixed.h"
#include "mugen/core/reflect/Reflect.h"
#include <vector>

namespace mugen::sim
{
// 限时召唤物的归属与寿命。
struct SummonComponent
{
    // 直接主人。
    Entity owner;
    // 最终主人（主人也是召唤时取其根）。
    Entity root;
    // 剩余毫秒数。负值标识寿命到期，死亡不再受空中霸体延迟。
    Fixed remainingMs;
    MG_REFLECT(SummonComponent, owner, root, remainingMs)
};
// 变身组共享死亡与回收请求，每个形态各自保存成员表。
struct TransformLinkComponent
{
    // 全部形态实体（创建顺序）。
    std::vector<Entity> members;
    // 本实体在成员表中的下标。
    int32_t index = 0;
    MG_REFLECT(TransformLinkComponent, members, index)
};
}  // namespace mugen::sim
