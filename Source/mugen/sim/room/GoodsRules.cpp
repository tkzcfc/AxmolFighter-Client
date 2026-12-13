#include "mugen/sim/room/GoodsRules.h"
#include "mugen/sim/room/RoomRules.h"
#include "mugen/sim/World.h"
#include <limits>

namespace mugen::sim
{
namespace
{
// 接纳 Collect 后重播收集动作，并清除上一轮动画尾段状态。
void resetCollectGoodsMotion(MotionStateComponent& motion)
{
    motion.motionName         = "death";
    motion.entryId.clear();
    motion.timeMs             = {};
    motion.rate               = Fixed::fromInt(1);
    motion.loop               = false;
    motion.playing            = true;
    motion.completedLoops     = 0;
    motion.completedThisFrame = false;
}
}  // namespace

namespace room::rules
{
// 收集锁、放置、钥匙和共同表现共用一次准入。
bool acceptGoodsCollect(World& world, Entity goods, Entity collector, const conf::GoodsConfig& config,
                        GoodsCollectMode mode)
{
    auto& state = world.ecs().get<GoodsStateComponent>(goods);
    if (state.phase != GoodsPhase::Idle && !(mode == GoodsCollectMode::Automatic && state.phase == GoodsPhase::Spurt))
        return false;
    auto& run = world.ecs().singleton<CopyRunState>();
    const int64_t balance = static_cast<int64_t>(run.portalKeys) + config.portalKey;
    if (config.portalKey < 0 || run.portalKeys < 0 || balance > std::numeric_limits<int32_t>::max())
    {
        MG_LOG_E("Cannot collect goods {}: portal key balance {} plus grant {} is not representable", config.id,
                 run.portalKeys, config.portalKey);
        return false;
    }
    state.phase = GoodsPhase::Collect;
    state.collector = collector;
    recordPlacementReleased(world, goods);
    run.portalKeys = static_cast<int32_t>(balance);
    resetCollectGoodsMotion(world.ecs().get<MotionStateComponent>(goods));
    if (config.soundPick > 0)
    {
        CueEvent event;
        event.entity = goods;
        event.kind   = CueKind::Sound;
        event.id     = config.soundPick;
        world.ecs().singleton<EventQueue<CueEvent>>().push(event);
    }
    return true;
}
}  // namespace room::rules
}  // namespace mugen::sim
