#include "doctest.h"
#include "../support/SkillClientConfig.h"
#include "AppContext.h"
#include "stubs/ArtifactCacheStub.h"
#include "ui/progress/ArtifactSave.h"
#include "model/GameSessionModel.h"
#include "mugen/conf/ReflectedConfig.h"
#include "net/NetAgent.h"
#include "net/client_game.pb.h"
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
        artifact_test::cache = {};
        context.set(&session, &skills, &artifact);
        // 保存状态机使用完整的作者星级元数据，避免只验证协议形状。
        auto& armaments = const_cast<std::vector<mugen::conf::ArmamentConfig>&>(
            mugen::conf::Config::instance().table<mugen::conf::ArmamentConfig>());
        auto& artifacts = const_cast<std::vector<mugen::conf::ArtifactConfig>&>(
            mugen::conf::Config::instance().table<mugen::conf::ArtifactConfig>());
        for (const int32_t id : {141002, 141003})
            for (const int32_t occupation : {1, 2})
            {
                mugen::conf::ArmamentConfig armament;
                armament.id = id;
                armament.occupation = occupation;
                armaments.push_back(armament);
                for (int32_t star = 1; star <= 4; ++star)
                {
                    mugen::conf::ArtifactConfig artifact;
                    artifact.id = static_cast<int32_t>(artifacts.size() + 1);
                    artifact.armamentId = id;
                    artifact.occupation = occupation;
                    artifact.star = star;
                    artifact.skillIdPresent = true;
                    artifact.skillId = 30010;
                    artifact.skill.metadataFound = true;
                    artifacts.push_back(artifact);
                }
            }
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
    void resetSession()
    {
        skills.resetSession();
        artifact.resetSession();
    }
    void login()
    {
        resetSession();
        receiveLogin();
    }
    void receiveLogin()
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
        skills.hydrateFromCharacter(response.character());
        artifact.hydrateFromCharacter(response.character());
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
    void changeAndConfirm(int32_t profession)
    {
        int calls = 0;
        skills.changeProfession(profession, [&](bool ok, std::string_view) { CHECK(ok); ++calls; });
        REQUIRE(net::NetAgent::pending.size() == 1);
        const auto request = net::NetAgent::take();
        REQUIRE(request.messageId == PB::Game::ProfessionChangeReq::Id);
        PB::Game::ProfessionChangeReq payload;
        REQUIRE(payload.ParseFromString(request.payload));
        CHECK(payload.profession_id() == profession);
        PB::Game::ProfessionChangeResp response;
        response.set_profession_id(profession);
        const auto target = makeCharacter(session.selectedCharacterID, profession);
        for (const auto& slot : target.skill_slots())
            *response.add_slots() = slot;
        net::NetAgent::respond(request, response);
        net::NetAgent::respond(request, response);
        CHECK(calls == 1);
        CHECK(skills.professionId() == profession);
        CHECK(session.selectedCharacter.professionId == profession);
    }

    mugen::test::ScopedSkillClientConfig config;
    AppContext context;
    game::model::GameSessionModel session;
    gameui::SkillLocalState skills;
    gameui::ArtifactSave artifact;
};

std::vector<game::model::SkillSlotModel> slotsFromRequest(const net::NetAgent::Pending& request)
{
    CHECK(request.messageId == PB::Game::SkillSlotsSyncReq::Id);
    PB::Game::SkillSlotsSyncReq payload;
    REQUIRE(payload.ParseFromString(request.payload));
    CHECK(payload.profession_id() == 11);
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

TEST_CASE("Skill hydration seeds only once per valid selection and load alone never sends")
{
    Fixture f;
    const auto leafId = f.upgradeable();
    auto character = makeCharacter(2001);
    character.clear_skill_slots();
    auto* level = character.add_skill_levels();
    level->set_leaf_id(leafId);
    level->set_level(5);
    f.login();
    f.skills.hydrateFromCharacter(character);
    CHECK(net::NetAgent::pending.empty());
    PB::Game::SelectCharacterResp response;
    *response.mutable_character() = character;
    response.mutable_inventory();
    REQUIRE(f.session.setSelectedFromSelectResp(response, 2001));
    REQUIRE(net::NetAgent::pending.empty());
    auto other = makeCharacter(2002);
    other.clear_skill_slots();
    f.skills.hydrateFromCharacter(other);
    f.skills.loadFromServer(character);
    CHECK(net::NetAgent::pending.empty());
    f.skills.hydrateFromCharacter(character);
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto seed = net::NetAgent::take();
    const auto expected = slotsFromRequest(seed);
    REQUIRE_FALSE(expected.empty());
    f.skills.hydrateFromCharacter(character);
    CHECK(f.skills.saving());
    REQUIRE(f.skills.findLeaf(leafId));
    CHECK(f.skills.findLeaf(leafId)->level == 5);
    net::NetAgent::respond(seed, PB::Game::SkillSlotsSyncResp{});
    checkSlotsEqual(f.session.selectedCharacter.skillSlots, expected);
    f.skills.hydrateFromCharacter(character);
    CHECK(net::NetAgent::pending.empty());
    f.select(character);
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto next = net::NetAgent::take();
    checkSlotsEqual(slotsFromRequest(next), expected);
    net::NetAgent::respond(next, PB::Game::SkillSlotsSyncResp{});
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
    f.skills.clearSlot(f.skills.slotBindings().front().slot);
    f.artifact.submit({{141002, 1, 1}});
    f.artifact.submit({{141002, 1, 2}}, [&cancelled](bool ok, std::string_view) { CHECK_FALSE(ok); ++cancelled; });
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto oldArtifact = net::NetAgent::take();
    REQUIRE(f.artifact.pending().has_value());
    f.resetSession();
    CHECK(cancelled == 1);
    CHECK_FALSE(f.artifact.pending().has_value());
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

namespace
{
using ArtifactState = gameui::ArtifactSave::State;

void checkSingleArtifact(const gameui::ArtifactSave::Slots& slots, int32_t star)
{
    REQUIRE(slots.size() == 1);
    CHECK(slots.front().armamentId == 141002);
    CHECK(slots.front().occupation == 1);
    CHECK(slots.front().star == star);
}

void checkConfirmedArtifact(const Fixture& f, int32_t star)
{
    const auto confirmed = f.artifact.confirmed();
    REQUIRE(confirmed.has_value());
    checkSingleArtifact(*confirmed, star);
}

void checkPendingArtifact(const Fixture& f, int32_t star)
{
    const auto pending = f.artifact.pending();
    REQUIRE(pending.has_value());
    checkSingleArtifact(*pending, star);
    checkSingleArtifact(f.artifact.draft(), star);
    CHECK(f.artifact.saving());
    CHECK(f.artifact.state() == ArtifactState::Saving);
}

void confirmArtifact(const net::NetAgent::Pending& request, int32_t expectedStar)
{
    CHECK(request.messageId == 1514);
    PB::Game::ArtifactSlotSyncReq payload;
    REQUIRE(payload.ParseFromString(request.payload));
    REQUIRE(payload.slots_size() == 1);
    const auto& slot = payload.slots(0);
    CHECK(slot.slot() == 1);
    CHECK(slot.armament_id() == 141002);
    CHECK(slot.occupation() == 1);
    CHECK(slot.star() == expectedStar);
    PB::Game::ArtifactSlotSyncResp response;
    response.set_character_id(2001);
    *response.add_confirmed_slots() = slot;
    net::NetAgent::respond(request, response);
}

void confirmNextArtifact(int32_t expectedStar)
{
    REQUIRE(net::NetAgent::pending.size() == 1);
    confirmArtifact(net::NetAgent::take(), expectedStar);
}

struct ArtifactCompletions
{
    int a = 0;
    int b = 0;
    int c = 0;
    int d = 0;

    void submitC(Fixture& f)
    {
        f.artifact.submit({{141002, 1, 3}}, [this](bool ok, std::string_view error) {
            ++c;
            CHECK_FALSE(ok);
            CHECK(error == "superseded by a newer artifact slot request");
        });
    }

    void submitD(Fixture& f)
    {
        f.artifact.submit({{141002, 1, 4}}, [this](bool ok, std::string_view) {
            ++d;
            CHECK(ok);
        });
    }

    void confirmD(Fixture& f) const
    {
        CHECK(a == 1);
        CHECK(c == 1);
        CHECK(d == 0);
        checkPendingArtifact(f, 4);
        confirmNextArtifact(4);
        CHECK(net::NetAgent::pending.empty());
        CHECK_FALSE(f.artifact.pending().has_value());
        checkConfirmedArtifact(f, 4);
        CHECK(a == 1);
        CHECK(c == 1);
        CHECK(d == 1);
    }
};
}

TEST_CASE("Feature artifact keeps D submitted when C supersedes queued B while A is in flight")
{
    ArtifactCompletions done;
    Fixture f;
    f.artifact.submit({{141002, 1, 1}}, [&done](bool ok, std::string_view) {
        ++done.a;
        CHECK(ok);
    });
    f.artifact.submit({{141002, 1, 2}}, [&done, &f](bool ok, std::string_view error) {
        ++done.b;
        CHECK_FALSE(ok);
        CHECK(error == "superseded by a newer artifact slot request");
        done.submitD(f);
    });
    checkPendingArtifact(f, 2);
    done.submitC(f);
    CHECK(done.a == 0);
    CHECK(done.b == 1);
    CHECK(done.c == 1);
    CHECK(done.d == 0);
    checkPendingArtifact(f, 4);
    confirmNextArtifact(1);
    done.confirmD(f);
    CHECK(done.b == 1);
}

TEST_CASE("Feature artifact keeps D submitted by A's success callback ahead of queued C")
{
    ArtifactCompletions done;
    Fixture f;
    f.artifact.submit({{141002, 1, 1}}, [&done, &f](bool ok, std::string_view) {
        ++done.a;
        CHECK(ok);
        done.submitD(f);
    });
    done.submitC(f);
    CHECK(done.a == 0);
    CHECK(done.c == 0);
    checkPendingArtifact(f, 3);
    confirmNextArtifact(1);
    done.confirmD(f);
}

TEST_CASE("Feature reset inside an artifact completion cancels the extracted follow-up")
{
    int cancelled = 0;
    Fixture f;
    f.artifact.submit({{141002, 1, 1}}, [&f, &cancelled](bool ok, std::string_view) {
        REQUIRE(ok);
        CHECK(cancelled == 0);
        f.resetSession();
        CHECK(cancelled == 0);
        f.login();
        f.select(makeCharacter(2001));
        CHECK(cancelled == 0);
    });
    f.artifact.submit({{141002, 1, 2}}, [&cancelled](bool ok, std::string_view) { CHECK_FALSE(ok); ++cancelled; });
    confirmNextArtifact(1);
    CHECK(cancelled == 1);
    CHECK_FALSE(f.artifact.pending().has_value());
    CHECK(net::NetAgent::pending.empty());
    f.resetSession();
    CHECK(cancelled == 1);
}

TEST_CASE("Feature artifact coalesces A B C into A and C without rolling back the draft")
{
    ArtifactCompletions done;
    Fixture f;
    f.artifact.submit({{141002, 1, 1}}, [&done](bool ok, std::string_view) { CHECK(ok); ++done.a; });
    f.artifact.submit({{141002, 1, 2}}, [&done](bool ok, std::string_view) { CHECK_FALSE(ok); ++done.b; });
    f.artifact.submit({{141002, 1, 3}}, [&done](bool ok, std::string_view) { CHECK(ok); ++done.c; });
    CHECK(done.b == 1);
    checkPendingArtifact(f, 3);
    confirmNextArtifact(1);
    CHECK(done.a == 1);
    CHECK(done.c == 0);
    checkConfirmedArtifact(f, 1);
    checkPendingArtifact(f, 3);
    confirmNextArtifact(3);
    CHECK(done.a == 1);
    CHECK(done.b == 1);
    CHECK(done.c == 1);
    checkConfirmedArtifact(f, 3);
    checkSingleArtifact(f.artifact.draft(), 3);
    CHECK(f.artifact.state() == ArtifactState::Ready);
    CHECK_FALSE(f.artifact.saving());
    CHECK_FALSE(f.artifact.pending().has_value());
    CHECK(net::NetAgent::pending.empty());
}

TEST_CASE("Feature artifact rejection preserves the confirmed slots until the draft is discarded")
{
    int failures = 0;
    Fixture f;
    f.artifact.submit({{141002, 1, 1}});
    confirmNextArtifact(1);
    const int writes = artifact_test::cache.attempts;
    f.artifact.submit({{141002, 1, 2}}, [&failures](bool ok, std::string_view) { CHECK_FALSE(ok); ++failures; });
    REQUIRE(net::NetAgent::pending.size() == 1);
    PB::Game::ArtifactSlotSyncResp rejected;
    rejected.set_character_id(2001);
    rejected.set_code(1);
    rejected.set_message("rejected");
    net::NetAgent::respond(net::NetAgent::take(), rejected);
    CHECK(failures == 1);
    CHECK(f.artifact.state() == ArtifactState::Rejected);
    CHECK_FALSE(f.artifact.saving());
    checkConfirmedArtifact(f, 1);
    checkSingleArtifact(f.artifact.draft(), 2);
    f.artifact.discardDraft();
    checkSingleArtifact(f.artifact.draft(), 1);
    CHECK(f.artifact.state() == ArtifactState::Ready);
    CHECK(artifact_test::cache.attempts == writes);
    CHECK(net::NetAgent::pending.empty());
}

TEST_CASE("Feature artifact rejection of A stops C and completes A B C exactly once")
{
    ArtifactCompletions done;
    Fixture f;
    f.artifact.submit({{141002, 1, 4}});
    confirmNextArtifact(4);
    const int writes = artifact_test::cache.attempts;
    f.artifact.submit({{141002, 1, 1}}, [&](bool ok, std::string_view) { CHECK_FALSE(ok); ++done.a; });
    f.artifact.submit({{141002, 1, 2}}, [&](bool ok, std::string_view reason) {
        CHECK_FALSE(ok);
        CHECK(reason == "superseded by a newer artifact slot request");
        ++done.b;
    });
    f.artifact.submit({{141002, 1, 3}}, [&](bool ok, std::string_view) { CHECK_FALSE(ok); ++done.c; });
    CHECK(done.a == 0);
    CHECK(done.b == 1);
    CHECK(done.c == 0);
    checkPendingArtifact(f, 3);
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto a = net::NetAgent::take();
    PB::Game::ArtifactSlotSyncResp rejected;
    rejected.set_character_id(2001);
    rejected.set_code(1);
    rejected.set_message("rejected");
    net::NetAgent::respond(a, rejected);
    confirmArtifact(a, 1);
    CHECK(f.artifact.state() == ArtifactState::Rejected);
    CHECK_FALSE(f.artifact.pending().has_value());
    checkConfirmedArtifact(f, 4);
    checkSingleArtifact(f.artifact.draft(), 3);
    CHECK(artifact_test::cache.attempts == writes);
    CHECK(net::NetAgent::pending.empty());
    f.artifact.submit(f.artifact.draft());
    confirmNextArtifact(3);
    checkConfirmedArtifact(f, 3);
    CHECK(done.a == 1);
    CHECK(done.b == 1);
    CHECK(done.c == 1);
}

TEST_CASE("Feature artifact invalid 1515 leaves confirmation and cache intact and blocks retry")
{
    int failures = 0;
    Fixture f;
    f.artifact.submit({{141002, 1, 1}});
    confirmNextArtifact(1);
    const int writes = artifact_test::cache.attempts;
    f.artifact.submit({{141002, 1, 2}}, [&](bool ok, std::string_view) { CHECK_FALSE(ok); ++failures; });
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto request = net::NetAgent::take();
    PB::Game::ArtifactSlotSyncReq payload;
    REQUIRE(payload.ParseFromString(request.payload));
    REQUIRE(payload.slots_size() == 1);
    PB::Game::ArtifactSlotSyncResp response;
    response.set_character_id(2001);
    *response.add_confirmed_slots() = payload.slots(0);
    SUBCASE("wrong character") { response.set_character_id(2002); }
    SUBCASE("duplicate position") { *response.add_confirmed_slots() = payload.slots(0); }
    SUBCASE("invalid position") { response.mutable_confirmed_slots(0)->set_slot(3); }
    net::NetAgent::respond(request, response);
    confirmArtifact(request, 2);
    CHECK(failures == 1);
    CHECK(f.artifact.state() == ArtifactState::Unknown);
    CHECK_FALSE(f.artifact.saving());
    checkConfirmedArtifact(f, 1);
    checkSingleArtifact(f.artifact.draft(), 2);
    f.artifact.submit(f.artifact.draft());
    CHECK(net::NetAgent::pending.empty());
    CHECK(artifact_test::cache.attempts == writes);
}

TEST_CASE("Feature artifact definitely unsent writes allow an explicit retry")
{
    int failures = 0;
    Fixture f;
    bool delayed = false;
    SUBCASE("no client returns zero without a callback") { net::NetAgent::unavailable = true; }
    SUBCASE("transport reports not sent later") { delayed = true; }
    SUBCASE("serialization failed synchronously") { net::NetAgent::synchronousFailure = true; }
    f.artifact.submit({{141002, 1, 2}}, [&failures](bool ok, std::string_view) { CHECK_FALSE(ok); ++failures; });
    if (delayed)
    {
        CHECK(failures == 0);
        checkPendingArtifact(f, 2);
        REQUIRE(net::NetAgent::pending.size() == 1);
        net::NetAgent::take().deliver(nullptr, net::NET_ERR_NOT_SENT);
    }
    CHECK(failures == 1);
    CHECK(net::NetAgent::pending.empty());
    CHECK(f.artifact.state() == ArtifactState::NotSent);
    CHECK_FALSE(f.artifact.saving());
    checkSingleArtifact(f.artifact.draft(), 2);
    net::NetAgent::unavailable = false;
    net::NetAgent::synchronousFailure = false;
    f.artifact.submit(f.artifact.draft());
    confirmNextArtifact(2);
    checkConfirmedArtifact(f, 2);
    CHECK(failures == 1);
    CHECK(net::NetAgent::pending.empty());
}

TEST_CASE("Feature artifact timeout blocks queued and conflicting writes until selection is refreshed")
{
    int failedA = 0, failedB = 0, blocked = 0;
    Fixture f;
    const int writes = artifact_test::cache.attempts;
    f.artifact.submit({{141002, 1, 1}}, [&failedA](bool ok, std::string_view) { CHECK_FALSE(ok); ++failedA; });
    f.artifact.submit({{141002, 1, 2}}, [&failedB](bool ok, std::string_view) { CHECK_FALSE(ok); ++failedB; });
    REQUIRE(net::NetAgent::pending.size() == 1);
    net::NetAgent::take().deliver(nullptr, net::NET_ERR_TIMEOUT);
    CHECK(failedA == 1);
    CHECK(failedB == 1);
    CHECK(f.artifact.state() == ArtifactState::Unknown);
    CHECK_FALSE(f.artifact.saving());
    checkSingleArtifact(f.artifact.draft(), 2);
    f.artifact.submit({{141002, 1, 3}}, [&blocked](bool ok, std::string_view) { CHECK_FALSE(ok); ++blocked; });
    CHECK(blocked == 1);
    CHECK(net::NetAgent::pending.empty());
    CHECK(artifact_test::cache.attempts == writes);
    f.select(makeCharacter(2001));
    CHECK(f.artifact.state() == ArtifactState::Conflict);
    CHECK(net::NetAgent::pending.empty());
    checkSingleArtifact(f.artifact.draft(), 3);
    f.artifact.submit(f.artifact.draft());
    confirmNextArtifact(3);
    checkConfirmedArtifact(f, 3);
    CHECK(net::NetAgent::pending.empty());
}

TEST_CASE("Feature artifact repeated suspension reconciles the latest draft only for its original character")
{
    int sent = 0, queued = 0;
    Fixture f;
    f.artifact.submit({{141002, 1, 1}}, [&sent](bool ok, std::string_view) { CHECK_FALSE(ok); ++sent; });
    f.artifact.submit({{141002, 1, 3}}, [&queued](bool ok, std::string_view) { CHECK_FALSE(ok); ++queued; });
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto old = net::NetAgent::take();
    f.artifact.suspendSession();
    f.artifact.suspendSession();
    CHECK(sent == 1);
    CHECK(queued == 1);
    CHECK_FALSE(f.artifact.saving());
    CHECK_FALSE(f.artifact.pending().has_value());
    checkSingleArtifact(f.artifact.draft(), 3);

    int64_t characterId = 2001;
    int32_t serverStar = 2;
    bool conflict = false;
    SUBCASE("same character has a different confirmation") { conflict = true; }
    SUBCASE("same character already has the latest edit") { serverStar = 3; }
    SUBCASE("another character has its own slots") { characterId = 2002; }
    SUBCASE("explicit reset forgets the suspended draft")
    {
        f.resetSession();
        CHECK(f.artifact.draft().empty());
        CHECK_FALSE(f.artifact.confirmed().has_value());
    }
    f.receiveLogin();
    auto character = makeCharacter(characterId);
    auto* slot = character.add_artifact_slots();
    slot->set_slot(1);
    slot->set_armament_id(141002);
    slot->set_occupation(1);
    slot->set_star(serverStar);
    f.select(character);
    const int writes = artifact_test::cache.attempts;
    confirmArtifact(old, 1);
    CHECK(artifact_test::cache.attempts == writes);
    CHECK(artifact_test::cache.characterId == characterId);
    CHECK(sent == 1);
    CHECK(queued == 1);
    CHECK(f.artifact.state() == (conflict ? ArtifactState::Conflict : ArtifactState::Ready));
    checkConfirmedArtifact(f, serverStar);
    checkSingleArtifact(f.artifact.draft(), conflict ? 3 : serverStar);
    CHECK_FALSE(f.artifact.saving());
    CHECK(net::NetAgent::pending.empty());
}

TEST_CASE("Feature artifact stale confirmation cannot replace a new save for the same character")
{
    int stale = 0, current = 0;
    Fixture f;
    f.artifact.submit({{141002, 1, 1}}, [&stale](bool ok, std::string_view) { CHECK_FALSE(ok); ++stale; });
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto old = net::NetAgent::take();
    f.login();
    f.select(makeCharacter(2001));
    f.artifact.submit({{141002, 1, 4}}, [&current](bool ok, std::string_view) { CHECK(ok); ++current; });
    const int writes = artifact_test::cache.attempts;
    confirmArtifact(old, 1);
    CHECK(artifact_test::cache.attempts == writes);
    CHECK(stale == 1);
    CHECK(current == 0);
    checkPendingArtifact(f, 4);
    confirmNextArtifact(4);
    checkConfirmedArtifact(f, 4);
    CHECK(stale == 1);
    CHECK(current == 1);
    CHECK(net::NetAgent::pending.empty());
}

TEST_CASE("Feature artifact releasing the observation token stops further notifications")
{
    int changes = 0;
    Fixture f;
    auto token = f.artifact.observe([&changes] { ++changes; });
    const int before = changes;
    f.artifact.submit({{141002, 1, 1}});
    CHECK(changes > before);
    token.reset();
    const int detached = changes;
    confirmNextArtifact(1);
    f.resetSession();
    CHECK(changes == detached);
}

TEST_CASE("Feature artifact slot two alone keeps its position in the request and sparse confirmation")
{
    Fixture f;
    f.artifact.submit({{}, {141003, 1, 3}});
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto request = net::NetAgent::take();
    CHECK(request.messageId == 1514);
    PB::Game::ArtifactSlotSyncReq payload;
    REQUIRE(payload.ParseFromString(request.payload));
    REQUIRE(payload.slots_size() == 2);
    CHECK(payload.slots(0).slot() == 1);
    CHECK(payload.slots(0).armament_id() == 0);
    CHECK(payload.slots(0).occupation() == 0);
    CHECK(payload.slots(0).star() == 0);
    CHECK(payload.slots(1).slot() == 2);
    CHECK(payload.slots(1).armament_id() == 141003);
    CHECK(payload.slots(1).occupation() == 1);
    CHECK(payload.slots(1).star() == 3);
    PB::Game::ArtifactSlotSyncResp response;
    response.set_character_id(2001);
    *response.add_confirmed_slots() = payload.slots(1);
    net::NetAgent::respond(request, response);
    const auto confirmed = f.artifact.confirmed();
    REQUIRE(confirmed.has_value());
    REQUIRE(confirmed->size() == 2);
    CHECK(confirmed->front().armamentId == 0);
    CHECK(confirmed->back().armamentId == 141003);
    CHECK(confirmed->back().occupation == 1);
    CHECK(confirmed->back().star == 3);
    CHECK(net::NetAgent::pending.empty());
}

TEST_CASE("Feature artifact accepts two current-class slots and rejects either cross-class slot before sending")
{
    Fixture f;
    f.artifact.submit({{141002, 1, 1}, {141003, 1, 3}});
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto request = net::NetAgent::take();
    PB::Game::ArtifactSlotSyncReq payload;
    REQUIRE(payload.ParseFromString(request.payload));
    REQUIRE(payload.slots_size() == 2);
    PB::Game::ArtifactSlotSyncResp response;
    response.set_character_id(2001);
    for (const auto& slot : payload.slots())
        *response.add_confirmed_slots() = slot;
    net::NetAgent::respond(request, response);
    REQUIRE(f.artifact.confirmed());
    CHECK(f.artifact.confirmed()->size() == 2);
    const int writes = artifact_test::cache.attempts;
    for (size_t index = 0; index < 2; ++index)
    {
        auto slots = *f.artifact.confirmed();
        slots[index].occupation = 2;
        int failures = 0;
        f.artifact.submit(slots, [&](bool ok, std::string_view error) {
            CHECK_FALSE(ok);
            CHECK(error.find("current profession base class") != std::string_view::npos);
            ++failures;
        });
        CHECK(failures == 1);
        CHECK(f.artifact.state() == ArtifactState::NotSent);
        CHECK(net::NetAgent::pending.empty());
        CHECK(artifact_test::cache.attempts == writes);
        REQUIRE(f.artifact.confirmed());
        CHECK(f.artifact.confirmed()->at(index).occupation == 1);
    }
}

TEST_CASE("Feature artifact rejects cross-class hydration and confirmation without replacing the cache")
{
    Fixture f;
    f.artifact.submit({{141002, 1, 1}});
    confirmNextArtifact(1);
    const int writes = artifact_test::cache.attempts;

    auto character = makeCharacter(2001);
    auto* slot = character.add_artifact_slots();
    slot->set_slot(1);
    slot->set_armament_id(141002);
    slot->set_occupation(2);
    slot->set_star(1);
    f.artifact.hydrateFromCharacter(character);
    checkConfirmedArtifact(f, 1);
    CHECK(artifact_test::cache.attempts == writes);

    f.artifact.submit({{141002, 1, 2}});
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto request = net::NetAgent::take();
    PB::Game::ArtifactSlotSyncResp response;
    response.set_character_id(2001);
    *response.add_confirmed_slots() = *slot;
    net::NetAgent::respond(request, response);
    CHECK(f.artifact.state() == ArtifactState::Unknown);
    checkConfirmedArtifact(f, 1);
    CHECK(artifact_test::cache.attempts == writes);
}

TEST_CASE("Feature artifact rejects missing authored star metadata before sending")
{
    Fixture f;
    for (const int32_t star : {5, 25})
    {
        f.artifact.submit({{141002, 1, star}});
        CHECK(f.artifact.state() == ArtifactState::NotSent);
        CHECK(net::NetAgent::pending.empty());
    }
    auto& rows = const_cast<std::vector<mugen::conf::ArtifactConfig>&>(
        mugen::conf::Config::instance().table<mugen::conf::ArtifactConfig>());
    rows.front().skill.metadataFound = false;
    f.artifact.submit({{141002, 1, 1}});
    CHECK(f.artifact.state() == ArtifactState::NotSent);
    CHECK(net::NetAgent::pending.empty());
}

TEST_CASE("Feature artifact cache failure retries only persistence of the confirmed snapshot")
{
    int successes = 0;
    Fixture f;
    auto& cache = artifact_test::cache;
    const int writes = cache.attempts;
    cache.fail = true;
    f.artifact.submit({{141002, 1, 4}}, [&successes](bool ok, std::string_view) { CHECK(ok); ++successes; });
    confirmNextArtifact(4);
    CHECK(successes == 1);
    checkConfirmedArtifact(f, 4);
    CHECK(f.artifact.cacheDirty());
    CHECK(cache.attempts == writes + 1);
    CHECK_FALSE(f.artifact.retryCache());
    CHECK(f.artifact.cacheDirty());
    cache.fail = false;
    CHECK(f.artifact.retryCache());
    CHECK_FALSE(f.artifact.cacheDirty());
    CHECK(cache.attempts == writes + 3);
    CHECK(cache.characterId == 2001);
    checkSingleArtifact(cache.slots, 4);
    CHECK(successes == 1);
    CHECK(net::NetAgent::pending.empty());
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
    f.changeAndConfirm(1);
    CHECK(f.session.selectedCharacter.skillLevels.at(leafId) == 7);
    f.changeAndConfirm(11);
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
    int changes = 0;
    auto token = f.skills.observe([&] { ++changes; });
    const int before = changes;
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
    CHECK(changes == before);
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
            request.deliver(nullptr, net::NET_ERR_TIMEOUT);
        else
            net::NetAgent::respond(request, response);
        net::NetAgent::respond(request, f.success(leafId));
    }
    CHECK(calls == 1);
    CHECK_FALSE(succeeded);
    CHECK_FALSE(f.skills.upgradeState(leafId).pending);
    const bool unknown = !net::NetAgent::unavailable && !net::NetAgent::synchronousFailure && response.code() == 0;
    CHECK(f.skills.resultUnknown() == unknown);
    if (unknown)
    {
        CHECK_FALSE(f.skills.upgradeState(leafId).canUpgrade);
        f.skills.upgradeLeaf(leafId, done);
        CHECK(calls == 2);
        f.skills.retryDraft();
        CHECK(net::NetAgent::pending.empty());
        f.select(makeCharacter(2001));
        CHECK_FALSE(f.skills.resultUnknown());
        CHECK(f.skills.hasConflict());
        CHECK_FALSE(f.skills.upgradeState(leafId).canUpgrade);
        CHECK(net::NetAgent::pending.empty());
        f.skills.discardDraft();
        CHECK_FALSE(f.skills.hasConflict());
        CHECK(f.skills.upgradeState(leafId).canUpgrade);
    }
    CHECK(f.skills.findLeaf(leafId)->level == 1);
    CHECK(f.session.selectedCharacter.skillLevels.empty());
}

TEST_CASE("Skill client keeps ownership of an expired upgrade until discard without losing the authoritative level")
{
    int calls = 0;
    Fixture f;
    const auto leafId = f.upgradeable();
    const auto expected = f.skills.findLeaf(leafId)->level;
    const auto confirmed = expected + 2;
    f.skills.upgradeLeaf(leafId, [&](bool ok, const std::string&) { CHECK_FALSE(ok); ++calls; });
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto request = net::NetAgent::take();
    request.deliver(nullptr, net::NET_ERR_TIMEOUT);
    REQUIRE(f.skills.resultUnknown());
    CHECK(calls == 1);

    auto character = makeCharacter(2001);
    auto* level = character.add_skill_levels();
    level->set_leaf_id(leafId);
    level->set_level(confirmed);
    f.select(character);
    CHECK_FALSE(f.skills.resultUnknown());
    REQUIRE(f.skills.hasConflict());
    const auto conflict = f.skills.conflictAction();
    REQUIRE(conflict.has_value());
    CHECK(conflict->kind == gameui::SkillSave::Kind::Upgrade);
    CHECK(conflict->leaf == leafId);
    CHECK(conflict->expected == expected);
    CHECK_FALSE(f.skills.retryAction().has_value());
    CHECK_FALSE(f.skills.upgradeState(leafId).canUpgrade);
    CHECK(f.skills.findLeaf(leafId)->level == confirmed);
    f.skills.retryDraft();
    CHECK(f.skills.conflictAction() == conflict);
    CHECK(net::NetAgent::pending.empty());

    f.skills.discardDraft();
    CHECK_FALSE(f.skills.hasConflict());
    CHECK_FALSE(f.skills.conflictAction().has_value());
    CHECK_FALSE(f.skills.retryAction().has_value());
    CHECK(f.skills.upgradeState(leafId).canUpgrade);
    net::NetAgent::respond(request, f.success(leafId, expected + 1));
    CHECK(calls == 1);
    CHECK(f.skills.findLeaf(leafId)->level == confirmed);
    CHECK(f.session.selectedCharacter.skillLevels.at(leafId) == confirmed);
    CHECK(f.session.characters.front().skillLevels.at(leafId) == confirmed);
    CHECK(net::NetAgent::pending.empty());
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
        f.select(makeCharacter(2001, 1));
        f.select(makeCharacter(2001, 11));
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
    f.context.set(&f.session, state.get(), &f.artifact);
    state->hydrateFromCharacter(makeCharacter(2001));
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
    f.context.set(&f.session, &f.skills, &f.artifact);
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
    int appearanceRefreshes = 0;
    Fixture f;
    f.context.eventDispatcher()->subscribe(game::GameEvent::ProfessionAppearanceChanged, &f, [&] {
        ++appearanceRefreshes;
        CHECK(f.session.selectedCharacter.professionId == 1);
        CHECK(f.session.findCharacter(2001)->professionId == 1);
        CHECK(f.skills.professionId() == 1);
    });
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
    const auto target = makeCharacter(2001, 1);
    for (const auto& slot : target.skill_slots())
        *response.add_slots() = slot;
    CHECK(appearanceRefreshes == 0);
    net::NetAgent::respond(request, response);
    CHECK(calls == 1);
    CHECK(f.skills.professionId() == 1);
    CHECK(f.session.selectedCharacter.skillLevels.at(leafId) == 3);
    CHECK(f.skills.findLeaf(leafId)->level == 3);
    CHECK(appearanceRefreshes == 1);
    net::NetAgent::respond(request, response);
    CHECK(appearanceRefreshes == 1);
    f.skills.changeProfession(1, [](bool ok, std::string_view) { CHECK(ok); });
    CHECK(appearanceRefreshes == 1);
    CHECK(net::NetAgent::pending.empty());
}

TEST_CASE("Skill client rejected or unsent profession changes do not refresh appearance before retry confirmation")
{
    int appearanceRefreshes = 0;
    Fixture f;
    f.context.eventDispatcher()->subscribe(game::GameEvent::ProfessionAppearanceChanged, &f,
                                           [&] { ++appearanceRefreshes; });
    f.skills.changeProfession(1, [](bool ok, std::string_view) { CHECK_FALSE(ok); });
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto request = net::NetAgent::take();
    SUBCASE("server rejection")
    {
        PB::Game::ProfessionChangeResp response;
        response.set_code(1);
        net::NetAgent::respond(request, response);
    }
    SUBCASE("definitely not sent") { request.deliver(nullptr, net::NET_ERR_NOT_SENT); }
    CHECK(appearanceRefreshes == 0);
    CHECK(f.session.selectedCharacter.professionId == 11);
    CHECK(f.session.findCharacter(2001)->professionId == 11);
    f.changeAndConfirm(1);
    CHECK(appearanceRefreshes == 1);
}

TEST_CASE("Skill client slot writes and upgrade or profession requests exclude one another")
{
    int rejected = 0;
    Fixture f;
    const auto leaf = f.upgradeable();
    const auto slot = f.skills.slotBindings().front().slot;
    REQUIRE(f.skills.leafInSlot(slot) != 0);
    auto blocked = [&](bool ok, std::string_view reason) {
        CHECK_FALSE(ok);
        CHECK_FALSE(reason.empty());
        ++rejected;
    };
    SUBCASE("slot write in flight")
    {
        f.skills.clearSlot(slot);
        REQUIRE(net::NetAgent::pending.size() == 1);
        const auto request = net::NetAgent::take();
        CHECK_FALSE(f.skills.upgradeState(leaf).canUpgrade);
        f.skills.upgradeLeaf(leaf, blocked);
        f.skills.changeProfession(1, blocked);
        CHECK(rejected == 2);
        CHECK(net::NetAgent::pending.empty());
        net::NetAgent::respond(request, PB::Game::SkillSlotsSyncResp{});
        checkSlotsEqual(f.session.selectedCharacter.skillSlots, slotsFromRequest(request));
    }
    SUBCASE("upgrade in flight")
    {
        const auto before = f.skills.slotToLeaf();
        f.skills.upgradeLeaf(leaf, [](bool ok, const std::string&) { CHECK(ok); });
        REQUIRE(net::NetAgent::pending.size() == 1);
        const auto request = net::NetAgent::take();
        f.skills.clearSlot(slot);
        f.skills.changeProfession(1, blocked);
        CHECK(rejected == 1);
        CHECK(f.skills.slotToLeaf() == before);
        CHECK(net::NetAgent::pending.empty());
        net::NetAgent::respond(request, f.success(leaf));
        CHECK(f.skills.findLeaf(leaf)->level == 2);
    }
    CHECK_FALSE(f.skills.saving());
    CHECK(net::NetAgent::pending.empty());
}

TEST_CASE("Skill client uncertain profession change cannot be retried before authoritative selection")
{
    int calls = 0;
    int appearanceRefreshes = 0;
    Fixture f;
    f.context.eventDispatcher()->subscribe(game::GameEvent::ProfessionAppearanceChanged, &f,
                                           [&] { ++appearanceRefreshes; });
    const auto before = f.session.selectedCharacter.skillSlots;
    auto failed = [&](bool ok, std::string_view reason) {
        CHECK_FALSE(ok);
        CHECK_FALSE(reason.empty());
        ++calls;
    };
    f.skills.changeProfession(1, failed);
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto request = net::NetAgent::take();
    SUBCASE("timeout") { request.deliver(nullptr, net::NET_ERR_TIMEOUT); }
    SUBCASE("wrong profession")
    {
        PB::Game::ProfessionChangeResp invalid;
        invalid.set_profession_id(11);
        const auto character = makeCharacter(2001);
        for (const auto& slot : character.skill_slots())
            *invalid.add_slots() = slot;
        net::NetAgent::respond(request, invalid);
    }
    CHECK(calls == 1);
    CHECK_FALSE(f.skills.saving());
    CHECK(f.skills.resultUnknown());
    CHECK(appearanceRefreshes == 0);
    CHECK_FALSE(f.skills.saveMessage().empty());
    f.skills.changeProfession(1, failed);
    CHECK(calls == 2);
    f.skills.clearSlot(f.skills.slotBindings().front().slot);
    f.skills.retryDraft();
    CHECK(net::NetAgent::pending.empty());
    CHECK(f.skills.professionId() == 11);
    CHECK(appearanceRefreshes == 0);
    checkSlotsEqual(f.session.selectedCharacter.skillSlots, before);
    f.select(makeCharacter(2001, 1));
    CHECK_FALSE(f.skills.resultUnknown());
    CHECK(f.skills.professionId() == 1);
    CHECK(net::NetAgent::pending.empty());
}

TEST_CASE("Skill client serializes rapid slot changes and sends only the latest queued snapshot")
{
    Fixture f;
    const auto slots = f.skills.slotBindings();
    REQUIRE(slots.size() >= 3);
    const auto confirmed = f.session.selectedCharacter.skillSlots;
    f.skills.clearSlot(slots[0].slot);
    REQUIRE(net::NetAgent::pending.size() == 1);
    auto first = net::NetAgent::take();
    f.skills.clearSlot(slots[1].slot);
    f.skills.clearSlot(slots[2].slot);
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
    net::NetAgent::respond(first, response);
    CHECK(f.skills.saving());
    checkSlotsEqual(f.session.selectedCharacter.skillSlots, slotsFromRequest(first));
    net::NetAgent::respond(last, response);
    CHECK(net::NetAgent::pending.empty());
    CHECK_FALSE(f.skills.slotSaveState().pending);
    CHECK(f.skills.slotSaveState().saved);
    checkSlotsEqual(f.session.selectedCharacter.skillSlots, latest);
    checkSlotsEqual(f.session.characters.front().skillSlots, latest);
}

TEST_CASE("Skill client explicit rejection restores confirmed slots and stops queued edits")
{
    Fixture f;
    const auto confirmed = f.skills.slotToLeaf();
    const auto slots = f.skills.slotBindings();
    const auto authority = f.session.selectedCharacter.skillSlots;
    REQUIRE(slots.size() >= 2);
    f.skills.clearSlot(slots[0].slot);
    REQUIRE(net::NetAgent::pending.size() == 1);
    auto first = net::NetAgent::take();
    f.skills.clearSlot(slots[1].slot);
    REQUIRE(f.skills.slotToLeaf() != confirmed);
    PB::Game::SkillSlotsSyncResp response;
    response.set_code(1);
    net::NetAgent::respond(first, response);
    net::NetAgent::respond(first, PB::Game::SkillSlotsSyncResp{});
    CHECK(net::NetAgent::pending.empty());
    CHECK(f.skills.slotToLeaf() == confirmed);
    checkSlotsEqual(f.session.selectedCharacter.skillSlots, authority);
    CHECK_FALSE(f.skills.saving());
    CHECK_FALSE(f.skills.resultUnknown());
    CHECK_FALSE(f.skills.saveMessage().empty());
}

TEST_CASE("Skill client uncertain 1505 blocks writes and reconciles the latest draft after selection")
{
    Fixture f;
    const auto before = f.session.selectedCharacter.skillSlots;
    const auto slots = f.skills.slotBindings();
    REQUIRE(slots.size() >= 3);
    f.skills.clearSlot(slots[0].slot);
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto request = net::NetAgent::take();
    f.skills.clearSlot(slots[1].slot);
    const auto queued = f.skills.slotToLeaf();
    SUBCASE("timeout") { request.deliver(nullptr, net::NET_ERR_TIMEOUT); }
    SUBCASE("connection lost") { request.deliver(nullptr, net::NET_ERR_CONNECTION_LOST); }
    SUBCASE("truncated protobuf")
    {
        const std::string invalid(1, '\x08');
        request.deliver(&invalid, {});
    }
    net::NetAgent::respond(request, PB::Game::SkillSlotsSyncResp{});
    CHECK_FALSE(f.skills.saving());
    CHECK(f.skills.resultUnknown());
    CHECK_FALSE(f.skills.saveMessage().empty());
    CHECK(f.skills.slotToLeaf() == queued);
    checkSlotsEqual(f.session.selectedCharacter.skillSlots, before);
    f.skills.retryDraft();
    f.skills.clearSlot(slots[2].slot);
    const auto draft = f.skills.slotToLeaf();
    CHECK(draft != queued);
    CHECK(f.skills.resultUnknown());
    CHECK(net::NetAgent::pending.empty());

    f.skills.suspendSession();
    f.skills.suspendSession();
    f.receiveLogin();
    f.select(makeCharacter(2001));
    CHECK_FALSE(f.skills.resultUnknown());
    CHECK(f.skills.hasConflict());
    CHECK_FALSE(f.skills.saveMessage().empty());
    CHECK(f.skills.slotToLeaf() == draft);
    checkSlotsEqual(f.session.selectedCharacter.skillSlots, before);
    const auto original = f.skills.retryAction();
    REQUIRE(original.has_value());
    CHECK(original->kind == gameui::SkillSave::Kind::Slots);
    CHECK(f.skills.conflictAction() == original);
    f.skills.assignSlot(slots[2].slot, slots[2].leafId);
    const auto edited = f.skills.retryAction();
    REQUIRE(edited.has_value());
    CHECK(edited->kind == original->kind);
    CHECK(edited->operation != original->operation);
    CHECK(f.skills.conflictAction() == edited);
    CHECK(net::NetAgent::pending.empty());
    f.skills.retryDraft();
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto retry = net::NetAgent::take();
    const auto sent = slotsFromRequest(retry);
    REQUIRE(sent.size() == slots.size());
    CHECK(sent[0].leafId == 0);
    CHECK(sent[1].leafId == 0);
    CHECK(sent[2].leafId == slots[2].leafId);
    net::NetAgent::respond(request, PB::Game::SkillSlotsSyncResp{});
    CHECK(f.skills.saving());
    checkSlotsEqual(f.session.selectedCharacter.skillSlots, before);
    net::NetAgent::respond(retry, PB::Game::SkillSlotsSyncResp{});
    CHECK_FALSE(f.skills.saving());
    CHECK_FALSE(f.skills.hasConflict());
    checkSlotsEqual(f.session.selectedCharacter.skillSlots, sent);
    CHECK(net::NetAgent::pending.empty());
}

TEST_CASE("Skill client suspended slots reconcile only for the same character and profession")
{
    Fixture f;
    const auto slot = f.skills.slotBindings().front().slot;
    f.skills.clearSlot(slot);
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto stale = net::NetAgent::take();
    f.skills.suspendSession();
    auto character = makeCharacter(2001);
    bool conflict = false;
    SUBCASE("server already confirmed the edit") { character.mutable_skill_slots(0)->set_leaf_id(0); }
    SUBCASE("different confirmation can be accepted by discarding the draft") { conflict = true; }
    SUBCASE("different character") { character = makeCharacter(2002); }
    SUBCASE("different profession") { character = makeCharacter(2001, 1); }
    SUBCASE("explicit logout") { f.skills.resetSession(); }
    f.receiveLogin();
    f.select(character);
    net::NetAgent::respond(stale, PB::Game::SkillSlotsSyncResp{});
    CHECK_FALSE(f.skills.resultUnknown());
    CHECK(f.skills.hasConflict() == conflict);
    if (conflict)
    {
        CHECK(f.skills.leafInSlot(slot) == 0);
        f.skills.discardDraft();
    }
    CHECK_FALSE(f.skills.hasConflict());
    CHECK(f.skills.leafInSlot(slot) == character.skill_slots(0).leaf_id());
    CHECK(f.session.selectedCharacter.skillSlots.front().leafId == character.skill_slots(0).leaf_id());
    CHECK(net::NetAgent::pending.empty());
}

TEST_CASE("Skill client checks the live selection generation even before the next hydration")
{
    Fixture f;
    const auto identity = f.session.party.identity();
    f.skills.clearSlot(f.skills.slotBindings().front().slot);
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto stale = net::NetAgent::take();
    PB::Game::SelectCharacterResp response;
    *response.mutable_character() = makeCharacter(2001);
    response.mutable_inventory();
    REQUIRE(f.session.setSelectedFromSelectResp(response, 2001));
    REQUIRE_FALSE(f.session.party.matches(identity));
    const auto authority = f.session.selectedCharacter.skillSlots;
    net::NetAgent::respond(stale, PB::Game::SkillSlotsSyncResp{});
    checkSlotsEqual(f.session.selectedCharacter.skillSlots, authority);
    checkSlotsEqual(f.session.characters.front().skillSlots, authority);
    f.skills.hydrateFromCharacter(response.character());
    CHECK_FALSE(f.skills.saving());
    CHECK(f.skills.hasConflict());
    CHECK(net::NetAgent::pending.empty());
}

TEST_CASE("Skill client duplicate completion does not notify and detached observers leave saves active")
{
    int changes = 0;
    Fixture f;
    auto token = f.skills.observe([&] { ++changes; });
    const auto slots = f.skills.slotBindings();
    REQUIRE(slots.size() >= 2);
    const int before = changes;
    f.skills.clearSlot(slots[0].slot);
    CHECK(changes > before);
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto first = net::NetAgent::take();
    const int pending = changes;
    net::NetAgent::respond(first, PB::Game::SkillSlotsSyncResp{});
    CHECK(changes > pending);
    const int confirmed = changes;
    net::NetAgent::respond(first, PB::Game::SkillSlotsSyncResp{});
    CHECK(changes == confirmed);
    f.skills.clearSlot(slots[1].slot);
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto second = net::NetAgent::take();
    token.reset();
    const int detached = changes;
    net::NetAgent::respond(second, PB::Game::SkillSlotsSyncResp{});
    checkSlotsEqual(f.session.selectedCharacter.skillSlots, slotsFromRequest(second));
    f.resetSession();
    CHECK(changes == detached);
}

TEST_CASE("Skill client slot second failure restores first accepted snapshot and stale selection response is ignored")
{
    Fixture f;
    const auto slots = f.skills.slotBindings();
    REQUIRE(slots.size() >= 3);
    f.skills.clearSlot(slots[0].slot);
    const auto firstAccepted = f.skills.slotToLeaf();
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto first = net::NetAgent::take();
    f.skills.clearSlot(slots[1].slot);
    PB::Game::SkillSlotsSyncResp response;
    net::NetAgent::respond(first, response);
    REQUIRE(net::NetAgent::pending.size() == 1);
    auto second = net::NetAgent::take();
    PB::Game::SkillSlotsSyncResp rejected;
    rejected.set_code(1);
    net::NetAgent::respond(second, rejected);
    CHECK(f.skills.slotToLeaf() == firstAccepted);
    f.skills.clearSlot(slots[2].slot);
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto stale = net::NetAgent::take();
    f.select(makeCharacter(2002));
    const auto selected = f.skills.slotToLeaf();
    net::NetAgent::respond(stale, response);
    CHECK(f.session.selectedCharacter.characterID == 2002);
    CHECK(f.skills.slotToLeaf() == selected);
    CHECK(f.skills.slotSaveState().saved);
}

TEST_CASE("Skill client full empty slots persist and definitely unsent edits can be retried or discarded")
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
    bool delayed = false;
    SUBCASE("missing client") { net::NetAgent::unavailable = true; }
    SUBCASE("serialization failed") { net::NetAgent::synchronousFailure = true; }
    SUBCASE("transport reports not sent") { delayed = true; }
    const auto leaf = f.skills.listLeaves().front().leafId;
    f.skills.assignSlot(slots.front().slot, leaf);
    if (delayed)
    {
        REQUIRE(net::NetAgent::pending.size() == 1);
        net::NetAgent::take().deliver(nullptr, net::NET_ERR_NOT_SENT);
    }
    CHECK(f.skills.leafInSlot(slots.front().slot) == leaf);
    CHECK_FALSE(f.skills.saving());
    CHECK_FALSE(f.skills.resultUnknown());
    CHECK_FALSE(f.skills.saveMessage().empty());
    checkSlotsEqual(f.session.selectedCharacter.skillSlots, empty);
    CHECK(net::NetAgent::pending.empty());
    net::NetAgent::unavailable = false;
    net::NetAgent::synchronousFailure = false;
    f.skills.retryDraft();
    REQUIRE(net::NetAgent::pending.size() == 1);
    const auto retry = net::NetAgent::take();
    const auto edited = slotsFromRequest(retry);
    REQUIRE(edited.size() == slots.size());
    CHECK(edited.front().leafId == leaf);
    net::NetAgent::respond(retry, response);
    checkSlotsEqual(f.session.selectedCharacter.skillSlots, edited);
    net::NetAgent::unavailable = true;
    f.skills.clearSlot(slots.front().slot);
    CHECK(f.skills.slotToLeaf().empty());
    net::NetAgent::unavailable = false;
    f.skills.discardDraft();
    CHECK(f.skills.leafInSlot(slots.front().slot) == leaf);
    CHECK(net::NetAgent::pending.empty());
}
