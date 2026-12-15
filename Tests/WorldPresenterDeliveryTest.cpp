#include "doctest/doctest.h"
#include "mugen/render/battle/WorldPresenter.h"

#ifdef RUNTIME_IN_AXMOL

#include "../TestsHeadless/support/SyntheticPresentationWorld.h"
#include "support/SyntheticPresentationFixture.h"
#include "2d/FontAtlas.h"
#include "2d/FontAtlasCache.h"
#include "2d/FontFNT.h"
#include "mugen/render/spine/SpineSkeletonCache.h"
#include "mugen/sim/Systems.h"
#include "ui/battle/BattlePresentation.h"

#include <memory>
#include <functional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace
{
using mugen::PresentationStatus;
using gameui::PresentationAck;

class ScopedAvatarCleanup
{
public:
    explicit ScopedAvatarCleanup(mugen::AvatarPresenter& owner, bool purgeUnused = false)
        : m_owner(owner), m_purgeUnused(purgeUnused)
    {}
    ~ScopedAvatarCleanup()
    {
        m_owner.clear();
        if (m_purgeUnused)
            mugen::SpineSkeletonCache::getInstance()->purgeUnused();
    }

private:
    mugen::AvatarPresenter& m_owner;
    bool m_purgeUnused;
};

class DeliveryFixture
{
public:
    explicit DeliveryFixture(const std::function<void(DeliveryFixture&)>& afterSetup = {})
    {
        REQUIRE(mugen::test::ensurePresentationGraphics());
        m_resources.arm();
        mugen::test::installPresentationResources(m_vfs);
        REQUIRE(mugen::test::loadSyntheticConfigArchive());
        const auto avatarBytes = mugen::test::serializeAvatarArchive(mugen::test::syntheticPresentationAvatarArchive());
        REQUIRE_FALSE(avatarBytes.empty());
        m_vfs.putBytes("/mugen/config/q06_delivery_avatar.bin", avatarBytes);
        REQUIRE(mugen::AvatarAssetCache::getInstance()->load("/mugen/config/q06_delivery_avatar.bin"));
        REQUIRE(mugen::test::initEmptyPresentationWorld(m_world));
        m_vfs.put("/mugen/map/room_a.layer", mugen::test::layerJson("room_a", 800, 480));
        m_vfs.put("/mugen/map/room_b.layer", mugen::test::layerJson("room_b", 640, 480));
        auto* root = ax::Node::create();
        root->retain();
        m_root.reset(root);
        m_presenter = std::make_unique<mugen::WorldPresenter>(*root);
        auto* overlay = root->getChildByName("world")->getChildByName("overlay");
        for (auto* child : overlay->getChildren())
            if (auto* label = dynamic_cast<ax::Label*>(child))
                m_resources.holdFont(*label->getFontAtlas());
        if (afterSetup)
            afterSetup(*this);
    }

    ~DeliveryFixture()
    {
        m_presenter.reset();
        m_root.reset();
        // 节点析构和回调令牌先于原 Config/Avatar 存储恢复，REQUIRE 中止也遵守此顺序。
        m_pool.clear();
        m_resources.quiesce();
    }

    mugen::WorldPresenter& presenter() { return *m_presenter; }
    mugen::sim::World& world() { return m_world; }
    ax::Node& root() { return *m_root; }
    mugen::test::IsolatedPresentationVfs& vfs() { return m_vfs; }

    void enter(std::string key, int32_t room, uint64_t entered, uint64_t frame)
    {
        mugen::test::setMapIdentity(m_world, std::move(key), room, entered);
        mugen::test::setWorldFrame(m_world, frame);
    }

    PresentationStatus present()
    {
        ax::AutoreleasePool frame("Q06Delivery.live");
        return m_presenter->present(m_world, 1.0f, 0.0f);
    }

    PresentationStatus deliver(const std::vector<mugen::sim::PresentationEvent>& events = {})
    {
        ax::AutoreleasePool frame("Q06Delivery.present");
        return m_presenter->presentEvents(events, m_world, 1.0f, 0.0f);
    }

    PresentationAck renderBattle(gameui::BattlePresentation& battle,
                                const std::vector<mugen::sim::PresentationEvent>& events)
    {
        ax::AutoreleasePool frame("BattleDelivery.present");
        const auto ack = battle.present(*m_presenter, events, m_world, 1.0f, 0.0f);
        const auto delivery = battle.delivery();
        CHECK(delivery.ack == ack);
        CHECK(delivery.frame == m_world.frame());
        CHECK(delivery.map == mugen::sim::view::readMapPresentation(m_world));
        return ack;
    }

    void finishBattle(gameui::BattlePresentation& battle, const std::vector<mugen::sim::PresentationEvent>& events)
    {
        mugen::test::finishPresentationLoads([&] {
            const auto ack = renderBattle(battle, events);
            REQUIRE(ack != PresentationAck::Failed);
            if (ack == PresentationAck::Preparing)
            {
                CHECK(battle.frozen());
                CHECK(presenter().takeTextBatch().empty());
            }
            return ack == PresentationAck::Presented;
        });
        REQUIRE(battle.delivery().ack == PresentationAck::Presented);
    }

    void complete(const std::vector<mugen::sim::PresentationEvent>& events = {})
    {
        mugen::test::finishPresentationLoads([&] {
            const auto status = deliver(events);
            REQUIRE(status != PresentationStatus::Failed);
            if (status == PresentationStatus::Preparing)
                CHECK(presenter().takeTextBatch().empty());
            return status == PresentationStatus::Presented;
        });
        REQUIRE(presenter().lastDelivery() == PresentationStatus::Presented);
    }

private:
    struct ReleaseNode
    {
        void operator()(ax::Node* node) const { node->release(); }
    };
    mugen::test::IsolatedPresentationVfs m_vfs;
    mugen::test::ScopedPresentationSingletons m_singletons;
    // 析构顺序：角色/根/帧池 → 管线与字体 → 单例 → VFS。构造抛出也相同。
    mugen::test::ScopedPresentationResources m_resources;
    ax::AutoreleasePool m_pool;
    mugen::sim::World m_world;
    std::unique_ptr<ax::Node, ReleaseNode> m_root;
    std::unique_ptr<mugen::WorldPresenter> m_presenter;
};

mugen::sim::PresentationEvent tip(uint64_t frame, int32_t id, uint64_t seq = 0)
{
    mugen::sim::PresentationEvent event;
    event.frame = frame;
    event.seq = seq;
    event.payload = mugen::sim::FightTip{id};
    return event;
}

void expectTip(mugen::WorldPresenter& presenter, int32_t id)
{
    auto text = presenter.takeTextBatch();
    REQUIRE(text.size() == 1);
    REQUIRE(std::holds_alternative<mugen::sim::FightTip>(text.front().payload));
    CHECK(std::get<mugen::sim::FightTip>(text.front().payload).fightTipsId == id);
}

void giveAsyncAppearance(DeliveryFixture& fixture, mugen::Entity role)
{
    mugen::FashionAppearance appearance;
    appearance.roleId = mugen::test::kDeliveryRoleId;
    REQUIRE(fixture.presenter().setEntityAppearance(role, appearance));
}

void loadAvatarArchive(DeliveryFixture& fixture, const mugen::AvatarAssetArchive& archive)
{
    const auto bytes = mugen::test::serializeAvatarArchive(archive);
    REQUIRE_FALSE(bytes.empty());
    fixture.vfs().putBytes("/mugen/config/q06_delivery_avatar.bin", bytes);
    REQUIRE(mugen::AvatarAssetCache::getInstance()->load("/mugen/config/q06_delivery_avatar.bin"));
}

mugen::AvatarDesc syntheticBodyDesc()
{
    mugen::AvatarDesc desc;
    desc.skeleton = mugen::test::kDeliverySkeleton;
    desc.atlases = {mugen::test::kDeliveryAtlas};
    desc.motionFile = mugen::test::kDeliveryMotion;
    return desc;
}
}  // namespace

TEST_SUITE("WorldPresenter.Delivery")
{
TEST_CASE("BattlePresentation first reveal and same-map zero-step correction deliver only the current branch")
{
    DeliveryFixture fixture;
    auto& presenter = fixture.presenter();
    gameui::BattlePresentation battle;
    battle.reset();
    fixture.enter("room_a", 1, 0, 1);
    const auto role = mugen::test::addPresentationRole(fixture.world());
    giveAsyncAppearance(fixture, role);
    const std::vector first{tip(1, 101, 1)};
    REQUIRE(fixture.renderBattle(battle, first) == PresentationAck::Preparing);
    CHECK(battle.frozen());
    CHECK_FALSE(presenter.publishedIdentity());
    CHECK(presenter.takeTextBatch().empty());
    fixture.finishBattle(battle, first);
    const auto initial = battle.delivery();
    REQUIRE(initial.awaitingReveal);
    CHECK(battle.frozen());
    battle.reveal(initial.batch);
    CHECK_FALSE(battle.frozen());
    expectTip(presenter, 101);
    auto* map = mugen::test::publishedMapNode(fixture.root());
    REQUIRE(map);
    auto* body = mugen::test::presentationBody(*map);
    REQUIRE(body);
    const auto revision = presenter.publishedRevision();

    fixture.enter("room_a", 2, 10, 12);
    const std::vector abandoned{tip(12, 102, 2)};
    REQUIRE(fixture.renderBattle(battle, abandoned) == PresentationAck::Preparing);
    const auto old = battle.delivery();
    REQUIRE(fixture.renderBattle(battle, abandoned) == PresentationAck::Preparing);
    CHECK(battle.delivery().candidate == old.candidate);
    CHECK(battle.frozen());
    CHECK(presenter.takeTextBatch().empty());
    battle.invalidate(presenter);
    CHECK_FALSE(presenter.hasPending());
    gameui::LocalPresentationBatch corrected;
    auto& queue = fixture.world().ecs().singleton<mugen::sim::PresentationEvents>().events;
    queue = {tip(10, 103, 1), tip(12, 104, 2), tip(13, 105, 3)};
    corrected.collect(fixture.world());
    REQUIRE(fixture.renderBattle(battle, corrected.events()) == PresentationAck::Preparing);
    corrected.consumeIfPresented(battle.delivery().ack);
    REQUIRE(corrected.events().size() == 3);
    CHECK(battle.delivery().scene == initial.scene);
    CHECK(battle.delivery().branch != old.branch);
    CHECK(battle.delivery().candidate != old.candidate);
    CHECK_FALSE(battle.retry(presenter, old.candidate));
    CHECK(presenter.publishedRevision() == revision);
    CHECK(mugen::test::presentationBody(*map) == body);
    fixture.finishBattle(battle, corrected.events());
    const auto committed = battle.delivery();
    corrected.consumeIfPresented(committed.ack);
    CHECK(corrected.events().empty());
    CHECK(committed.batch != initial.batch);
    CHECK(presenter.publishedRevision() == revision + 1);
    CHECK(mugen::test::publishedMapNode(fixture.root()) == map);
    CHECK(mugen::test::presentationBody(*map) != body);
    REQUIRE(fixture.renderBattle(battle, corrected.events()) == PresentationAck::Presented);
    const auto latest = battle.delivery();
    CHECK(latest.map == committed.map);
    CHECK(latest.frame == committed.frame);
    CHECK(latest.batch != committed.batch);
    battle.reveal(initial.batch);
    CHECK(battle.frozen());
    battle.reveal(committed.batch);
    CHECK(battle.frozen());
    battle.reveal(latest.batch);
    CHECK_FALSE(battle.frozen());
    expectTip(presenter, 104);
    battle.reveal(latest.batch);
    REQUIRE(fixture.renderBattle(battle, corrected.events()) == PresentationAck::Presented);
    CHECK(presenter.takeTextBatch().empty());
    mugen::test::setWorldFrame(fixture.world(), 13);
    REQUIRE(fixture.renderBattle(battle, {tip(13, 106, 4)}) == PresentationAck::Presented);
    CHECK(battle.delivery().batch != latest.batch);
    CHECK(presenter.publishedRevision() == revision + 1);
    expectTip(presenter, 106);
}

TEST_CASE("BattlePresentation missing map retains publication until one explicit current-candidate retry")
{
    DeliveryFixture fixture;
    auto& presenter = fixture.presenter();
    gameui::BattlePresentation battle;
    battle.reset();
    fixture.enter("room_a", 1, 0, 1);
    REQUIRE(fixture.renderBattle(battle, {}) == PresentationAck::Presented);
    const auto previous = battle.delivery();
    battle.reveal(previous.batch);
    auto* map = mugen::test::publishedMapNode(fixture.root());
    REQUIRE(map);
    const auto revision = presenter.publishedRevision();
    const auto epoch = presenter.textEpoch();
    fixture.enter("absent", 2, 10, 12);
    gameui::LocalPresentationBatch batch;
    fixture.world().ecs().singleton<mugen::sim::PresentationEvents>().events = {tip(11, 201, 1), tip(12, 202, 2)};
    batch.collect(fixture.world());
    REQUIRE(fixture.renderBattle(battle, batch.events()) == PresentationAck::Failed);
    const auto failed = battle.delivery();
    batch.consumeIfPresented(failed.ack);
    REQUIRE(batch.events().size() == 2);
    CHECK(failed.mapFailure);
    REQUIRE(failed.retryable);
    CHECK(battle.frozen());
    CHECK_FALSE(battle.retry(presenter, previous.candidate));
    fixture.vfs().put("/mugen/map/absent.layer", mugen::test::layerJson("absent", 640, 480));
    REQUIRE(fixture.renderBattle(battle, batch.events()) == PresentationAck::Failed);
    CHECK(battle.delivery().candidate == failed.candidate);
    CHECK(mugen::test::publishedMapNode(fixture.root()) == map);
    CHECK(presenter.publishedRevision() == revision);
    CHECK(presenter.textEpoch() == epoch);
    CHECK(presenter.takeTextBatch().empty());
    REQUIRE(battle.retry(presenter, failed.candidate));
    CHECK_FALSE(battle.retry(presenter, failed.candidate));
    REQUIRE(fixture.renderBattle(battle, batch.events()) == PresentationAck::Presented);
    const auto rebuilt = battle.delivery();
    batch.consumeIfPresented(rebuilt.ack);
    CHECK(batch.events().empty());
    CHECK(rebuilt.candidate != failed.candidate);
    CHECK(presenter.publishedRevision() == revision + 1);
    CHECK(mugen::test::publishedMapNode(fixture.root()) != map);
    CHECK(presenter.publishedMapKey() == "absent");
    CHECK(battle.frozen());
    battle.reveal(rebuilt.batch);
    CHECK_FALSE(battle.frozen());
    const auto text = presenter.takeTextBatch();
    REQUIRE(text.size() == 2);
    CHECK(std::get<mugen::sim::FightTip>(text[0].payload).fightTipsId == 201);
    CHECK(std::get<mugen::sim::FightTip>(text[1].payload).fightTipsId == 202);
    battle.reveal(rebuilt.batch);
    REQUIRE(fixture.renderBattle(battle, batch.events()) == PresentationAck::Presented);
    CHECK(presenter.takeTextBatch().empty());
}

TEST_CASE("BattlePresentation second map failure exhausts retry and reset rejects the previous scene")
{
    DeliveryFixture fixture;
    auto& presenter = fixture.presenter();
    gameui::BattlePresentation battle;
    battle.reset();
    fixture.enter("missing", 1, 0, 1);
    const std::vector batch{tip(1, 301, 1)};
    REQUIRE(fixture.renderBattle(battle, batch) == PresentationAck::Failed);
    const auto first = battle.delivery();
    REQUIRE(battle.retry(presenter, first.candidate));
    REQUIRE(fixture.renderBattle(battle, batch) == PresentationAck::Failed);
    const auto second = battle.delivery();
    CHECK(second.candidate != first.candidate);
    CHECK_FALSE(second.retryable);
    CHECK_FALSE(battle.retry(presenter, second.candidate));
    CHECK_FALSE(presenter.publishedIdentity());
    CHECK(presenter.takeTextBatch().empty());
    battle.invalidate(presenter);
    CHECK_FALSE(battle.retry(presenter, second.candidate));
    REQUIRE(fixture.renderBattle(battle, batch) == PresentationAck::Failed);
    CHECK(battle.delivery().branch != second.branch);
    CHECK(battle.delivery().candidate != second.candidate);
    CHECK_FALSE(battle.delivery().retryable);
    battle.reset();
    REQUIRE(fixture.renderBattle(battle, batch) == PresentationAck::Failed);
    CHECK(battle.delivery().scene != first.scene);
    CHECK(battle.delivery().retryable);
    CHECK_FALSE(battle.retry(presenter, first.candidate));
    CHECK(battle.frozen());
}

TEST_CASE("BattlePresentation invalid role resources cannot use map retry or publish pending text")
{
    DeliveryFixture fixture;
    auto& presenter = fixture.presenter();
    gameui::BattlePresentation battle;
    battle.reset();
    fixture.enter("room_a", 1, 0, 1);
    REQUIRE(fixture.renderBattle(battle, {}) == PresentationAck::Presented);
    battle.reveal(battle.delivery().batch);
    const auto revision = presenter.publishedRevision();
    const auto role = mugen::test::addPresentationRole(fixture.world());
    giveAsyncAppearance(fixture, role);
    REQUIRE(fixture.vfs().backend().removeFile("mugen/spine/q06_delivery/body.json") == vfs::Error::OK);
    fixture.enter("room_b", 2, 10, 12);
    const std::vector events{tip(12, 401, 1)};
    REQUIRE(fixture.renderBattle(battle, events) == PresentationAck::Failed);
    REQUIRE(presenter.pendingFailed());
    const auto failed = battle.delivery();
    CHECK_FALSE(failed.mapFailure);
    CHECK_FALSE(failed.retryable);
    CHECK_FALSE(battle.retry(presenter, failed.candidate));
    mugen::test::installPresentationBody(fixture.vfs());
    REQUIRE(fixture.renderBattle(battle, events) == PresentationAck::Failed);
    CHECK(battle.frozen());
    CHECK(presenter.publishedMapKey() == "room_a");
    CHECK(presenter.publishedRevision() == revision);
    CHECK(presenter.takeTextBatch().empty());
}

TEST_CASE("empty identity is exactly Preparing with a valid overhead package")
{
    DeliveryFixture fixture;
    REQUIRE(fixture.deliver({tip(0, 1)}) == PresentationStatus::Preparing);
    CHECK(fixture.presenter().lastDelivery() == PresentationStatus::Preparing);
    CHECK_FALSE(fixture.presenter().hasPublishedMap());
    CHECK_FALSE(fixture.presenter().pendingFailed());
    CHECK_FALSE(fixture.presenter().presentationReady());
    CHECK(fixture.presenter().takeTextBatch().empty());
    CHECK(fixture.presenter().publishedRevision() == 0);
}

TEST_CASE("loadMap stages before teardown and a miss retains the published tree")
{
    DeliveryFixture fixture;
    auto& presenter = fixture.presenter();
    presenter.loadMap("missing");
    CHECK_FALSE(presenter.hasPublishedMap());
    presenter.loadMap("room_a");
    auto* map = mugen::test::publishedMapNode(fixture.root());
    REQUIRE(map);
    auto* entity = mugen::LayerRuntimeLoader::findLayer(*map, "entity");
    REQUIRE(entity);
    presenter.loadMap("missing");
    CHECK(presenter.publishedMapKey() == "room_a");
    CHECK(mugen::test::publishedMapNode(fixture.root()) == map);
    CHECK(mugen::LayerRuntimeLoader::findLayer(*map, "entity") == entity);
    presenter.loadMap("room_a");
    CHECK(mugen::test::publishedMapNode(fixture.root()) == map);
    CHECK_FALSE(presenter.publishedIdentity());
    CHECK_FALSE(presenter.presentationReady());
}

TEST_CASE("positive acknowledgement P12 same-key replacement and transient map retry")
{
    DeliveryFixture fixture;
    auto& presenter = fixture.presenter();
    presenter.loadMap("room_a");
    auto* mapA = mugen::test::publishedMapNode(fixture.root());
    REQUIRE(mapA);
    const auto epoch = presenter.textEpoch();
    fixture.enter("room_a", 1, 0, 0);
    REQUIRE(fixture.deliver({tip(0, 7)}) == PresentationStatus::Presented);
    REQUIRE(presenter.publishedIdentity());
    CHECK(presenter.publishedIdentity()->roomId == 1);
    CHECK(presenter.publishedRevision() == 1);
    CHECK(presenter.textEpoch() == epoch + 1);
    CHECK(presenter.presentationReady());
    expectTip(presenter, 7);

    fixture.enter("room_a", 2, 10, 12);
    REQUIRE(fixture.deliver({tip(10, 8), tip(12, 9), tip(13, 10)}) == PresentationStatus::Presented);
    CHECK(mugen::test::publishedMapNode(fixture.root()) == mapA);
    CHECK(presenter.publishedIdentity()->roomId == 2);
    expectTip(presenter, 9);
    const auto revision = presenter.publishedRevision();
    const auto retainedEpoch = presenter.textEpoch();

    fixture.enter("gone", 3, 20, 21);
    const std::vector batch{tip(21, 11)};
    REQUIRE(fixture.deliver(batch) == PresentationStatus::Failed);
    REQUIRE(presenter.hasPending());
    CHECK_FALSE(presenter.pendingFailed());
    CHECK(presenter.publishedMapKey() == "room_a");
    CHECK(mugen::test::publishedMapNode(fixture.root()) == mapA);
    CHECK(presenter.publishedRevision() == revision);
    CHECK(presenter.textEpoch() == retainedEpoch);
    CHECK(presenter.takeTextBatch().empty());
    REQUIRE(fixture.deliver(batch) == PresentationStatus::Failed);
    fixture.vfs().put("/mugen/map/gone.layer", mugen::test::layerJson("gone", 400, 300));
    REQUIRE(fixture.deliver(batch) == PresentationStatus::Presented);
    CHECK(presenter.publishedMapKey() == "gone");
    CHECK(mugen::test::publishedMapNode(fixture.root()) != mapA);
    CHECK(presenter.publishedRevision() == revision + 1);
    expectTip(presenter, 11);
    REQUIRE(fixture.deliver() == PresentationStatus::Presented);
    CHECK(presenter.takeTextBatch().empty());
}

TEST_CASE("pet intent survives a rootless map prepare failure and materializes after owner eligibility")
{
    DeliveryFixture fixture;
    auto& presenter = fixture.presenter();
    const auto role = mugen::test::addPresentationRole(fixture.world());
    fixture.enter("missing", 1, 0, 1);
    REQUIRE(fixture.deliver() == PresentationStatus::Failed);
    REQUIRE(presenter.hasPending());
    CHECK_FALSE(presenter.pendingFailed());
    // 发布和候选都没有 entity 层，登记只能保留意图。
    presenter.setEntityPet(role, mugen::test::kDeliveryPetId);
    REQUIRE(fixture.deliver() == PresentationStatus::Failed);
    CHECK_FALSE(presenter.publishedIdentity());
    fixture.vfs().put("/mugen/map/missing.layer", mugen::test::layerJson("missing", 800, 480));
    REQUIRE(fixture.deliver() == PresentationStatus::Presented);
    auto* map = mugen::test::publishedMapNode(fixture.root());
    REQUIRE(map);
    auto* entity = mugen::LayerRuntimeLoader::findLayer(*map, "entity");
    REQUIRE(entity);
    auto* tier = entity->getChildByName("tier_2");
    REQUIRE(tier);
    size_t pets = 0;
    for (auto* child : tier->getChildren())
        if (dynamic_cast<mugen::MgSkeletonAnimation*>(child))
            ++pets;
    CHECK(pets == 1);
    presenter.clearEntityPet(role);
    CHECK(tier->getChildrenCount() == 3);
    mugen::SpineSkeletonCache::getInstance()->purgeUnused();
}

TEST_CASE("missing motion archive produces sticky Failed until an explicit appearance request")
{
    DeliveryFixture fixture;
    auto& presenter = fixture.presenter();
    loadAvatarArchive(fixture, {});
    const auto role = mugen::test::addPresentationRole(fixture.world());
    fixture.enter("room_a", 1, 0, 1);
    const std::vector batch{tip(1, 61)};
    REQUIRE(fixture.deliver(batch) == PresentationStatus::Failed);
    REQUIRE(presenter.pendingFailed());
    CHECK_FALSE(presenter.publishedIdentity());
    CHECK(presenter.takeTextBatch().empty());
    loadAvatarArchive(fixture, mugen::test::syntheticPresentationAvatarArchive());
    REQUIRE(fixture.deliver(batch) == PresentationStatus::Failed);
    giveAsyncAppearance(fixture, role);
    REQUIRE(fixture.deliver(batch) == PresentationStatus::Preparing);
    fixture.complete(batch);
    expectTip(presenter, 61);
}

TEST_CASE("rejected initial look and null direct Spine factory are settled ordinary role failures")
{
    SUBCASE("initial appearance resolver rejection resets on a valid new request")
    {
        DeliveryFixture fixture;
        const auto role = mugen::test::addPresentationRole(fixture.world());
        mugen::FashionAppearance rejected;
        rejected.roleId = 919999;
        REQUIRE(fixture.presenter().setEntityAppearance(role, rejected));
        fixture.enter("room_a", 1, 0, 1);
        REQUIRE(fixture.deliver() == PresentationStatus::Failed);
        REQUIRE(fixture.presenter().pendingFailed());
        REQUIRE(fixture.deliver() == PresentationStatus::Failed);
        giveAsyncAppearance(fixture, role);
        REQUIRE(fixture.deliver() == PresentationStatus::Preparing);
        fixture.complete();
        CHECK(fixture.presenter().presentationReady());
    }
    SUBCASE("direct Spine null is Failed rather than endless Preparing")
    {
        DeliveryFixture fixture;
        const auto role = mugen::test::addPresentationRole(fixture.world());
        fixture.world().ecs().get<mugen::sim::MotionStateComponent>(role).motionFile.clear();
        REQUIRE(fixture.vfs().backend().removeFile("mugen/spine/q06_delivery/body.json") == vfs::Error::OK);
        fixture.enter("room_a", 1, 0, 1);
        REQUIRE(fixture.deliver() == PresentationStatus::Failed);
        REQUIRE(fixture.presenter().pendingFailed());
        mugen::test::installPresentationBody(fixture.vfs());
        REQUIRE(fixture.deliver() == PresentationStatus::Failed);
        fixture.enter("room_a", 2, 2, 3);
        REQUIRE(fixture.deliver() == PresentationStatus::Presented);
        mugen::SpineSkeletonCache::getInstance()->purgeUnused();
    }
}

TEST_CASE("current atlas swap failure remains observable with an old body and retries a new request")
{
    DeliveryFixture fixture;
    ax::AutoreleasePool pool;
    auto* parent = ax::Node::create();
    mugen::SpineBody body(parent, syntheticBodyDesc(), mugen::AvatarLoadMode::kAsyncExclusive);
    bool settled = false;
    body.load([&] { settled = true; });
    mugen::test::finishPresentationLoads([&] { return settled; });
    REQUIRE(body.currentLookReady());
    auto* originalBody = body.node();
    body.setLook({"/mugen/spine/q06_delivery/missing.atlas"}, "");
    CHECK_FALSE(body.hasSettledFailure());
    mugen::test::finishPresentationLoads([&] { return body.hasSettledFailure(); });
    CHECK(body.node() == originalBody);
    CHECK_FALSE(body.currentLookReady());
    fixture.vfs().put("/mugen/spine/q06_delivery/missing.atlas",
        "body.png\nsize: 1,1\nformat: RGBA8888\nfilter: Nearest,Nearest\nrepeat: none\n"
        "body\n  rotate: false\n  xy: 0,0\n  size: 1,1\n  orig: 1,1\n  offset: 0,0\n  index: -1\n");
    body.setLook({"/mugen/spine/q06_delivery/missing.atlas"}, "");
    CHECK_FALSE(body.hasSettledFailure());
    mugen::test::finishPresentationLoads([&] { return body.currentLookReady(); });
    CHECK(body.node() == originalBody);
    CHECK_FALSE(body.hasSettledFailure());
}

TEST_CASE("requested skin rejection is terminal for initial and existing bodies and clears on new look")
{
    DeliveryFixture fixture;
    ax::AutoreleasePool pool;
    auto* parent = ax::Node::create();
    auto desc = syntheticBodyDesc();
    desc.skin = "missing-skin";
    mugen::SpineBody body(parent, desc, mugen::AvatarLoadMode::kAsyncExclusive);
    bool settled = false;
    body.load([&] { settled = true; });
    mugen::test::finishPresentationLoads([&] { return settled; });
    REQUIRE(body.isReady());
    CHECK(body.hasSettledFailure());
    CHECK_FALSE(body.currentLookReady());
    auto* originalBody = body.node();
    body.setLook(desc.atlases, "default");
    REQUIRE(body.currentLookReady());
    CHECK_FALSE(body.hasSettledFailure());
    body.setLook(desc.atlases, "missing-skin");
    CHECK(body.hasSettledFailure());
    CHECK_FALSE(body.currentLookReady());
    CHECK(body.node() == originalBody);
    body.setLook(desc.atlases, "default");
    CHECK(body.currentLookReady());
    CHECK_FALSE(body.hasSettledFailure());
}

TEST_CASE("current skin failure reaches the real presenter Failed status and recovers on a new look")
{
    DeliveryFixture fixture;
    auto& presenter = fixture.presenter();
    const auto role = mugen::test::addPresentationRole(fixture.world());
    giveAsyncAppearance(fixture, role);
    fixture.enter("room_a", 1, 0, 1);
    REQUIRE(fixture.deliver() == PresentationStatus::Preparing);
    fixture.complete();
    const auto revision = presenter.publishedRevision();
    auto* map = mugen::test::publishedMapNode(fixture.root());
    REQUIRE(map);
    auto* body = mugen::test::presentationBody(*map);
    REQUIRE(body);
    auto config = mugen::test::syntheticPresentationConfigArchive();
    auto missingSkin = config.res_fashion.front();
    missingSkin.id = 910004;
    missingSkin.skinName = std::string("missing-skin");
    config.res_fashion.push_back(missingSkin);
    REQUIRE(mugen::conf::Config::instance().loadBytes(mugen::test::serializeConfigArchive(config)));
    mugen::FashionAppearance rejected;
    rejected.roleId = mugen::test::kDeliveryRoleId;
    rejected.baseFashion[mugen::FashionPosition::kBody] = 910004;
    REQUIRE(presenter.setEntityAppearance(role, rejected));
    const std::vector batch{tip(1, 62)};
    REQUIRE(fixture.deliver(batch) == PresentationStatus::Failed);
    REQUIRE(fixture.deliver(batch) == PresentationStatus::Failed);
    CHECK(presenter.takeTextBatch().empty());
    CHECK(presenter.publishedRevision() == revision);
    CHECK(mugen::test::presentationBody(*map) == body);
    giveAsyncAppearance(fixture, role);
    REQUIRE(fixture.deliver(batch) == PresentationStatus::Presented);
    CHECK(presenter.publishedRevision() == revision);
    expectTip(presenter, 62);
}

TEST_CASE("fixture constructor unwind quiesces actual worker and texture completions before restore")
{
    const auto originalConfigLoaded = mugen::conf::Config::instance().loaded();
    const auto originalAvatarLoaded = mugen::AvatarAssetCache::getInstance()->isLoaded();
    auto* originalMotion = mugen::AvatarAssetCache::getInstance()->getMotionMap(mugen::test::kDeliveryMotion);
    auto* originalVfs = mugen::io::vfs();
    REQUIRE(mugen::SpineBody::pendingResourceRequests() == 0);
    bool caught = false;
    try
    {
        DeliveryFixture fixture([](DeliveryFixture& fixture) {
            const auto role = mugen::test::addPresentationRole(fixture.world());
            giveAsyncAppearance(fixture, role);
            fixture.enter("room_a", 1, 0, 1);
            REQUIRE(fixture.deliver() == PresentationStatus::Preparing);
            REQUIRE(mugen::SpineBody::pendingResourceRequests() > 0);
            throw std::runtime_error("Q06Delivery constructor unwind");
        });
    }
    catch (const std::runtime_error&)
    {
        caught = true;
    }
    REQUIRE(caught);
    CHECK(mugen::SpineBody::pendingResourceRequests() == 0);
    CHECK(mugen::io::vfs() == originalVfs);
    CHECK(mugen::conf::Config::instance().loaded() == originalConfigLoaded);
    CHECK(mugen::AvatarAssetCache::getInstance()->isLoaded() == originalAvatarLoaded);
    CHECK(mugen::AvatarAssetCache::getInstance()->getMotionMap(mugen::test::kDeliveryMotion) == originalMotion);
    CHECK(fairygui::UIPackage::getByName("Screen_Battle") == nullptr);
}

TEST_CASE("prewarmed effects survive first same-key adoption and retire on the next room transfer")
{
    DeliveryFixture fixture;
    auto archive = mugen::test::syntheticPresentationConfigArchive();
    mugen::conf::battle::EffectDef effect;
    effect.id = 910011;
    effect.resSpineId = mugen::test::kDeliverySpineId;
    effect.preloadCount = 2;
    archive.battle_effect.push_back(effect);
    archive.battle_role.front().deathEffectId = effect.id;
    mugen::conf::RoomConfig room;
    room.id = 1;
    room.mapKey = "room_a";
    room.monsterIds = {mugen::test::kDeliveryRoleId};
    archive.room.push_back(room);
    REQUIRE(mugen::conf::Config::instance().loadBytes(mugen::test::serializeConfigArchive(archive)));

    auto& presenter = fixture.presenter();
    presenter.loadMap(room.mapKey);
    mugen::sim::WorldSetup setup;
    setup.roomId = room.id;
    // 预热节点持有共享骨架，显式换装的异步角色使用独占骨架。
    const auto data = mugen::SpineSkeletonCache::getInstance()->getOrCreate(effect.resSpineId);
    REQUIRE(data);
    const auto baseline = data.use_count();
    const auto prewarm = [&] {
        ax::AutoreleasePool frame("Q06Delivery.prewarm");
        presenter.prewarmEffects(setup);
    };
    prewarm();
    const auto warmed = data.use_count();
    REQUIRE(warmed > baseline);

    giveAsyncAppearance(fixture, mugen::test::addPresentationRole(fixture.world()));
    fixture.enter(room.mapKey, room.id, 0, 1);
    REQUIRE(fixture.deliver() == PresentationStatus::Preparing);
    presenter.resetPortalDeniedPresentation();
    REQUIRE(data.use_count() == warmed);
    fixture.complete();
    REQUIRE(data.use_count() == warmed);
    prewarm();
    CHECK(data.use_count() == warmed);

    fixture.enter(room.mapKey, 2, 10, 12);
    REQUIRE(fixture.deliver() == PresentationStatus::Preparing);
    CHECK(data.use_count() == warmed);
    fixture.complete();
    CHECK(data.use_count() == baseline);
}

TEST_CASE("ordinary Role async completion gates preload adoption and same-key commit after pool drain")
{
    DeliveryFixture fixture;
    auto& presenter = fixture.presenter();
    presenter.loadMap("room_a");
    auto* mapA = mugen::test::publishedMapNode(fixture.root());
    const auto role = mugen::test::addPresentationRole(fixture.world());
    giveAsyncAppearance(fixture, role);
    fixture.enter("room_a", 1, 0, 1);
    const std::vector firstBatch{tip(1, 21)};
    // 未泵 scheduler 时，工作线程无论多快也不能在主线程完成身体装配。
    REQUIRE(fixture.deliver(firstBatch) == PresentationStatus::Preparing);
    REQUIRE(fixture.deliver(firstBatch) == PresentationStatus::Preparing);
    CHECK_FALSE(presenter.publishedIdentity());
    CHECK(presenter.publishedRevision() == 0);
    CHECK(presenter.takeTextBatch().empty());
    fixture.complete(firstBatch);
    expectTip(presenter, 21);
    auto* oldBody = mugen::test::presentationBody(*mapA);
    REQUIRE(oldBody);
    const auto revision = presenter.publishedRevision();
    const auto epoch = presenter.textEpoch();

    fixture.world().ecs().get<mugen::sim::MotionStateComponent>(role).timeMs = mugen::Fixed::fromInt(360);
    fixture.enter("room_a", 2, 10, 12);
    const std::vector nextBatch{tip(12, 22)};
    REQUIRE(fixture.deliver(nextBatch) == PresentationStatus::Preparing);
    // deliver 的局部 AutoreleasePool 已排空；候选 tier/aura 只剩父层持有。
    CHECK(mugen::test::presentationBody(*mapA) == oldBody);
    CHECK(presenter.publishedIdentity()->roomId == 1);
    CHECK(presenter.publishedRevision() == revision);
    CHECK(presenter.textEpoch() == epoch);
    CHECK(presenter.takeTextBatch().empty());
    fixture.complete(nextBatch);
    auto* body = dynamic_cast<mugen::Avatar*>(mugen::test::presentationBody(*mapA));
    REQUIRE(body);
    CHECK(body != oldBody);
    CHECK(body->currentAppearanceReady());
    CHECK(body->getCurrentTimeMs() == 360);
    CHECK(presenter.presentationReady());
    CHECK(presenter.publishedRevision() == revision + 1);
    expectTip(presenter, 22);
}

TEST_CASE("settled candidate failure is sticky until same-identity pending rewind reconstructs it")
{
    DeliveryFixture fixture;
    auto& presenter = fixture.presenter();
    fixture.enter("room_a", 1, 0, 1);
    REQUIRE(fixture.deliver({tip(1, 30)}) == PresentationStatus::Presented);
    auto* mapA = mugen::test::publishedMapNode(fixture.root());
    const auto revision = presenter.publishedRevision();
    const auto epoch = presenter.textEpoch();
    const auto role = mugen::test::addPresentationRole(fixture.world());
    giveAsyncAppearance(fixture, role);
    REQUIRE(fixture.vfs().backend().removeFile("mugen/spine/q06_delivery/body.json") == vfs::Error::OK);
    fixture.enter("room_a", 2, 10, 22);
    REQUIRE(fixture.deliver({tip(22, 31)}) == PresentationStatus::Failed);
    REQUIRE(presenter.pendingFailed());
    mugen::test::installPresentationBody(fixture.vfs());
    REQUIRE(fixture.deliver({tip(22, 31)}) == PresentationStatus::Failed);
    CHECK(presenter.publishedRevision() == revision);
    CHECK(presenter.textEpoch() == epoch);
    expectTip(presenter, 30);

    // 身份未变，帧号回退必须清除已放弃未来的失败与身体时钟。
    mugen::test::setWorldFrame(fixture.world(), 21);
    fixture.world().ecs().get<mugen::sim::MotionStateComponent>(role).timeMs = mugen::Fixed::fromInt(80);
    const std::vector corrected{tip(21, 32)};
    REQUIRE(fixture.deliver(corrected) == PresentationStatus::Preparing);
    CHECK_FALSE(presenter.pendingFailed());
    CHECK(mugen::test::publishedMapNode(fixture.root()) == mapA);
    CHECK(presenter.publishedRevision() == revision);
    CHECK(presenter.textEpoch() == epoch);
    fixture.complete(corrected);
    auto* body = dynamic_cast<mugen::Avatar*>(mugen::test::presentationBody(*mapA));
    REQUIRE(body);
    CHECK(body->getCurrentTimeMs() == 80);
    expectTip(presenter, 32);
}

TEST_CASE("candidate discard clears descendants before detached or prepared roots after pool drain")
{
    DeliveryFixture fixture;
    auto& presenter = fixture.presenter();
    fixture.enter("room_a", 1, 0, 1);
    REQUIRE(fixture.deliver() == PresentationStatus::Presented);
    auto* mapA = mugen::test::publishedMapNode(fixture.root());
    const auto role = mugen::test::addPresentationRole(fixture.world());
    giveAsyncAppearance(fixture, role);
    REQUIRE(fixture.vfs().backend().removeFile("mugen/spine/q06_delivery/body.json") == vfs::Error::OK);

    fixture.enter("room_a", 2, 10, 12);
    REQUIRE(fixture.deliver({tip(12, 40)}) == PresentationStatus::Failed);
    // 一个失效 Avatar 及三个 aura 层已经跨过显式帧池排空，换身份会丢弃同图候选。
    fixture.enter("room_b", 3, 20, 22);
    REQUIRE(fixture.deliver({tip(22, 41)}) == PresentationStatus::Failed);
    CHECK(presenter.pendingIdentity()->roomId == 3);
    // 再换身份丢弃 Prepared 地图上的拥有者；已发布房间仍存活。
    fixture.enter("missing", 4, 30, 32);
    REQUIRE(fixture.deliver({tip(32, 42)}) == PresentationStatus::Failed);
    CHECK_FALSE(presenter.pendingFailed());
    CHECK(mugen::test::publishedMapNode(fixture.root()) == mapA);
    CHECK(presenter.takeTextBatch().empty());
}

TEST_CASE("existing snapshot reset invalidates a settled candidate at an unchanged frame")
{
    DeliveryFixture fixture;
    auto& presenter = fixture.presenter();
    fixture.enter("room_a", 1, 0, 1);
    REQUIRE(fixture.deliver() == PresentationStatus::Presented);
    auto* mapA = mugen::test::publishedMapNode(fixture.root());
    const auto role = mugen::test::addPresentationRole(fixture.world());
    giveAsyncAppearance(fixture, role);
    REQUIRE(fixture.vfs().backend().removeFile("mugen/spine/q06_delivery/body.json") == vfs::Error::OK);
    fixture.enter("room_a", 2, 10, 12);
    REQUIRE(fixture.deliver({tip(12, 45)}) == PresentationStatus::Failed);
    REQUIRE(presenter.pendingFailed());
    const auto revision = presenter.publishedRevision();
    const auto epoch = presenter.textEpoch();
    mugen::test::installPresentationBody(fixture.vfs());
    presenter.resetTextPresentation();
    presenter.resetPortalDeniedPresentation();
    CHECK_FALSE(presenter.hasPending());
    const std::vector corrected{tip(12, 46)};
    REQUIRE(fixture.deliver(corrected) == PresentationStatus::Preparing);
    CHECK_FALSE(presenter.pendingFailed());
    CHECK(presenter.publishedRevision() == revision);
    CHECK(presenter.textEpoch() == epoch + 1);
    CHECK(mugen::test::publishedMapNode(fixture.root()) == mapA);
    CHECK(presenter.publishedIdentity()->roomId == 1);
    fixture.complete(corrected);
    CHECK(presenter.publishedRevision() == revision + 1);
    expectTip(presenter, 46);
}

TEST_CASE("live hit results deliver only dodge and miss glyphs to the overlay once")
{
    using namespace mugen::sim;
    DeliveryFixture fixture;
    fixture.enter("room_a", 1, 0, 1);
    auto& ecs = fixture.world().ecs();
    const auto target = ecs.create();
    TransformComponent transform{};
    transform.position.x = mugen::Fixed::fromInt(300);
    transform.position.z = mugen::Fixed::fromInt(100);
    ecs.add(target, transform);
    auto& hits = ecs.singleton<mugen::EventQueue<HitEvent>>();
    for (auto result : {HitResult::Evade, HitResult::Miss, HitResult::NoDamage})
    {
        HitEvent hit{};
        hit.target = target;
        hit.result = result;
        hits.push(hit);
    }
    runPresentation(fixture.world());

    // 第二次呈现保留原队列与序号，零时间推进不会让重复交付的标签过期。
    for (int pass = 0; pass < 2; ++pass)
    {
        CAPTURE(pass);
        REQUIRE(fixture.present() == PresentationStatus::Presented);
        CHECK(fixture.presenter().takeTextBatch().empty());
        auto* world = fixture.root().getChildByName("world");
        REQUIRE(world);
        auto* overlay = world->getChildByName("overlay");
        REQUIRE(overlay);
        int visible = 0;
        int dodge = 0;
        int miss = 0;
        for (auto* child : overlay->getChildren())
        {
            auto* label = dynamic_cast<ax::Label*>(child);
            if (!label || !label->isVisible())
                continue;
            ++visible;
            CHECK_GT(label->getOpacity(), 0);
            REQUIRE(label->getLetter(0));
            if (label->getString() == "D")
                ++dodge;
            if (label->getString() == "M")
                ++miss;
        }
        CHECK_EQ(visible, 2);
        CHECK_EQ(dodge, 1);
        CHECK_EQ(miss, 1);
    }
}

TEST_CASE("published rewind and existing same-frame snapshot reset gate revision text and live sequence")
{
    DeliveryFixture fixture;
    auto& presenter = fixture.presenter();
    fixture.enter("room_a", 1, 0, 30);
    mugen::test::pushPresentationEvent(fixture.world(), tip(30, 50));
    REQUIRE(fixture.present() == PresentationStatus::Presented);
    expectTip(presenter, 50);
    auto revision = presenter.publishedRevision();
    auto epoch = presenter.textEpoch();
    fixture.world().ecs().singleton<mugen::sim::PresentationEvents>().events = {tip(20, 51, 0)};
    mugen::test::setWorldFrame(fixture.world(), 20);
    REQUIRE(fixture.present() == PresentationStatus::Presented);
    CHECK(presenter.publishedRevision() == revision + 1);
    CHECK(presenter.textEpoch() == epoch + 1);
    expectTip(presenter, 51);

    revision = presenter.publishedRevision();
    epoch = presenter.textEpoch();
    // 模拟既有成功快照调用事实，帧号保持 20；不把帧号当成重同步证据。
    presenter.resetTextPresentation();
    presenter.resetPortalDeniedPresentation();
    CHECK(presenter.publishedRevision() == revision);
    CHECK(presenter.textEpoch() == epoch + 1);
    fixture.world().ecs().singleton<mugen::sim::PresentationEvents>().events = {tip(20, 52, 0)};
    REQUIRE(fixture.present() == PresentationStatus::Presented);
    CHECK(presenter.publishedRevision() == revision + 1);
    CHECK(presenter.textEpoch() == epoch + 2);
    expectTip(presenter, 52);
}

TEST_CASE("retained reparent preserves tier descendants and destroys a drained discarded owner safely")
{
    ax::AutoreleasePool pool;
    auto* source = ax::Node::create();
    auto* destination = ax::Node::create();
    mugen::AvatarPresenter avatars;
    ScopedAvatarCleanup clear(avatars);
    ax::Node* tier;
    ax::Node* descendant;
    {
        ax::AutoreleasePool frame("Q06Delivery.reparent.prepare");
        avatars.setEntityLayer(*source);
        tier = &avatars.sharedTierLayer(2);
        descendant = ax::Node::create();
        tier->addChild(descendant);
    }
    auto* shadow = &avatars.ordinaryShadowLayer();
    avatars.rebindEntityLayer(*destination);
    CHECK(source->getChildrenCount() == 0);
    CHECK(tier->getParent() == destination);
    CHECK(descendant->getParent() == tier);
    CHECK(&avatars.sharedTierLayer(2) == tier);
    CHECK(&avatars.ordinaryShadowLayer() == shadow);
    CHECK(shadow->getParent() == destination);
    avatars.clear();
    CHECK(destination->getChildrenCount() == 0);
}

TEST_CASE("retained tier reparent keeps the real pet follower root and body clock")
{
    DeliveryFixture fixture;
    ax::AutoreleasePool pool;
    auto* source = ax::Node::create();
    auto* destination = ax::Node::create();
    mugen::AvatarPresenter avatars;
    ScopedAvatarCleanup clear(avatars, true);
    const auto role = mugen::test::addPresentationRole(fixture.world());
    ax::Node* tier;
    mugen::Avatar* body;
    mugen::MgSkeletonAnimation* pet = nullptr;
    {
        ax::AutoreleasePool frame("Q06Delivery.pet.prepare");
        avatars.setEntityLayer(*source);
        avatars.present(fixture.world(), 1.0f, 0.0f);
        REQUIRE(avatars.presentationReady());
        body = dynamic_cast<mugen::Avatar*>(mugen::test::presentationBody(*source));
        REQUIRE(body);
        avatars.setEntityPet(role, 910010, mugen::test::kDeliverySpineId);
        tier = &avatars.sharedTierLayer(2);
        for (auto* child : tier->getChildren())
            if (auto* skeleton = dynamic_cast<mugen::MgSkeletonAnimation*>(child))
                pet = skeleton;
        REQUIRE(pet);
    }
    const auto time = body->getCurrentTimeMs();
    avatars.rebindEntityLayer(*destination);
    CHECK(body->getParent() == tier);
    CHECK(pet->getParent() == tier);
    CHECK(tier->getParent() == destination);
    CHECK(body->getCurrentTimeMs() == time);
    // 重用同一个跟随器后再通过其 tier 引用清理，不能遗留旧父节点借用。
    avatars.setEntityPet(role, 910010, mugen::test::kDeliverySpineId);
    CHECK(pet->getParent() == tier);
    avatars.clearEntityPet(role);
    CHECK(tier->getChildrenCount() == 3);  // 身体与两个 Buff 附着锚点。
}
}

#endif
