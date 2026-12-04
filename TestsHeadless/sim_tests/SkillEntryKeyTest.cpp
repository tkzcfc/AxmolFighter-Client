#include "doctest.h"
#include "BuffTestSupport.h"
#include "../support/ScopedConfigOverride.h"
#include "mugen/sim/World.h"
#include "mugen/sim/replay/Replay.h"
#include "mugen/sim/skill/SkillEntryKey.h"

using namespace mugen;
using namespace mugen::sim;

TEST_CASE("SkillEntryKey maps input meanings without slot strings")
{
    buff_test::loadAssets();
    CHECK(inputEntryKey(InputKey::Attack) == basicActionKey(conf::EnumBasicAction::Attack));
    CHECK(inputEntryKey(InputKey::Jump) == basicActionKey(conf::EnumBasicAction::Sprint));
    CHECK(inputEntryKey(InputKey::Dodge) == basicActionKey(conf::EnumBasicAction::Dodge));
    CHECK(inputEntryKey(InputKey::Crazy) == basicActionKey(conf::EnumBasicAction::Crazy));
    const auto& slots = conf::Config::instance().table<conf::HotbarSlotConfig>();
    for (size_t index = 0; index < slots.size(); ++index)
        CHECK(inputEntryKey(hotbarKey(index)) == hotbarEntryKey(slots[index].id));
    CHECK_FALSE(inputEntryKey(InputKey::None));
    CHECK_FALSE(inputEntryKey(InputKey::Skill));
    CHECK_FALSE(inputEntryKey(InputKey::Awaken));
    CHECK_FALSE(inputEntryKey(InputKey::Attack | InputKey::Jump));

    REQUIRE_FALSE(slots.empty());
    test::ScopedConfigOverride slotOverride(slots.front());
    slotOverride.value().id = static_cast<conf::HotbarSlotId>(73);
    CHECK(inputEntryKey(InputKey::Hotbar1) == hotbarEntryKey(slotOverride.value().id));
    CHECK(inputEntryKey(InputKey::Hotbar1) == hotbarEntryKeyAtIndex(0));
}

TEST_CASE("SkillEntryKey names distinguish sources and monster special meanings")
{
    CHECK(skillEntryName(basicActionKey(conf::EnumBasicAction::Attack)) == "basic:attack");
    CHECK(skillEntryName(basicActionKey(conf::EnumBasicAction::Sprint)) == "basic:sprint");
    CHECK(skillEntryName(basicActionKey(conf::EnumBasicAction::Dodge)) == "basic:dodge");
    CHECK(skillEntryName(basicActionKey(conf::EnumBasicAction::Crazy)) == "basic:crazy");
    CHECK(skillEntryName({SkillEntryKind::Hotbar, 9}) == "hotbar:9");
    CHECK(skillEntryName({SkillEntryKind::Command, 11012}) == "command:11012");
    CHECK(skillEntryName({SkillEntryKind::Monster, 0}) == "monster:0");
    CHECK(skillEntryName(monsterSpecialKey(EnumMonsterSpecialSkill::Wake)) == "monster:wake");
    CHECK(skillEntryName(monsterSpecialKey(EnumMonsterSpecialSkill::Backup)) == "monster:backup");
    CHECK(skillEntryName(monsterSpecialKey(EnumMonsterSpecialSkill::Idle)) == "monster:idle");
    CHECK(SkillEntryKey{SkillEntryKind::Command, 1} != SkillEntryKey{SkillEntryKind::Hotbar, 1});
}

TEST_CASE("SkillEntryKey snapshot v22 preserves every entry category and cast identity")
{
    CHECK(kWorldSnapshotVersion == 22);
    World world;
    const Entity entity = world.ecs().create();
    SkillBookComponent book;
    book.entries = {basicActionKey(conf::EnumBasicAction::Attack), {SkillEntryKind::Hotbar, 12},
                    {SkillEntryKind::Command, 11012}, {SkillEntryKind::Monster, 0},
                    monsterSpecialKey(EnumMonsterSpecialSkill::Wake), monsterSpecialKey(EnumMonsterSpecialSkill::Backup),
                     monsterSpecialKey(EnumMonsterSpecialSkill::Idle)};
    SkillMod modifier;
    modifier.target = {SkillEntryKind::Command, 0};
    modifier.value = Fixed::fromInt(1);
    book.mods.push_back(modifier);
    world.ecs().add(entity, book);
    CastEvent cast;
    cast.entity = entity;
    cast.slot = book.entries[2];
    world.ecs().singleton<EventQueue<CastEvent>>().push(cast);
    ByteBuffer buffer;
    world.serialize(buffer);
    buffer.resetPosition();
    World restored;
    REQUIRE(restored.deserialize(buffer));
    CHECK(restored.ecs().get<SkillBookComponent>(entity).entries == book.entries);
    CHECK(restored.ecs().get<SkillBookComponent>(entity).mods.front().target == modifier.target);
    CHECK(restored.ecs().singleton<EventQueue<CastEvent>>().items.front().slot == cast.slot);
    CHECK(restored.hash() == world.hash());
    restored.ecs().get<SkillBookComponent>(entity).entries[2].value = 11013;
    CHECK(restored.hash() != world.hash());
}

TEST_CASE("SkillEntryKey replay v15 roundtrips the world hash")
{
    CHECK(kReplayVersion == 15);
    Replay replay;
    replay.configSchemaHash = 37;
    replay.finalWorldHash = 1234;
    ByteBuffer buffer;
    replay.serialize(buffer);
    buffer.resetPosition();
    Replay restored;
    std::string error;
    REQUIRE(restored.deserialize(buffer, replay.configSchemaHash, error));
    CHECK(restored.finalWorldHash == replay.finalWorldHash);
}
