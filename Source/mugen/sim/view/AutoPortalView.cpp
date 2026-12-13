#include "mugen/sim/view/AutoPortalView.h"
#include "mugen/sim/World.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/room/RoomRules.h"
#include <algorithm>

namespace mugen::sim::view
{
namespace
{
// 受击盒的第二轴是纵深。横向预留转身镜像后的宽度，避免刚转身又与门重叠。
std::optional<AutoPortalView> nearestExit(const MapRegion& map, FixedVec3 position, const HitboxesComponent& body,
                                          FixedVec3 gate, Fixed radius)
{
    Fixed halfWidth = body.radius;
    Fixed halfDepth = body.radius;
    for (const auto& box : body.damage)
    {
        halfWidth = std::max({halfWidth, position.x - box.pos.x, box.pos.x + box.size.x - position.x});
        halfDepth = std::max({halfDepth, position.z - box.pos.y, box.pos.y + box.size.y - position.z});
    }

    // 沿移动方向按角色半径探测地图边缘，窄处允许缩减门外余量。
    const Fixed margin = Fixed::fromInt(8);
    const Fixed x = radius + halfWidth;
    const Fixed z = radius + halfDepth;
    const Fixed probe = margin + body.radius;
    const Fixed left   = map.getLeftRegion({gate.x - x - probe, position.z}) + body.radius;
    const Fixed right  = map.getRightRegion({gate.x + x + probe, position.z}) - body.radius;
    const Fixed bottom = map.getBottomRegion({position.x, gate.z - z - probe}) + body.radius;
    const Fixed top    = map.getTopRegion({position.x, gate.z + z + probe}) - body.radius;

    std::optional<AutoPortalView> best;
    const auto consider = [&](FixedVec3 delta) {
        if (!best || delta.lengthSq() < best->delta.lengthSq())
            best = AutoPortalView{delta, true};
    };
    if (left <= gate.x - x)
        consider({left - position.x, {}, {}});
    if (right >= gate.x + x)
        consider({right - position.x, {}, {}});
    if (bottom <= gate.z - z)
        consider({{}, {}, bottom - position.z});
    if (top >= gate.z + z)
        consider({{}, {}, top - position.z});
    return best;
}
}  // namespace

// 房间门按配置顺序创建；只取首个未探索且准入的目标，避免回到已访问房间。
std::optional<AutoPortalView> readAutoPortal(const World& world, Entity player)
{
    const auto& ecs = world.ecs();
    const auto& current = ecs.singleton<RoomState>();
    if (!current.victory || current.transferRoom != 0 || current.pvp || world.setup().mode != WorldMode::Battle)
        return std::nullopt;

    const auto* identity = ecs.tryGet<IdentityComponent>(player);
    const auto* role = ecs.tryGet<RoleStateComponent>(player);
    const auto* health = ecs.tryGet<HealthComponent>(player);
    if (!identity || (identity->roleType != EntityRoleType::kHero && !identity->playerSlot) ||
        !role || role->state == RoleStateId::Death || role->deathRequested || !health || health::rules::isDead(*health) ||
        ecs.has<InactiveComponent>(player) || ecs.has<DespawningComponent>(player))
        return std::nullopt;

    const auto& position = ecs.get<TransformComponent>(player).position;
    std::optional<AutoPortalView> result;
    bool pending = false;
    ecs.each<PortalStateComponent, TransformComponent, HitboxesComponent, ContactMemoryComponent>(
        [&](Entity portal, const PortalStateComponent& state, const TransformComponent& transform,
            const HitboxesComponent& boxes, const ContactMemoryComponent& memory) {
            if (ecs.has<InactiveComponent>(portal) || ecs.has<DespawningComponent>(portal))
                return;
            if (state.phase == PortalPhase::Transfer)
                pending = true;
            // 自动寻门跳过配置明确关闭的门，即使胜利流程统一切换了动作阶段。
            if (pending || result || boxes.radius <= Fixed{} || state.limit == PortalLimitType::Close ||
                state.roomId == current.roomId ||
                room::rules::isRoomVisited(world, state.roomId) ||
                !room::rules::queryPortalAdmission(world, state, PortalPhase::Active).keyCost)
                return;

            if (std::find(memory.contacts.begin(), memory.contacts.end(), player) != memory.contacts.end())
                result = nearestExit(ecs.singleton<MapRegion>(), position, ecs.get<HitboxesComponent>(player),
                                     transform.position, boxes.radius);
            else
                result = AutoPortalView{transform.position - position, false};
        });
    return pending ? std::nullopt : result;
}
}  // namespace mugen::sim::view
