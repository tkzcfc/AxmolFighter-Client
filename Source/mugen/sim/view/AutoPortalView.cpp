#include "mugen/sim/view/AutoPortalView.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/World.h"
#include "mugen/sim/anim/HitboxRules.h"
#include "mugen/sim/combat/HealthRules.h"
#include "mugen/sim/room/RoomRules.h"
#include <algorithm>
#include <limits>
#include <vector>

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

// 横穿障碍时先沿纵深绕到可通行的一侧，越过远端前保持该纵深，避免反复撞回原位。
FixedVec3 steerAroundObstacles(const WorldECS& ecs, Entity player, FixedVec3 position, FixedVec3 delta)
{
    const auto& body = ecs.get<HitboxesComponent>(player);
    const auto& map = ecs.singleton<MapRegion>();
    const Fixed goal = position.x + delta.x;
    const bool right = delta.x > Fixed{};
    FixedVec3 direction = delta;
    Fixed nearest = right ? delta.x : -delta.x;
    ecs.each<ObstacleStateComponent, HitboxesComponent>(
        [&](Entity obstacle, const ObstacleStateComponent&, const HitboxesComponent& wall) {
            if (ecs.has<InactiveComponent>(obstacle) || ecs.has<DespawningComponent>(obstacle) || wall.damage.empty())
                return;
            for (const auto& box : wall.damage)
                for (const auto& hero : body.damage)
                {
                    if (hero.pos.z >= box.pos.z + box.size.z || box.pos.z >= hero.pos.z + hero.size.z)
                        continue;
                    const Fixed width = std::max(position.x - hero.pos.x, hero.pos.x + hero.size.x - position.x);
                    const Fixed left = box.pos.x - width;
                    const Fixed end = box.pos.x + box.size.x + width;
                    if (right ? goal <= end || position.x >= end : goal >= left || position.x <= left)
                        continue;
                    const Fixed gap = right ? left - position.x : position.x - end;
                    if (gap >= nearest || gap > body.radius)
                        continue;
                    const Fixed down = box.pos.y - hero.pos.y - hero.size.y;
                    const Fixed up = box.pos.y + box.size.y - hero.pos.y;
                    if (down >= Fixed{} || up <= Fixed{})
                    {
                        direction = {delta.x, {}, {}};
                        nearest = gap;
                        continue;
                    }
                    const Fixed low = position.z + down - body.radius;
                    const Fixed high = position.z + up + body.radius;
                    const bool below = map.getBottomRegion({position.x, low}) == low;
                    const bool above = map.getTopRegion({position.x, high}) == high;
                    if (!below && !above)
                        continue;
                    direction = {{}, {}, above && (!below || up <= -down) ? up : down};
                    nearest = gap;
                }
        });
    return direction;
}

// 防守波次复用房间表，怪物已在本房生成，波次模板和自环都不是下一间。
bool isRoomExit(const conf::RoomConfig& source, int32_t dest)
{
    if (dest <= 0 || dest == source.id)
        return false;
    const auto& waves = source.battleRuleParam;
    return source.battleRuleType != static_cast<int32_t>(EnumBattleRule::Defense) ||
           std::find(waves.begin(), waves.end(), dest) == waves.end();
}

// 门心允许在地图外。将站位收进移动半径后，用实际受击盒检查边缘能否产生正体积接触。
std::optional<FixedVec3> portalApproach(const MapRegion& map, const HitboxesComponent& body, FixedVec3 position,
                                        FixedVec3 gate, Fixed radius)
{
    if (map.moveRanges.empty())
        return gate - position;
    const Fixed span = radius + radius;
    const WorldBox volume{{gate.x - radius, gate.z - radius, gate.y}, {span, span, span}};
    std::optional<FixedVec3> best;
    for (const auto& range : map.moveRanges)
    {
        const Fixed left = range.x + body.radius, right = range.x + range.width - body.radius;
        const Fixed bottom = range.y + body.radius, top = range.y + range.height - body.radius;
        if (left > right || bottom > top)
            continue;
        const FixedVec3 point{std::clamp(gate.x, left, right), {}, std::clamp(gate.z, bottom, top)};
        // 门心本身可站立时保留直接寻门，不因动作切换时短暂缺框而改选其他门。
        if (point.x == gate.x && point.z == gate.z)
            return gate - position;
        const auto delta = point - position;
        for (auto box : body.damage)
        {
            // WorldBox 的第二轴是纵深，第三轴是高度。
            box.pos.x += delta.x;
            box.pos.y += delta.z;
            box.pos.z += delta.y;
            if (worldBoxesOverlap(volume, box, nullptr) && (!best || delta.lengthSq() < best->lengthSq()))
                best = delta;
        }
    }
    return best;
}

// 与房间生成一致，每扇房间门只使用首个目的地。这里只检查结构，保留尚未解锁的门。
std::optional<PortalStateComponent> configuredExit(const conf::RoomConfig& source, size_t i)
{
    if (source.portalIds[i] <= 0 || i >= source.portalDestType.size() ||
        source.portalDestType[i] != PortalTransferType::Room || i >= source.portalDestRoomIds.size() ||
        source.portalDestRoomIds[i].empty())
        return std::nullopt;
    const auto& config = conf::Config::instance();
    const auto* row = config.find<conf::PortalConfig>(source.portalIds[i]);
    const int32_t dest = source.portalDestRoomIds[i].front();
    if (!row || row->radius <= 0 || !isRoomExit(source, dest) || !config.find<conf::RoomConfig>(dest))
        return std::nullopt;
    const auto limit = portalLimitTypeFromCode(i < source.portalLimitType.size() ? source.portalLimitType[i] : 0);
    if (!limit || (*limit == PortalLimitType::Key &&
                   (i >= source.portalLimitValue.size() || source.portalLimitValue[i] < 0)))
        return std::nullopt;
    PortalStateComponent gate;
    gate.configId = row->id;
    gate.roomId = dest;
    gate.limit = *limit;
    gate.limitValue = i < source.portalLimitValue.size() ? source.portalLimitValue[i] : 0;
    return gate;
}

// 配置明确关闭的门不作自动目标，其余限制共享实际传送的只读准入查询。
bool admissible(const World& world, const PortalStateComponent& gate)
{
    return gate.limit != PortalLimitType::Close &&
           room::rules::queryPortalAdmission(world, gate, PortalPhase::Active).keyCost.has_value();
}

// 当前房间和回访房间均只考虑余额能容纳的钥匙。
bool grantsKey(int32_t goodsId, int32_t balance)
{
    const auto* row = conf::Config::instance().find<conf::GoodsConfig>(goodsId);
    return row && row->radius > 0 && row->portalKey > 0 && balance >= 0 &&
           balance <= std::numeric_limits<int32_t>::max() - row->portalKey;
}

// 未拾取的配置物品重进时会再次生成。动态掉落没有跨房间放置身份。
bool hasRemainingKey(const World& world, const conf::RoomConfig& source)
{
    const auto balance = world.ecs().singleton<CopyRunState>().portalKeys;
    for (size_t i = 0; i < source.goodIds.size(); ++i)
    {
        const RoomPlacement placement{source.id, RoomPlacementKind::Goods, static_cast<uint32_t>(i)};
        if (source.goodIds[i] > 0 && grantsKey(source.goodIds[i], balance) &&
            !room::rules::isPlacementReleased(world, placement))
            return true;
    }
    return false;
}

// 只追逐已落地、可由英雄接触拾取的钥匙。多把钥匙按创建顺序逐个拾取。
std::optional<AutoPortalView> keyTarget(const WorldECS& ecs, FixedVec3 position)
{
    const int32_t balance = ecs.singleton<CopyRunState>().portalKeys;
    std::optional<AutoPortalView> result;
    ecs.each<GoodsStateComponent, TransformComponent, HitboxesComponent, MotionStateComponent>(
        [&](Entity goods, const GoodsStateComponent& state, const TransformComponent& transform,
            const HitboxesComponent& boxes, const MotionStateComponent&) {
            if (result || state.phase != GoodsPhase::Idle || boxes.radius <= Fixed{} ||
                ecs.has<InactiveComponent>(goods) || ecs.has<DespawningComponent>(goods))
                return;
            if (grantsKey(state.configId, balance))
                result = AutoPortalView{transform.position - position, false};
        });
    return result;
}

// 已探索房间的最短回溯路径只需保留当前房间的第一步。
struct ReturnStep
{
    int32_t roomId;       // 待展开的已探索房间。
    AutoPortalView first; // 当前房间的实际门或脱离点。
};

// 仅已探索目标可作中转，准入规则对此免收钥匙，所以整条路径只需核对终点费用。
std::optional<AutoPortalView> findFrontier(const World& world, std::vector<ReturnStep>& queue)
{
    const int32_t origin = world.ecs().singleton<RoomState>().roomId;
    for (size_t head = 0; head < queue.size(); ++head)
    {
        const auto step = queue[head];
        const auto& source = conf::Config::instance().get<conf::RoomConfig>(step.roomId);
        // 漏捡的钥匙也是探索目标，避免先绕去更远的支路再原路折返。
        if (hasRemainingKey(world, source))
            return step.first;
        for (size_t i = 0; i < source.portalIds.size(); ++i)
        {
            auto gate = configuredExit(source, i);
            if (!gate || gate->roomId == origin)
                continue;
            // 已探索房间重新清场后的预测；抵达后仍从现场实体重新选择。
            gate->phase = PortalPhase::Active;
            if (!admissible(world, *gate))
                continue;
            if (!room::rules::isRoomVisited(world, gate->roomId))
                return step.first;
            if (std::none_of(queue.begin(), queue.end(), [&](const ReturnStep& node) { return node.roomId == gate->roomId; }))
                queue.push_back({gate->roomId, step.first});
        }
    }
    return std::nullopt;
}
}  // namespace

// 结算只看房间结构，不因余额不足或门尚未激活提前结束。
bool hasRoomExit(const World& world)
{
    const auto& source = world.ecs().singleton<RoomState>().config;
    for (size_t i = 0; i < source.portalIds.size(); ++i)
        if (configuredExit(source, i))
            return true;
    return false;
}

// 当前房间按实体创建顺序优先选择首个可达的新房间，只有无直接出口时才回溯。
std::optional<AutoPortalView> readAutoPortal(const World& world, Entity player)
{
    const auto& ecs = world.ecs();
    const auto& current = ecs.singleton<RoomState>();
    if (!current.enabled || !current.victory || current.failure || current.returnToTown || current.transferRoom != 0 ||
        current.pvp || world.setup().mode != WorldMode::Battle)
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
    std::vector<ReturnStep> queue;
    bool pending = false;
    ecs.each<PortalStateComponent, TransformComponent, HitboxesComponent, ContactMemoryComponent>(
        [&](Entity portal, const PortalStateComponent& state, const TransformComponent& transform,
            const HitboxesComponent& boxes, const ContactMemoryComponent& memory) {
            if (ecs.has<InactiveComponent>(portal) || ecs.has<DespawningComponent>(portal))
                return;
            if (state.phase == PortalPhase::Transfer)
                pending = true;
            if (pending || result || boxes.radius <= Fixed{} || !isRoomExit(current.config, state.roomId) ||
                !admissible(world, state))
                return;

            const auto& map = ecs.singleton<MapRegion>();
            const auto& body = ecs.get<HitboxesComponent>(player);
            std::optional<AutoPortalView> target;
            if (std::find(memory.contacts.begin(), memory.contacts.end(), player) != memory.contacts.end())
                target = nearestExit(map, position, body, transform.position, boxes.radius);
            else if (const auto delta = portalApproach(map, body, position, transform.position, boxes.radius))
                target = AutoPortalView{*delta, false};
            if (!target)
                return;
            if (!room::rules::isRoomVisited(world, state.roomId))
                result = target;
            else if (std::none_of(queue.begin(), queue.end(), [&](const ReturnStep& node) { return node.roomId == state.roomId; }))
                queue.push_back({state.roomId, *target});
        });
    if (pending)
        return std::nullopt;
    if (!result)
        result = findFrontier(world, queue);
    if (identity->kind == SpawnKind::Role && identity->roleType == EntityRoleType::kHero)
        if (const auto key = keyTarget(ecs, position))
            result = key;
    if (result && !result->needsReentry && result->delta.x != Fixed{})
        result->delta = steerAroundObstacles(ecs, player, position, result->delta);
    return result;
}
}  // namespace mugen::sim::view
