// [5.1] DisplacementSystem
// 读：WorldClock、MapRegion、房间阻断、实体身份与激活状态、暂停、角色状态、移动权限、碰撞半径、变换和位移
// 写：TransformComponent 的位置、DisplacementComponent 的积分结果与接触标志
// 消费：—
// 产生：`DisplacementEvent`（曲线耗尽时经 displacement::rules::settle）
#include "mugen/sim/Systems.h"
#include "mugen/sim/World.h"
#include "mugen/sim/motion/DisplacementRules.h"
#include "mugen/sim/room/RoomWarning.h"
#include "mugen/conf/BattleConst.h"
#include "mugen/conf/battle/ClipDef.h"

namespace mugen::sim
{
namespace
{
// 比较横向与纵深的位移量，不计方向。
Fixed absFixed(Fixed value)
{
    return value < Fixed{} ? -value : value;
}

// 探测点沿移动方向偏移一个半径，静止轴不偏移。
Fixed signFixed(Fixed value)
{
    return Fixed::fromInt(value > Fixed{} ? 1 : value < Fixed{} ? -1 : 0);
}

// 禁行时横向与纵深仍按各轴倍率积分，垂直方向只消除向上的初速。
void integrateAxes(const TransformComponent& transform, DisplacementComponent& d, Fixed dtMs, bool moving, bool cannotMove)
{
    auto v = d.velocity;
    v.x *= moving || cannotMove ? d.velocityScale.x : d.defaultVelocityScale;
    v.y *= moving ? d.velocityScale.y : d.defaultVelocityScale;
    v.z *= moving || cannotMove ? d.velocityScale.z : d.defaultVelocityScale;
    if (cannotMove && v.y > Fixed{})
        v.y = {};
    const Fixed dt = dtMs * d.extraTimeScale;
    d.elapsedMs += dt;
    const auto x = displacement::integrate(
        d.elapsedMs, v.x,
        transform.vectorX * d.acceleration.x * (cannotMove ? d.velocityScale.x : Fixed::fromInt(1)),
        d.accelerationTime.x, d.velocityTime.x, dt);
    const bool grounded = transform.position.y == Fixed{} && v.y == Fixed{} && d.acceleration.y == Fixed{};
    const auto y        = displacement::integrate(d.elapsedMs, v.y, d.acceleration.y, d.accelerationTime.y,
                                                  d.velocityTime.y, dt, grounded ? Fixed{} : d.gravity * conf::kGravity);
    const auto z = displacement::integrate(
        d.elapsedMs, v.z,
        transform.vectorZ * d.acceleration.z * (cannotMove ? d.velocityScale.z : Fixed::fromInt(1)),
        d.accelerationTime.z, d.velocityTime.z, dt);
    d.velocity = {x.velocity, y.velocity, z.velocity};
    d.offset   = {x.offset, y.offset, z.offset * conf::kZRate};
}

// 下落速度恰好达到阈值时仍按躺地处理。禁止反弹时保留撞地标志，但清除三轴速度。
void resolveLanding(DisplacementComponent& d, Fixed verticalSpeed)
{
    if (verticalSpeed < -conf::kBounces && d.bounces > Fixed{})
    {
        d.floor = true;
        if (d.floorPolicy != 0 || d.noFloorBounce)
            d.velocity = {};
        else
            d.velocity.y = -verticalSpeed * d.bounces;
    }
    else
    {
        d.lie = true;
        d.velocity = {};
    }
}

// 只有穿地才处理冲击。恰好落在地面时，仅垂直速度为零才记作躺地。
void resolveGround(TransformComponent& transform, DisplacementComponent& d)
{
    const Fixed verticalSpeed = d.velocity.y;
    if (transform.position.y > Fixed{})
    {
        if (verticalSpeed < Fixed{})
            d.air = true;
    }
    else if (transform.position.y < Fixed{})
    {
        transform.position.y = {};
        if (verticalSpeed < Fixed{})
            resolveLanding(d, verticalSpeed);
    }
    else if (verticalSpeed == Fixed{})
        d.lie = true;
}

// 沿移动方向用半径探测左右边界，越界时将中心移回边界内侧。
void constrainX(const MapRegion& region, Fixed radius, TransformComponent& transform, DisplacementComponent& d)
{
    const FixedVec2 point{transform.position.x + signFixed(d.offset.x) * radius, transform.position.z};
    if (d.offset.x < Fixed{})
    {
        const Fixed bound = region.getLeftRegion(point);
        if (point.x != bound)
        {
            d.wall = true;
            transform.position.x = bound + radius;
        }
    }
    else if (d.offset.x > Fixed{})
    {
        const Fixed bound = region.getRightRegion(point);
        if (point.x != bound)
        {
            d.wall = true;
            transform.position.x = bound - radius;
        }
    }
}

// 纵深对应地图平面的第二轴。
void constrainZ(const MapRegion& region, Fixed radius, TransformComponent& transform, DisplacementComponent& d)
{
    const FixedVec2 point{transform.position.x, transform.position.z + signFixed(d.offset.z) * radius};
    if (d.offset.z < Fixed{})
    {
        const Fixed bound = region.getBottomRegion(point);
        if (point.y != bound)
        {
            d.wall = true;
            transform.position.z = bound + radius;
        }
    }
    else if (d.offset.z > Fixed{})
    {
        const Fixed bound = region.getTopRegion(point);
        if (point.y != bound)
        {
            d.wall = true;
            transform.position.z = bound - radius;
        }
    }
}

// 先修正位移较大的轴，另一轴用修正后的位置探测。两轴位移绝对值相等时都不修正。
void constrainToMap(const MapRegion& region, Fixed radius, TransformComponent& transform, DisplacementComponent& d)
{
    if (region.moveRanges.empty() || d.wallPolicy == static_cast<int32_t>(conf::battle::ClipWallPolicy::Pass))
        return;
    const auto& offset = d.offset;
    if (absFixed(offset.z) < absFixed(offset.x))
    {
        constrainX(region, radius, transform, d);
        constrainZ(region, radius, transform, d);
    }
    else if (absFixed(offset.z) > absFixed(offset.x))
    {
        constrainZ(region, radius, transform, d);
        constrainX(region, radius, transform, d);
    }
}
}  // namespace

// 角色时间轴之后出生的实体从下一帧开始积分。跳过更新时保留上次的位移标志。
void runDisplacement(World& world)
{
    const Fixed dtMs   = world.ecs().singleton<WorldClock>().dtMs;
    const auto& region = world.ecs().singleton<MapRegion>();
    world.ecs().each<TransformComponent, DisplacementComponent, HitboxesComponent>(
        [&](Entity entity, TransformComponent& transform, DisplacementComponent& d, const HitboxesComponent& hitboxes) {
            if (world.ecs().has<DespawningComponent>(entity) || world.ecs().has<InactiveComponent>(entity))
                return;
            if (room::rules::roleUpdatesBlocked(world, entity))
                return;
            const auto& born = world.ecs().get<IdentityComponent>(entity).born;
            if (born.frame == world.frame() && born.stage > SpawnStage::RoleTimeline)
                return;
            if (const PauseComponent* pause = world.ecs().tryGet<PauseComponent>(entity))
                if (pause->paused)
                    return;
            const auto last = transform.position;
            const auto* roleState = world.ecs().tryGet<RoleStateComponent>(entity);
            const bool moving = roleState && role::isMoveState(roleState->state) &&
                                roleState->state != RoleStateId::Attack;
            const auto* status = world.ecs().tryGet<StatusFlagsComponent>(entity);
            const bool cannotMove = status && !status->canMove();

            integrateAxes(transform, d, dtMs, moving, cannotMove);
            // 刹停取积分后的速度，落地清速不会追补本帧的刹停标志。
            const auto& velocity = d.velocity;
            d.brake = d.air = d.floor = d.lie = d.wall = false;
            if (velocity.x == Fixed{} && velocity.y == Fixed{} && velocity.z == Fixed{})
                d.brake = true;
            transform.position.x += d.offset.x;
            transform.position.y += d.offset.y;
            transform.position.z += d.offset.z;
            resolveGround(transform, d);
            constrainToMap(region, hitboxes.radius, transform, d);

            // 实际偏移包含地面和地图修正，随后才结算曲线，跟随另行处理。
            d.offset = {transform.position.x - last.x, transform.position.y - last.y, transform.position.z - last.z};
            displacement::rules::settle(world, entity);
        });
}
}  // namespace mugen::sim
