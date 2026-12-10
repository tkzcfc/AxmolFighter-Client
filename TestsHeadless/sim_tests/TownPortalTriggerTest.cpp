#include "doctest.h"

#include "ui/town/TownPortalTrigger.h"

#include <cstdint>
#include <vector>

using gameui::TownPortalGate;
using gameui::TownPortalTrigger;

namespace
{
using mugen::Fixed;

constexpr auto kInt = Fixed::fromInt;

TownPortalGate gate(int32_t portalId, int64_t x, int64_t z, int64_t radius)
{
    return TownPortalGate{portalId, kInt(x), kInt(z), kInt(radius)};
}

std::vector<TownPortalGate> twoOverlappingGates()
{
    // 两扇圆心与半径都相同的门：同一帧可同时产生边沿。
    return {gate(140, 100, 100, 200), gate(172, 100, 100, 200)};
}
}  // namespace

TEST_CASE("TownPortalTrigger: born inside never fires until exit and re-entry")
{
    TownPortalTrigger trigger;
    trigger.resetGates({gate(140, 100, 100, 200)});

    trigger.initializeAt(kInt(100), kInt(100));
    CHECK_FALSE(trigger.update(kInt(100), kInt(100)).has_value());
    CHECK_FALSE(trigger.update(kInt(150), kInt(120)).has_value());
    CHECK_FALSE(trigger.update(kInt(-50), kInt(0)).has_value());

    // 离开圆圈后重新进入才构成边沿。
    CHECK_FALSE(trigger.update(kInt(300), kInt(0)).has_value());
    const auto fired = trigger.update(kInt(150), kInt(100));
    REQUIRE(fired.has_value());
    CHECK(*fired == 0);
    CHECK(trigger.gates()[*fired].portalId == 140);
}

TEST_CASE("TownPortalTrigger: outside to inside edge fires once and latches until exit")
{
    TownPortalTrigger trigger;
    trigger.resetGates({gate(140, 0, 0, 100)});

    trigger.initializeAt(kInt(500), kInt(0));
    CHECK_FALSE(trigger.update(kInt(500), kInt(0)).has_value());

    const auto fired = trigger.update(kInt(50), kInt(0));
    REQUIRE(fired.has_value());
    CHECK(*fired == 0);

    // 已触发的门保持锁存：仍在圈内继续更新不重复触发。
    CHECK_FALSE(trigger.update(kInt(60), kInt(0)).has_value());
    CHECK_FALSE(trigger.update(kInt(0), kInt(99)).has_value());

    // 恰好落在半径上视为圈内，不构成新的外→内边沿。
    CHECK_FALSE(trigger.update(kInt(0), kInt(100)).has_value());
    // 越过半径一个单位才算离开。
    CHECK_FALSE(trigger.update(kInt(0), kInt(101)).has_value());

    // 离开后锁存解除，再次进入可重新触发。
    const auto again = trigger.update(kInt(0), kInt(90));
    REQUIRE(again.has_value());
    CHECK(*again == 0);
}

TEST_CASE("TownPortalTrigger: at most one gate fires per frame and pending edges fire next frame")
{
    TownPortalTrigger trigger;
    trigger.resetGates(twoOverlappingGates());

    trigger.initializeAt(kInt(-500), kInt(-500));
    CHECK_FALSE(trigger.update(kInt(-500), kInt(-500)).has_value());

    // 同一帧两扇门都进入：只有门列表顺序的第一扇触发。
    const auto fired = trigger.update(kInt(0), kInt(0));
    REQUIRE(fired.has_value());
    CHECK(*fired == 0);
    CHECK(trigger.gates()[*fired].portalId == 140);

    // 第二扇门的边沿顺延到下一帧触发。
    const auto pending = trigger.update(kInt(0), kInt(0));
    REQUIRE(pending.has_value());
    CHECK(*pending == 1);
    CHECK(trigger.gates()[*pending].portalId == 172);
    CHECK_FALSE(trigger.update(kInt(0), kInt(0)).has_value());
}

TEST_CASE("TownPortalTrigger: gated tracking never fires and ungate inside does not re-trigger")
{
    TownPortalTrigger trigger;
    trigger.resetGates({gate(140, 0, 0, 100)});

    // 门禁期间进入：只跟踪不触发。
    trigger.initializeAt(kInt(500), kInt(0));
    trigger.setGated(true);
    CHECK_FALSE(trigger.update(kInt(500), kInt(0)).has_value());
    CHECK_FALSE(trigger.update(kInt(50), kInt(0)).has_value());

    // 解除门禁时仍在圈内：没有待触发边沿，必须先离开再进入。
    trigger.setGated(false);
    CHECK_FALSE(trigger.update(kInt(50), kInt(0)).has_value());
    CHECK_FALSE(trigger.update(kInt(20), kInt(10)).has_value());

    CHECK_FALSE(trigger.update(kInt(300), kInt(0)).has_value());
    const auto fired = trigger.update(kInt(0), kInt(0));
    REQUIRE(fired.has_value());
    CHECK(*fired == 0);
}

TEST_CASE("TownPortalTrigger: gating after a fire requires exit and re-entry to fire again")
{
    TownPortalTrigger trigger;
    trigger.resetGates({gate(140, 0, 0, 100)});

    trigger.initializeAt(kInt(500), kInt(0));
    REQUIRE(trigger.update(kInt(0), kInt(0)).has_value());

    // 触发后进入门禁：期间反复进出都不触发。
    trigger.setGated(true);
    CHECK_FALSE(trigger.update(kInt(0), kInt(0)).has_value());
    CHECK_FALSE(trigger.update(kInt(500), kInt(0)).has_value());
    CHECK_FALSE(trigger.update(kInt(30), kInt(0)).has_value());

    // 门禁中已回到圈内，解除门禁不触发；离开再进入才触发。
    trigger.setGated(false);
    CHECK_FALSE(trigger.update(kInt(30), kInt(0)).has_value());
    CHECK_FALSE(trigger.update(kInt(400), kInt(0)).has_value());
    const auto again = trigger.update(kInt(10), kInt(0));
    REQUIRE(again.has_value());
    CHECK(*again == 0);
}

TEST_CASE("TownPortalTrigger: reinitialize after correction never manufactures an edge")
{
    TownPortalTrigger trigger;
    trigger.resetGates(twoOverlappingGates());

    // 校正把角色瞬移进圈内：随后原地与圈内移动都不触发。
    trigger.initializeAt(kInt(-500), kInt(-500));
    trigger.reinitializeAfterCorrection(kInt(0), kInt(0));
    CHECK_FALSE(trigger.update(kInt(0), kInt(0)).has_value());
    CHECK_FALSE(trigger.update(kInt(30), kInt(30)).has_value());

    // 离开后重新进入可正常触发，且逐门锁存独立。
    CHECK_FALSE(trigger.update(kInt(-500), kInt(-500)).has_value());
    const auto fired = trigger.update(kInt(10), kInt(0));
    REQUIRE(fired.has_value());
    CHECK(*fired == 0);

    // 校正发生在已触发之后：圈内的门依旧不触发。
    trigger.reinitializeAfterCorrection(kInt(20), kInt(0));
    CHECK_FALSE(trigger.update(kInt(20), kInt(0)).has_value());
    CHECK_FALSE(trigger.update(kInt(600), kInt(0)).has_value());
    const auto again = trigger.update(kInt(5), kInt(5));
    REQUIRE(again.has_value());
    CHECK(*again == 0);
}

TEST_CASE("TownPortalTrigger: authored radii from 10 to 10000 drive the same circle rule")
{
    TownPortalTrigger trigger;
    trigger.resetGates({gate(150, 0, 0, 10), gate(173, 10000, 10000, 10000)});

    // 半径 10：边界在圈内，多一个单位即圈外。
    trigger.initializeAt(kInt(0), kInt(0));
    CHECK_FALSE(trigger.update(kInt(0), kInt(0)).has_value());
    CHECK_FALSE(trigger.update(kInt(11), kInt(0)).has_value());
    const auto small = trigger.update(kInt(0), kInt(10));
    REQUIRE(small.has_value());
    CHECK(*small == 0);
    CHECK(trigger.gates()[*small].portalId == 150);

    // 半径 10000：离圆心约九千九百单位仍在圈内，边沿照常触发。
    const auto large = trigger.update(kInt(1), kInt(10100));
    REQUIRE(large.has_value());
    CHECK(*large == 1);
    CHECK(trigger.gates()[*large].portalId == 173);
}

TEST_CASE("TownPortalTrigger: reset replaces gates and clears gating and latches")
{
    TownPortalTrigger trigger;
    trigger.resetGates({gate(140, 0, 0, 100)});
    trigger.setGated(true);
    trigger.initializeAt(kInt(0), kInt(0));

    // 整体重置清空门禁位：新门列表立即恢复触发能力。
    trigger.resetGates({gate(148, 500, 500, 50)});
    CHECK(trigger.gates().size() == 1);
    CHECK(trigger.gates().front().portalId == 148);
    trigger.initializeAt(kInt(0), kInt(0));
    const auto fired = trigger.update(kInt(500), kInt(500));
    REQUIRE(fired.has_value());
    CHECK(*fired == 0);
    CHECK(trigger.gates()[*fired].portalId == 148);

    // 空门列表安全：更新永不触发。
    trigger.resetGates({});
    CHECK(trigger.gates().empty());
    trigger.initializeAt(kInt(0), kInt(0));
    CHECK_FALSE(trigger.update(kInt(0), kInt(0)).has_value());
}
