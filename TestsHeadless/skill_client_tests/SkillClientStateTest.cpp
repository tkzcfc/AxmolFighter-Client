#include "doctest.h"
#include "../support/SkillClientConfig.h"
#include "AppContext.h"
#include "model/GameSessionModel.h"
#include "mugen/conf/ReflectedConfig.h"
#include "ui/progress/FeatureProgressSync.h"
#include "ui/party/PartyWire.h"
#include "ui/widgets/skill/SkillLocalState.h"

#include <memory>

int main(int argc, char** argv)
{
    return doctest::Context(argc, argv).run();
}

namespace
{
PB::Types::CharacterInfo makeCharacter(int64_t id, int32_t profession = 11)
{
    if (!mugen::conf::Config::instance().loaded())
        REQUIRE(mugen::test::loadSkillClientConfig());
    PB::Types::CharacterInfo character;
    character.set_character_id(id);
    character.set_name(id == 2001 ? "returning member" : "second member");
    character.set_gender(1);
    character.set_class_id(1);
    character.set_profession_id(profession);
    character.set_level(100);
    character.add_armaments()->set_config_id(1);
    character.add_pets()->set_config_id(1);
    gameui::skill_local::Inventory inv;
    std::string error;
    REQUIRE(gameui::skill_local::seedProfession(inv, profession, error));
    for (const auto& slot : gameui::skill_local::snapshotSlots(inv))
    {
        auto* entry = character.add_skill_slots();
        entry->set_slot(slot.slot);
        entry->set_leaf_id(slot.leafId);
    }
    return character;
}

class Fixture
{
public:
    Fixture()
    {
        net::NetAgent::pending.clear();
        net::NetAgent::unavailable = false;
        net::NetAgent::synchronousFailure = false;
        AppContext::bind(&context);
        context.set(&session, &sync, &skills);
        login();
        select(makeCharacter(2001));
        REQUIRE(net::NetAgent::pending.empty());
    }
    ~Fixture()
    {
        net::NetAgent::pending.clear();
        net::NetAgent::unavailable = false;
        net::NetAgent::synchronousFailure = false;
    }
    void login()
    {
        PB::Game::LoginResp login;
        login.set_player_id(1001);
        login.mutable_account_info()->set_player_id(1001);
        login.mutable_account_info()->set_account("skill-test");
        login.mutable_server_config()->set_max_character_count(3);
        REQUIRE(session.setFromLoginResp(login, "skill-test"));
        PB::Game::FetchCharacterListResp list;
        *list.add_characters() = makeCharacter(2001);
        *list.add_characters() = makeCharacter(2002);
        REQUIRE(session.setCharacterListFromResp(list));
    }
    void select(const PB::Game::SelectCharacterResp& response, int64_t expectedId)
    {
        REQUIRE(session.setSelectedFromSelectResp(response, expectedId));
        sync.hydrateFromCharacter(response.character());
    }
    void select(const PB::Types::CharacterInfo& character)
    {
        PB::Game::SelectCharacterResp response;
        *response.mutable_character() = character;
        response.mutable_inventory();
        select(response, character.character_id());
    }
    int32_t upgradeable() const
    {
        for (const auto& leaf : skills.allLeaves())
            if (skills.upgradeState(leaf.leafId).canUpgrade)
                return leaf.leafId;
        FAIL("No upgradeable leaf found");
        return 0;
    }
    PB::Game::SkillUpgradeResp success(int32_t leafId, int32_t level = 2) const
    {
        PB::Game::SkillUpgradeResp response;
        response.set_character_id(session.selectedCharacter.characterID);
        response.set_profession_id(skills.professionId());
        response.set_leaf_id(leafId);
        response.set_level(level);
        return response;
    }

    AppContext context;
    game::model::GameSessionModel session;
    gameui::SkillLocalState skills;
    gameui::FeatureProgressSync sync;
};

std::vector<game::model::SkillSlotModel> slotsFromRequest(const net::NetAgent::Pending& request)
{
    CHECK(request.messageId == PB::Game::SkillSlotsSyncReq::Id);
    PB::Game::SkillSlotsSyncReq payload;
    REQUIRE(payload.ParseFromString(request.payload));
    std::vector<game::model::SkillSlotModel> result;
    for (const auto& slot : payload.slots())
        result.push_back({slot.slot(), slot.leaf_id()});
    return result;
}

void checkSlotsEqual(const std::vector<game::model::SkillSlotModel>& actual,
                     const std::vector<game::model::SkillSlotModel>& expected)
{
    REQUIRE(actual.size() == expected.size());
    for (size_t i = 0; i < actual.size(); ++i)
    {
        CHECK(actual[i].slot == expected[i].slot);
        CHECK(actual[i].leafId == expected[i].leafId);
    }
}
}

TEST_CASE("Feature hydration refreshes skill state and schedules missing seeds once per selection")
{
    Fixture f;
    const auto leafId = f.upgradeable();
    auto character = makeCharacter(2001);
    character.clear_armaments();
    character.clear_skill_slots();
    character.clear_pets();
    PB::Game::SelectCharacterResp response;
    *response.mutable_character() = character;
    response.mutable_inventory();
    REQUIRE(f.session.setSelectedFromSelectResp(response, 2001));
    REQUIRE(net::NetAgent::pending.empty());
    f.sync.hydrateFromCharacter(character);
    REQUIRE(net::NetAgent::pending.size() == 3);
    CHECK(net::NetAgent::take().messageId == PB::Game::ArmamentSyncReq::Id);
    const auto seed = net::NetAgent::take();
    CHECK_FALSE(slotsFromRequest(seed).empty());
    CHECK(net::NetAgent::take().messageId == PB::Game::PetSyncReq::Id);

    auto* level = character.add_skill_levels();
    level->set_leaf_id(leafId);
    level->set_level(5);
    f.sync.hydrateFromCharacter(character);
    REQUIRE(f.skills.findLeaf(leafId));
    CHECK(f.skills.findLeaf(leafId)->level == 5);
    net::NetAgent::respond(seed, PB::Game::SkillSlotsSyncResp{});
    CHECK(f.session.selectedCharacter.skillSlots.empty());
    CHECK(net::NetAgent::pending.empty());

    character = makeCharacter(2001);
    character.clear_pets();
    f.select(character);
    f.sync.hydrateFromCharacter(character);
    REQUIRE(net::NetAgent::pending.size() == 1);
    CHECK(net::NetAgent::take().messageId == PB::Game::PetSyncReq::Id);
}

TEST_CASE("Feature reset discards queued work and stale confirmations after identical login and selection")
{
    int cancelled = 0;
    Fixture f;
    auto character = makeCharacter(2001);
    character.clear_skill_slots();
    f.select(character);
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto oldSeed = net::NetAgent::take();
    f.sync.syncSkillSlots();
    f.sync.syncArtifactSlots({}, {});
    f.sync.syncArtifactSlots({}, [&cancelled](bool ok, std::string_view) { CHECK_FALSE(ok); ++cancelled; });
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto oldArtifact = net::NetAgent::take();
    REQUIRE(f.sync.pendingArtifactSlots().has_value());
    f.sync.resetSession();
    CHECK(cancelled == 1);
    CHECK_FALSE(f.sync.pendingArtifactSlots().has_value());
    f.login();
    f.select(character);
    CHECK(cancelled == 1);
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto currentSeed = net::NetAgent::take();
    const auto expected = slotsFromRequest(currentSeed);
    REQUIRE_FALSE(expected.empty());
    PB::Game::ArtifactSlotSyncResp artifact;
    artifact.set_character_id(2001);
    net::NetAgent::respond(oldArtifact, artifact);
    net::NetAgent::respond(oldSeed, PB::Game::SkillSlotsSyncResp{});
    CHECK(cancelled == 1);
    CHECK(f.skills.slotSaveState().pending);
    CHECK(f.session.selectedCharacter.skillSlots.empty());
    CHECK(net::NetAgent::pending.empty());
    net::NetAgent::respond(currentSeed, PB::Game::SkillSlotsSyncResp{});
    CHECK(f.skills.slotSaveState().saved);
    checkSlotsEqual(f.session.selectedCharacter.skillSlots, expected);
    CHECK(net::NetAgent::pending.empty());
}

TEST_CASE("Feature reset inside an artifact completion cancels the extracted follow-up")
{
    int cancelled = 0;
    Fixture f;
    f.sync.syncArtifactSlots({}, [&f, &cancelled](bool ok, std::string_view) {
        REQUIRE(ok);
        f.sync.resetSession();
        CHECK(cancelled == 0);
        f.login();
        f.select(makeCharacter(2001));
        CHECK(cancelled == 0);
    });
    f.sync.syncArtifactSlots({}, [&cancelled](bool ok, std::string_view) { CHECK_FALSE(ok); ++cancelled; });
    REQUIRE(net::NetAgent::pending.size() == 1);
    PB::Game::ArtifactSlotSyncResp artifact;
    artifact.set_character_id(2001);
    net::NetAgent::respond(net::NetAgent::take(), artifact);
    CHECK(cancelled == 1);
    CHECK_FALSE(f.sync.pendingArtifactSlots().has_value());
    CHECK(net::NetAgent::pending.empty());
    f.sync.resetSession();
    CHECK(cancelled == 1);
}

TEST_CASE("Skill client maps protobuf levels and preserves them on confirmed profession change")
{
    Fixture f;
    const int32_t leafId = f.upgradeable();
    auto character = makeCharacter(2001);
    auto* level = character.add_skill_levels();
    level->set_leaf_id(leafId);
    level->set_level(7);
    f.select(character);
    CHECK(f.session.selectedCharacter.skillLevels.at(leafId) == 7);
    CHECK(f.session.characters.front().skillLevels.at(leafId) == 7);
    CHECK(f.skills.findLeaf(leafId)->level == 7);
    gameui::skill_local::Inventory target;
    std::string error;
    REQUIRE(gameui::skill_local::seedProfession(target, 1, error));
    REQUIRE(f.skills.commitConfirmedProfession(1, gameui::skill_local::snapshotSlots(target), error));
    CHECK(f.session.selectedCharacter.skillLevels.at(leafId) == 7);
    REQUIRE(gameui::skill_local::seedProfession(target, 11, error));
    REQUIRE(f.skills.commitConfirmedProfession(11, gameui::skill_local::snapshotSlots(target), error));
    CHECK(f.skills.findLeaf(leafId)->level == 7);
    f.select(makeCharacter(2002));
    CHECK(f.session.selectedCharacter.skillLevels.empty());
    CHECK(f.skills.findLeaf(leafId)->level == 1);
}

namespace
{
PB::Game::SelectCharacterResp selectWithRetainedParty()
{
    PB::Game::SelectCharacterResp response;
    *response.mutable_character() = makeCharacter(2001);
    response.mutable_inventory();
    auto* party = response.mutable_party();
    party->set_party_id(42);
    party->set_revision(8);
    party->set_name("retained party");
    party->set_leader_player_id(1002);
    for (int slot = 0; slot < 2; ++slot)
    {
        auto* member = party->add_members();
        member->set_player_id(1001 + slot);
        member->set_name(slot == 0 ? "returning member" : "online leader");
        member->set_class_id(1);
        member->set_level(slot == 0 ? response.character().level() : 60);
        member->set_slot(slot);
        member->set_online(true);
    }
    return response;
}
}

TEST_CASE("SelectCharacter party restores retained offline member online under the new identity")
{
    Fixture f;
    const auto oldIdentity = f.session.party.begin(gameui::PartyPlayerId{1001}, 1999);
    auto response = selectWithRetainedParty();
    auto offline = response.party();
    offline.set_revision(7);
    offline.mutable_members(0)->set_online(false);
    auto previous = gameui::partyStateFromInfo(offline);
    REQUIRE(previous);
    gameui::PartyStateError error;
    REQUIRE(f.session.party.receiveState(oldIdentity, *previous, error));

    // Serialize through the generated accessor path; no early state push is delivered.
    PB::Game::SelectCharacterResp decoded;
    REQUIRE(decoded.ParseFromString(response.SerializeAsString()));
    f.select(decoded, 2001);
    const auto identity = f.session.party.identity();
    CHECK(identity.generation != oldIdentity.generation);
    CHECK(identity.playerId == gameui::PartyPlayerId{1001});
    CHECK(identity.characterId == 2001);
    CHECK(f.session.party.matches(identity));
    CHECK_FALSE(f.session.party.matches(oldIdentity));
    const auto& state = f.session.party.state();
    CHECK(state.partyId == gameui::PartyId{42});
    CHECK(state.revision == 8);
    CHECK(state.leaderPlayerId == gameui::PartyPlayerId{1002});
    REQUIRE(state.members.size() == 2);
    CHECK(state.members[0].playerId == gameui::PartyPlayerId{1001});
    CHECK(state.members[0].online);
    CHECK(state.members[1].online);
    CHECK(f.session.selectedCharacterID == 2001);
    CHECK(net::NetAgent::pending.empty());
    CHECK_FALSE(f.session.party.receiveState(oldIdentity, *previous, error));
    CHECK_FALSE(f.session.party.receiveState(identity, *previous, error));
    CHECK(error == gameui::PartyStateError::StaleRevision);
    CHECK(f.session.party.state().revision == 8);
}

TEST_CASE("SelectCharacter rejects wrong membership and malformed snapshots without replacing the party")
{
    Fixture f;
    f.select(selectWithRetainedParty(), 2001);
    const auto oldIdentity = f.session.party.identity();
    auto response = selectWithRetainedParty();
    response.mutable_party()->set_revision(9);
    SUBCASE("wrong local member") { response.mutable_party()->mutable_members(0)->set_player_id(9999); }
    SUBCASE("missing revision") { response.mutable_party()->set_revision(0); }
    SUBCASE("duplicate slots") { response.mutable_party()->mutable_members(1)->set_slot(0); }
    SUBCASE("missing leader") { response.mutable_party()->set_leader_player_id(9999); }
    SUBCASE("empty name") { response.mutable_party()->clear_name(); }
    CHECK_FALSE(f.session.setSelectedFromSelectResp(response, 2001));
    CHECK(f.session.party.matches(oldIdentity));
    CHECK(f.session.party.identity().playerId == gameui::PartyPlayerId{1001});
    CHECK(f.session.party.identity().characterId == 2001);
    CHECK(gameui::partyActive(f.session.party.state()));
    CHECK(f.session.party.state().partyId == gameui::PartyId{42});
    CHECK(f.session.party.state().revision == 8);
    CHECK(f.session.selectedCharacterID == 2001);
    CHECK(net::NetAgent::pending.empty());
}

TEST_CASE("SelectCharacter without party still begins a fresh solo identity")
{
    Fixture f;
    f.select(selectWithRetainedParty(), 2001);
    REQUIRE(gameui::partyActive(f.session.party.state()));
    const auto oldIdentity = f.session.party.identity();
    PB::Game::SelectCharacterResp response;
    *response.mutable_character() = makeCharacter(2002);
    response.mutable_inventory();
    REQUIRE_FALSE(response.has_party());
    f.select(response, 2002);
    CHECK_FALSE(f.session.party.matches(oldIdentity));
    CHECK(f.session.party.identity().playerId == gameui::PartyPlayerId{1001});
    CHECK(f.session.party.identity().characterId == 2002);
    CHECK_FALSE(gameui::partyActive(f.session.party.state()));
    CHECK(f.session.party.state().partyId == gameui::PartyId{});
    CHECK(f.session.selectedCharacterID == 2002);
    CHECK(net::NetAgent::pending.empty());
}

TEST_CASE("Skill client ensure current profession preserves hydrated levels empty slots and pending upgrade")
{
    Fixture f;
    auto character = makeCharacter(2001);
    for (const auto& leaf : f.skills.allLeaves())
    {
        auto* saved = character.add_skill_levels();
        saved->set_leaf_id(leaf.leafId);
        saved->set_level(3);
    }
    for (auto& slot : *character.mutable_skill_slots())
        slot.set_leaf_id(0);
    f.select(character);
    const auto levels = f.session.selectedCharacter.skillLevels;
    const auto revision = f.skills.slotSaveState().revision;
    for (int i = 0; i < 2; ++i)
        f.skills.ensureUnlockedForProfession(f.session.selectedCharacter.professionId);
    for (const auto& leaf : f.skills.allLeaves())
    {
        const auto* found = f.skills.findLeaf(leaf.leafId);
        REQUIRE(found != nullptr);
        CHECK(found->level == 3);
        CHECK(found->equippable == leaf.equippable);
    }
    CHECK(f.skills.slotToLeaf().empty());
    CHECK(f.skills.slotSaveState().revision == revision);
    CHECK(f.session.selectedCharacter.skillLevels == levels);
    CHECK(net::NetAgent::pending.empty());

    const auto leafId = f.upgradeable();
    int calls = 0;
    f.skills.upgradeLeaf(leafId, [&](bool ok, const std::string&) { ++calls; CHECK(ok); });
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto request = net::NetAgent::take();
    f.skills.ensureUnlockedForProfession(f.session.selectedCharacter.professionId);
    CHECK(calls == 0);
    CHECK(f.skills.upgradeState(leafId).pending);
    CHECK(f.skills.findLeaf(leafId)->level == 3);
    net::NetAgent::respond(request, f.success(leafId, 4));
    CHECK(calls == 1);
    CHECK(f.skills.findLeaf(leafId)->level == 4);

    gameui::SkillLocalState fresh;
    fresh.ensureUnlockedForProfession(f.session.selectedCharacter.professionId);
    CHECK(fresh.findLeaf(leafId)->level == 4);
    for (const auto& [id, level] : levels)
        if (id != leafId)
            CHECK(fresh.findLeaf(id)->level == level);
}

TEST_CASE("Skill client waits for server saves cache once and blocks repeated upgrade clicks")
{
    Fixture f;
    const int32_t leafId = f.upgradeable();
    int calls = 0;
    bool succeeded = false;
    f.skills.upgradeLeaf(leafId, [&](bool ok, const std::string&) { ++calls; succeeded = ok; });
    REQUIRE(net::NetAgent::pending.size() == 1);
    auto request = net::NetAgent::take();
    CHECK(request.messageId == 1510);
    PB::Game::SkillUpgradeReq payload;
    REQUIRE(payload.ParseFromString(request.payload));
    CHECK(payload.leaf_id() == leafId);
    CHECK(payload.profession_id() == 11);
    CHECK(payload.expected_level() == 1);
    CHECK(f.skills.findLeaf(leafId)->level == 1);
    CHECK(f.session.selectedCharacter.skillLevels.empty());
    CHECK(f.skills.upgradeState(leafId).pending);
    CHECK_FALSE(f.skills.upgradeState(leafId).canUpgrade);
    int rejected = 0;
    f.skills.upgradeLeaf(leafId, [&](bool ok, const std::string& reason) {
        ++rejected;
        CHECK_FALSE(ok);
        CHECK_FALSE(reason.empty());
    });
    CHECK(rejected == 1);
    CHECK(net::NetAgent::pending.empty());
    const auto response = f.success(leafId);
    net::NetAgent::respond(request, response);
    net::NetAgent::respond(request, response);
    CHECK(calls == 1);
    CHECK(succeeded);
    CHECK_FALSE(f.skills.upgradeState(leafId).pending);
    CHECK(f.skills.findLeaf(leafId)->level == 2);
    CHECK(f.session.selectedCharacter.skillLevels.at(leafId) == 2);
    CHECK(f.session.characters.front().skillLevels.at(leafId) == 2);
}

TEST_CASE("Skill client upgrade checks current role level without mutating on query")
{
    Fixture f;
    const int32_t leafId = f.upgradeable();
    const auto available = f.skills.upgradeState(leafId);
    REQUIRE(available.requiredRoleLevel > 0);
    f.session.selectedCharacter.level = available.requiredRoleLevel - 1;
    CHECK_FALSE(f.skills.upgradeState(leafId).canUpgrade);
    int calls = 0;
    f.skills.upgradeLeaf(leafId, [&](bool ok, const std::string&) { ++calls; CHECK_FALSE(ok); });
    CHECK(calls == 1);
    CHECK(net::NetAgent::pending.empty());
    CHECK(f.skills.findLeaf(leafId)->level == 1);
    f.session.selectedCharacter.level = available.requiredRoleLevel;
    CHECK(f.skills.upgradeState(leafId).canUpgrade);
}

TEST_CASE("Skill client upgrade rejects mismatch failure timeout and unavailable transport exactly once")
{
    Fixture f;
    const int32_t leafId = f.upgradeable();
    int calls = 0;
    bool succeeded = true;
    auto done = [&](bool ok, const std::string& reason) {
        ++calls;
        succeeded = ok;
        CHECK_FALSE(reason.empty());
    };
    auto response = f.success(leafId);
    bool timeout = false;
    SUBCASE("missing NetClient") { net::NetAgent::unavailable = true; }
    SUBCASE("synchronous serialize failure") { net::NetAgent::synchronousFailure = true; }
    SUBCASE("server rejects") { response.set_code(1); }
    SUBCASE("different character") { response.set_character_id(2002); }
    SUBCASE("different profession") { response.set_profession_id(1); }
    SUBCASE("different leaf") { response.set_leaf_id(999999); }
    SUBCASE("invalid increment") { response.set_level(3); }
    SUBCASE("timeout") { timeout = true; }
    f.skills.upgradeLeaf(leafId, done);
    if (!net::NetAgent::unavailable && !net::NetAgent::synchronousFailure)
    {
        REQUIRE(net::NetAgent::pending.size() == 1);
        const auto request = net::NetAgent::take();
        if (timeout)
            request.deliver(nullptr, "request timed out");
        else
            net::NetAgent::respond(request, response);
    }
    CHECK(calls == 1);
    CHECK_FALSE(succeeded);
    CHECK_FALSE(f.skills.upgradeState(leafId).pending);
    CHECK(f.skills.findLeaf(leafId)->level == 1);
    CHECK(f.session.selectedCharacter.skillLevels.empty());
}

TEST_CASE("Skill client ignores old character and profession confirmations even after switching back")
{
    Fixture f;
    const int32_t leafId = f.upgradeable();
    const auto response = f.success(leafId);
    int calls = 0;
    f.skills.upgradeLeaf(leafId, [&](bool ok, const std::string&) { ++calls; CHECK_FALSE(ok); });
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto old = net::NetAgent::take();
    SUBCASE("different character") { f.select(makeCharacter(2002)); }
    SUBCASE("same character reselected") { f.select(makeCharacter(2001)); }
    SUBCASE("profession changes away and back")
    {
        std::string error;
        for (const int profession : {1, 11})
        {
            gameui::skill_local::Inventory next;
            REQUIRE(gameui::skill_local::seedProfession(next, profession, error));
            REQUIRE(f.skills.commitConfirmedProfession(profession, gameui::skill_local::snapshotSlots(next), error));
        }
    }
    CHECK(calls == 1);
    net::NetAgent::respond(old, response);
    CHECK(calls == 1);
    CHECK(f.skills.findLeaf(leafId)->level == 1);
    CHECK(f.session.selectedCharacter.skillLevels.empty());
}

TEST_CASE("Skill client completes pending upgrade when state is destroyed")
{
    Fixture f;
    int calls = 0;
    auto state = std::make_unique<gameui::SkillLocalState>();
    f.context.set(&f.session, &f.sync, state.get());
    state->loadFromServer(makeCharacter(2001));
    const auto leaves = state->allLeaves();
    int32_t leafId = 0;
    for (const auto& leaf : leaves)
        if (state->upgradeState(leaf.leafId).canUpgrade)
            leafId = leaf.leafId;
    REQUIRE(leafId != 0);
    state->upgradeLeaf(leafId, [&](bool ok, const std::string&) { ++calls; CHECK_FALSE(ok); });
    state.reset();
    CHECK(calls == 1);
    // AppContext 销毁时传输回调也会被取消；这里显式丢弃替身的悬挂网络任务。
    net::NetAgent::pending.clear();
    f.context.set(&f.session, &f.sync, &f.skills);
}

TEST_CASE("Skill client old upgrade completion cannot clear a new character pending upgrade")
{
    Fixture f;
    const int32_t leafId = f.upgradeable();
    const auto oldResponse = f.success(leafId);
    int oldCalls = 0;
    f.skills.upgradeLeaf(leafId, [&](bool ok, const std::string&) { ++oldCalls; CHECK_FALSE(ok); });
    const auto old = net::NetAgent::take();
    f.select(makeCharacter(2002));
    int newCalls = 0;
    f.skills.upgradeLeaf(leafId, [&](bool ok, const std::string&) { ++newCalls; CHECK(ok); });
    const auto current = net::NetAgent::take();
    CHECK(oldCalls == 1);
    net::NetAgent::respond(old, oldResponse);
    CHECK(oldCalls == 1);
    CHECK(newCalls == 0);
    CHECK(f.skills.upgradeState(leafId).pending);
    CHECK(f.skills.findLeaf(leafId)->level == 1);
    net::NetAgent::respond(current, f.success(leafId));
    CHECK(newCalls == 1);
    CHECK_FALSE(f.skills.upgradeState(leafId).pending);
    CHECK(f.session.selectedCharacter.skillLevels.at(leafId) == 2);
}

TEST_CASE("Skill client maps final server rejection codes to Chinese display messages")
{
    const std::vector<std::pair<int32_t, std::string>> errors = {
        {2, "未选择角色或无角色权限"}, {3, "技能不存在"}, {4, "当前职业不可用"},
        {5, "已达等级上限"}, {6, "角色等级不足"}, {8, "当前职业已切换"},
        {401, "登录已失效，请重新登录"}, {405, "战斗中无法升级"},
        {409, "角色切换中，请稍后重试"}, {-1, "升级失败，请稍后重试"},
        {999, "升级被拒绝，请刷新后重试"},
    };
    for (const auto& [code, reason] : errors)
    {
        CAPTURE(code);
        Fixture f;
        const auto leafId = f.upgradeable();
        int calls = 0;
        f.skills.upgradeLeaf(leafId, [&](bool ok, const std::string& message) {
            ++calls;
            CHECK_FALSE(ok);
            CHECK(message == reason);
        });
        REQUIRE(net::NetAgent::pending.size() == 1);
        const auto request = net::NetAgent::take();
        auto response = f.success(leafId);
        response.set_code(code);
        net::NetAgent::respond(request, response);
        CHECK(calls == 1);
        CHECK_FALSE(f.skills.upgradeState(leafId).pending);
        CHECK(f.skills.findLeaf(leafId)->level == 1);
        CHECK(f.session.selectedCharacter.skillLevels.empty());
    }
}

TEST_CASE("Skill client stale expected level refreshes authority cache and next request uses refreshed level")
{
    Fixture f;
    const auto leafId = f.upgradeable();
    int calls = 0;
    f.skills.upgradeLeaf(leafId, [&](bool ok, const std::string& message) {
        ++calls;
        CHECK_FALSE(ok);
        CHECK(message == "技能等级已刷新，请重试");
    });
    const auto request = net::NetAgent::take();
    auto response = f.success(leafId, 4);
    response.set_code(7);
    net::NetAgent::respond(request, response);
    net::NetAgent::respond(request, response);
    CHECK(calls == 1);
    CHECK(f.skills.findLeaf(leafId)->level == 4);
    CHECK(f.session.selectedCharacter.skillLevels.at(leafId) == 4);
    CHECK(f.session.characters.front().skillLevels.at(leafId) == 4);
    f.skills.upgradeLeaf(leafId, [&](bool ok, const std::string&) { ++calls; CHECK(ok); });
    const auto retry = net::NetAgent::take();
    PB::Game::SkillUpgradeReq payload;
    REQUIRE(payload.ParseFromString(retry.payload));
    CHECK(payload.expected_level() == 4);
    net::NetAgent::respond(retry, f.success(leafId, 5));
    CHECK(calls == 2);
    CHECK(f.skills.findLeaf(leafId)->level == 5);
}

TEST_CASE("Skill client does not adopt malformed stale level responses")
{
    Fixture f;
    const auto leafId = f.upgradeable();
    int calls = 0;
    f.skills.upgradeLeaf(leafId, [&](bool ok, const std::string&) { ++calls; CHECK_FALSE(ok); });
    const auto request = net::NetAgent::take();
    auto response = f.success(leafId, 4);
    response.set_code(7);
    SUBCASE("different character") { response.set_character_id(2002); }
    SUBCASE("different profession") { response.set_profession_id(1); }
    SUBCASE("different leaf") { response.set_leaf_id(999999); }
    SUBCASE("zero level") { response.set_level(0); }
    net::NetAgent::respond(request, response);
    CHECK(calls == 1);
    CHECK(f.skills.findLeaf(leafId)->level == 1);
    CHECK(f.session.selectedCharacter.skillLevels.empty());
}

TEST_CASE("Skill client profession RPC retains saved levels and blocks progress mutations while pending")
{
    Fixture f;
    const auto leafId = f.upgradeable();
    auto character = makeCharacter(2001);
    auto* saved = character.add_skill_levels();
    saved->set_leaf_id(leafId);
    saved->set_level(3);
    f.select(character);
    int calls = 0;
    f.skills.changeProfession(1, [&](bool ok, std::string_view) { ++calls; CHECK(ok); });
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto request = net::NetAgent::take();
    CHECK(request.messageId == PB::Game::ProfessionChangeReq::Id);
    CHECK_FALSE(f.skills.upgradeState(leafId).canUpgrade);
    const auto before = f.skills.slotToLeaf();
    f.skills.clearSlot(f.skills.slotBindings().front().slot);
    CHECK(f.skills.slotToLeaf() == before);
    CHECK(net::NetAgent::pending.empty());
    PB::Game::ProfessionChangeResp response;
    response.set_profession_id(1);
    for (const auto& slot : character.skill_slots())
        *response.add_slots() = slot;
    net::NetAgent::respond(request, response);
    CHECK(calls == 1);
    CHECK(f.skills.professionId() == 1);
    CHECK(f.session.selectedCharacter.skillLevels.at(leafId) == 3);
    CHECK(f.skills.findLeaf(leafId)->level == 3);
}

TEST_CASE("Skill client serializes rapid slot changes and sends only the latest queued snapshot")
{
    Fixture f;
    const auto leaves = f.skills.listLeaves();
    const auto slots = f.skills.slotBindings();
    REQUIRE(leaves.size() >= 3);
    REQUIRE(slots.size() >= 3);
    const auto confirmed = f.session.selectedCharacter.skillSlots;
    f.skills.assignSlot(slots[0].slot, leaves[0].leafId);
    REQUIRE(net::NetAgent::pending.size() == 1);
    auto first = net::NetAgent::take();
    f.skills.assignSlot(slots[1].slot, leaves[1].leafId);
    f.skills.assignSlot(slots[2].slot, leaves[2].leafId);
    CHECK(net::NetAgent::pending.empty());
    CHECK(f.skills.slotSaveState().pending);
    CHECK_FALSE(f.skills.slotSaveState().saved);
    checkSlotsEqual(f.session.selectedCharacter.skillSlots, confirmed);
    const auto latest = [&] {
        std::vector<game::model::SkillSlotModel> result;
        for (const auto& slot : f.skills.slotBindings())
            result.push_back({static_cast<int32_t>(slot.slot), slot.leafId});
        return result;
    }();
    PB::Game::SkillSlotsSyncResp response;
    net::NetAgent::respond(first, response);
    REQUIRE(net::NetAgent::pending.size() == 1);
    CHECK(f.skills.slotSaveState().pending);
    checkSlotsEqual(f.session.selectedCharacter.skillSlots, slotsFromRequest(first));
    const auto last = net::NetAgent::take();
    checkSlotsEqual(slotsFromRequest(last), latest);
    net::NetAgent::respond(last, response);
    CHECK(net::NetAgent::pending.empty());
    CHECK_FALSE(f.skills.slotSaveState().pending);
    CHECK(f.skills.slotSaveState().saved);
    checkSlotsEqual(f.session.selectedCharacter.skillSlots, latest);
    checkSlotsEqual(f.session.characters.front().skillSlots, latest);
}

TEST_CASE("Skill client slot save rejection or timeout restores confirmation and reports unsaved result")
{
    Fixture f;
    const auto confirmed = f.skills.slotToLeaf();
    const auto leaves = f.skills.listLeaves();
    const auto slots = f.skills.slotBindings();
    REQUIRE(leaves.size() >= 2);
    f.skills.assignSlot(slots[0].slot, leaves[0].leafId);
    auto first = net::NetAgent::take();
    f.skills.assignSlot(slots[1].slot, leaves[1].leafId);
    PB::Game::SkillSlotsSyncResp response;
    response.set_code(1);
    bool timeout = false;
    SUBCASE("rejected") {}
    SUBCASE("timeout") { timeout = true; }
    if (timeout)
        first.deliver(nullptr, "request timed out");
    else
        net::NetAgent::respond(first, response);
    CHECK(net::NetAgent::pending.empty());
    CHECK(f.skills.slotToLeaf() == confirmed);
    CHECK_FALSE(f.skills.slotSaveState().pending);
    CHECK_FALSE(f.skills.slotSaveState().saved);
    CHECK_FALSE(f.skills.slotSaveState().reason.empty());
}

TEST_CASE("Skill client slot second failure restores first accepted snapshot and stale selection response is ignored")
{
    Fixture f;
    const auto leaves = f.skills.listLeaves();
    const auto slots = f.skills.slotBindings();
    f.skills.assignSlot(slots[0].slot, leaves[0].leafId);
    const auto firstAccepted = f.skills.slotToLeaf();
    const auto first = net::NetAgent::take();
    f.skills.assignSlot(slots[1].slot, leaves[1].leafId);
    PB::Game::SkillSlotsSyncResp response;
    net::NetAgent::respond(first, response);
    auto second = net::NetAgent::take();
    second.deliver(nullptr, "request timed out");
    CHECK(f.skills.slotToLeaf() == firstAccepted);
    f.skills.assignSlot(slots[2].slot, leaves[2].leafId);
    const auto stale = net::NetAgent::take();
    f.select(makeCharacter(2002));
    const auto selected = f.skills.slotToLeaf();
    net::NetAgent::respond(stale, response);
    CHECK(f.session.selectedCharacter.characterID == 2002);
    CHECK(f.skills.slotToLeaf() == selected);
    CHECK(f.skills.slotSaveState().saved);
}

TEST_CASE("Skill client full empty slots are persisted and a missing transport rolls changes back")
{
    Fixture f;
    const auto slots = f.skills.slotBindings();
    f.skills.clearSlot(slots.front().slot);
    const auto first = net::NetAgent::take();
    for (const auto& slot : slots)
        f.skills.clearSlot(slot.slot);
    PB::Game::SkillSlotsSyncResp response;
    net::NetAgent::respond(first, response);
    REQUIRE(net::NetAgent::pending.size() == 1);
    auto last = net::NetAgent::take();
    const auto empty = slotsFromRequest(last);
    REQUIRE(empty.size() == slots.size());
    for (const auto& slot : empty)
        CHECK(slot.leafId == 0);
    net::NetAgent::respond(last, response);
    CHECK(f.skills.slotToLeaf().empty());
    CHECK(f.skills.slotSaveState().saved);
    checkSlotsEqual(f.session.selectedCharacter.skillSlots, empty);
    net::NetAgent::unavailable = true;
    f.skills.assignSlot(slots.front().slot, f.skills.listLeaves().front().leafId);
    CHECK(f.skills.slotToLeaf().empty());
    CHECK_FALSE(f.skills.slotSaveState().saved);
    CHECK_FALSE(f.skills.slotSaveState().pending);
}
