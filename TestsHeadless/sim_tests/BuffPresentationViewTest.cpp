#include "doctest.h"

#include "../support/ContentVfs.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/World.h"
#include "mugen/sim/buff/BuffComponents.h"
#include "mugen/sim/view/WorldView.h"

#include <algorithm>

using namespace mugen;
using namespace mugen::sim;
using namespace mugen::sim::view;

TEST_CASE("Buff presentation view exposes serial and pending removal without mutating world")
{
    REQUIRE(test::ensureContentVfs());
    if (!conf::Config::instance().loaded())
        REQUIRE(conf::Config::instance().load("/mugen/config/config.bin"));

    World world;
    WorldSetup setup;
    setup.seed = 1;
    setup.mode = WorldMode::Town;
    setup.roomId = 41;
    REQUIRE(world.init(setup));

    const Entity entity = world.ecs().create();
    BuffListComponent list;
    list.instances.push_back(BuffInstance{.serial = 17, .id = 58});
    list.instances.push_back(BuffInstance{.serial = 29, .id = 59, .removing = true});
    world.ecs().add(entity, list);

    std::vector<BuffPresentationView> views;
    const uint64_t before = world.hash();
    collectBuffPresentation(world, entity, views);
    REQUIRE_EQ(views.size(), 2U);
    CHECK(world.hash() == before);

    const auto first = std::find_if(views.begin(), views.end(), [](const auto& view) { return view.serial == 17; });
    REQUIRE(first != views.end());
    CHECK(first->buffId == 58);
    CHECK_FALSE(first->removing);

    const auto second = std::find_if(views.begin(), views.end(), [](const auto& view) { return view.serial == 29; });
    REQUIRE(second != views.end());
    CHECK(second->buffId == 59);
    CHECK(second->removing);
}
