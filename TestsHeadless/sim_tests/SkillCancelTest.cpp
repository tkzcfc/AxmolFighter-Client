#include "InputTestSupport.h"
#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/sim/skill/LoadoutRules.h"
#include "mugen/sim/World.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/skill/SkillRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/avatar/data/AvatarAssetCache.h"

#include <algorithm>
#include <map>
#include <string>
#include <vector>

using namespace mugen;
using namespace mugen::sim;

namespace
{
void loadAssets()
{
    REQUIRE(test::ensureContentVfs());
    auto& config = conf::Config::instance();
    if (!config.loaded())
        REQUIRE(config.load("/mugen/config/config.bin"));
    auto& avatar = *AvatarAssetCache::getInstance();
    if (!avatar.isLoaded())
        REQUIRE(avatar.load("/mugen/config/avatar.bin"));
}

World makeWorld(CharacterClass occupation = CharacterClass::kSwordman)
{
    loadAssets();
    World world;
    WorldSetup setup;
    setup.seed   = 31;
    setup.mode   = WorldMode::Battle;
    setup.roomId = 2071501;
    const auto* room = conf::Config::instance().find<conf::RoomConfig>(2071501);
    REQUIRE(room != nullptr);
    setup.mapKey = room->mapKey;
    PlayerSetup player = mugen::loadout::defaultSetup(*character_class::defaultRoleId(occupation));
    player.level  = 1;
    player.camp   = 2;
    player.slot   = 0;
    player.isAi   = false;
    setup.players.push_back(player);
    setup.stageId   = 0;
    setup.copyId    = 0;
    setup.aiEnabled = false;
    REQUIRE_FALSE(bootstrapBattle(world, setup).empty());
    return world;
}

Entity roleByConfig(World& world, int32_t configId)
{
    Entity found;
    world.ecs().each<IdentityComponent>([&](Entity entity, const IdentityComponent& identity) {
        if (identity.configId == configId)
            found = entity;
    });
    return found;
}

// pressType 1 = 点按该键；其他值（旧抬起事件，sim 不处理）= 不带玩家输入的空帧。
FrameInput cmdInput(uint64_t frame, InputKey key, uint32_t pressType)
{
    if (pressType != 1)
    {
        FrameInput input;
        input.frame = frame;
        return input;
    }
    return inputtest::frameWith(frame, inputtest::tapInput(0, key));
}

FrameInput runInput(uint64_t frame)
{
    return inputtest::frameWith(frame, inputtest::dirInput(0, InputDirection::Left));
}
}  // namespace

TEST_CASE("skill keySlot maps input keys to the legacy pool slots")
{
    // 与旧事件码 ATKA..ATKO 的槽位字母一致：A、B、C、D、E、F、G..O；Jump 走冲刺槽 Y。
    CHECK(skill::rules::keySlot(InputKey::Attack) == "A");
    CHECK(skill::rules::keySlot(InputKey::Hotbar1) == "B");
    CHECK(skill::rules::keySlot(InputKey::Hotbar2) == "C");
    CHECK(skill::rules::keySlot(InputKey::Hotbar3) == "D");
    CHECK(skill::rules::keySlot(InputKey::Crazy) == "E");
    CHECK(skill::rules::keySlot(InputKey::Dodge) == "F");
    CHECK(skill::rules::keySlot(InputKey::Hotbar4) == "G");
    CHECK(skill::rules::keySlot(InputKey::Hotbar6) == "I");
    CHECK(skill::rules::keySlot(InputKey::Hotbar12) == "O");
    CHECK(skill::rules::keySlot(InputKey::Jump) == "Y");
    CHECK(skill::rules::keySlot(InputKey::Skill).empty());
    CHECK(skill::rules::keySlot(InputKey::Awaken).empty());
}

TEST_CASE("skill book from default swordman loadout keeps the legacy slot order")
{
    World world       = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    const auto& book  = world.ecs().get<SkillBookComponent>(hero);
    const std::vector<std::string> expected = {"A", "Y", "F", "E", "B", "C", "D", "G", "H", "I", "J", "M"};
    CHECK(book.slots == expected);
    for (const auto& skill : book.skills)
        CHECK(skill.configId > 0);
    REQUIRE(book.hotbar.size() == 12);
    CHECK(book.slots[static_cast<size_t>(book.hotbar[0])] == "B");
    CHECK(book.slots[static_cast<size_t>(book.hotbar[6])] == "J");
    CHECK(book.slots[static_cast<size_t>(book.hotbar[9])] == "M");
    CHECK(book.hotbar[7] == kNoSkill);
}

TEST_CASE("skill dealButton caches a different-slot next skill during sprint")
{
    World world      = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    for (uint64_t frame = 1; frame <= 30; ++frame)
        world.tick(runInput(frame));
    world.tick(cmdInput(31, InputKey::Attack, 1));
    world.tick(cmdInput(32, InputKey::Attack, 2));
    const auto& book = world.ecs().get<SkillBookComponent>(hero);
    const auto& cast = world.ecs().get<SkillCastComponent>(hero);
    REQUIRE(cast.skill != kNoSkill);
    CHECK(book.slots[static_cast<size_t>(book.skills[static_cast<size_t>(cast.skill)].slot)] == "Y");

    world.tick(cmdInput(33, InputKey::Attack, 1));
    const auto& after = world.ecs().get<SkillCastComponent>(hero);
    CHECK(after.nextSkill != kNoSkill);
    const auto& next = book.skills[static_cast<size_t>(after.nextSkill)];
    CHECK(book.slots[static_cast<size_t>(next.slot)] == "A");
}

TEST_CASE("skill slot resolution advances to the next link when charges run out")
{
    World world      = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    auto& book        = world.ecs().get<SkillBookComponent>(hero);
    REQUIRE_FALSE(book.slots.empty());
    REQUIRE_FALSE(book.skills.empty());

    const int32_t slotIndex = book.skills.front().slot;
    const std::string slot  = book.slots[static_cast<size_t>(slotIndex)];
    SkillRuntime extra      = book.skills.front();
    extra.link            = 2;
    extra.step            = 1;
    extra.stepCount       = 1;
    extra.mode            = 1;
    extra.configId        = 424242;
    extra.finally         = true;
    book.skills.front().finally   = false;
    book.skills.front().stepCount = 1;
    book.skills.front().releaseMax   = 1;
    book.skills.front().releaseCount = 0;
    book.skills.push_back(extra);

    auto& cast   = world.ecs().get<SkillCastComponent>(hero);
    cast.skill = 0;
    CHECK(skill::rules::resolveCastSkill(world, hero, slot) == static_cast<int32_t>(book.skills.size() - 1));
}

TEST_CASE("skill sprint cancel reaches A combo head")
{
    World world      = makeWorld();
    const Entity hero = roleByConfig(world, 101);
    bool sawAHead     = false;
    int32_t sawY      = 0;
    for (uint64_t frame = 1; frame <= 30; ++frame)
        world.tick(runInput(frame));
    world.tick(cmdInput(31, InputKey::Attack, 1));
    world.tick(cmdInput(32, InputKey::Attack, 2));
    for (uint64_t frame = 33; frame <= 80; ++frame)
    {
        if (frame == 40 || frame == 45 || frame == 50 || frame == 55)
            world.tick(cmdInput(frame, InputKey::Attack, 1));
        else if (frame == 41 || frame == 46 || frame == 51 || frame == 56)
            world.tick(cmdInput(frame, InputKey::Attack, 2));
        else
            world.tick(FrameInput{frame, {}, {}, {}});
        const auto& cast = world.ecs().get<SkillCastComponent>(hero);
        if (cast.skill == kNoSkill)
            continue;
        const auto& book = world.ecs().get<SkillBookComponent>(hero);
        const auto& skill = book.skills[static_cast<size_t>(cast.skill)];
        const auto& slot  = book.slots[static_cast<size_t>(skill.slot)];
        if (slot == "Y")
            sawY = skill.configId;
        if (slot == "A" && skill.configId == 920000)
            sawAHead = true;
    }
    CHECK(sawY == 920090);
    CHECK(sawAHead);
}
