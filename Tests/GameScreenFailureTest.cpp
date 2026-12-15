#include "GhostRenderScene.h"
#include "WidgetTestContext.h"
#include "audio/AudioEngine.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "mugen/avatar/render/SpineBody.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/net/NetCodec.h"
#include "net/client_game.pb.h"
#include "net/NetAgent.h"
#include "ui/battle/BattleResultPanel.h"
#include "ui/battle/LocalBattleMode.h"
#include "ui/battle/LocalRoleUtils.h"
#include "ui/battle/NetBattleMode.h"
#include "ui/party/PartyClient.h"
#include "ui/screens/GameScreen.h"
#include "ui/screens/LoginScreen.h"
#include "ui/widgets/common/MessageDialog.h"

#include <chrono>
#include <optional>
#include <thread>

namespace gameui
{
// 只替代战斗启动与表现输入。包管理、挂接、按钮、导航提交和页面销毁均使用实际实现。
class GameScreenFailureFixture final : public GameScreen
{
    class BattleDispatch final : public net::NetAgent
    {
    public:
        static constexpr auto dispatch = &BattleDispatch::dispatchPush;
    };

    class Mode final : public LocalBattleMode
    {
    public:
        void onUpdate(float) override {}
        bool presentationReady() const override { return !m_failed; }
        bool hasPublishedPresentation() const override { return !m_failed; }
        PresentationAck lastPresentationAck() const override
        {
            return m_failed ? PresentationAck::Failed : PresentationAck::Presented;
        }
        void failEntry() { m_failed = true; }
        void setPaused(bool value) override { m_paused = value; }
        bool paused() const { return m_paused; }

    private:
        bool m_failed = false;
        bool m_paused = false;
    };

public:
    GameScreenFailureFixture() = default;
    explicit GameScreenFailureFixture(NetBattleParams params) : GameScreen(std::move(params)) {}

    class Online final : public NetBattleMode
    {
    public:
        using NetBattleMode::NetBattleMode;
        bool presentationReady() const override { return true; }
        bool hasPublishedPresentation() const override { return true; }
        int requests() const { return m_requests; }
        int retries() const { return m_retries; }
        void failCandidate() { m_failCandidate = true; }
        BattleDelivery delivery() const override
        {
            auto value = NetBattleMode::delivery();
            if (m_failCandidate)
            {
                value.candidate = 17;
                value.ack = PresentationAck::Failed;
                value.retryable = true;
            }
            return value;
        }
        bool retryPresentation(uint64_t candidate) override
        {
            ++m_retries;
            return NetBattleMode::retryPresentation(candidate);
        }
        PartyClient::OpCallback callback() const { return m_callback; }
        void respond(int code)
        {
            auto& party = AppContext::get().gameSession()->party;
            if (code != 0)
                party.cancelDungeonLeave(party.identity(), params().battleId);
            REQUIRE(static_cast<bool>(m_callback));
            m_callback(PartyOpResult{code, {}});
        }

    private:
        void sendPartyLeave(PartyClient::OpCallback callback) override
        {
            auto& party = AppContext::get().gameSession()->party;
            REQUIRE(party.requestDungeonLeave(party.identity(), params().battleId));
            ++m_requests;
            m_callback = std::move(callback);
        }
        void sendDuelLeave(const PB::Battle::BattleLeaveReq& request) override
        {
            CHECK(request.battle_id() == params().battleId);
            ++m_requests;
        }
        int m_requests = 0;
        int m_retries = 0;
        bool m_failCandidate = false;
        PartyClient::OpCallback m_callback;
    };

    Online& online(NetBattleKind kind)
    {
        auto& model = *AppContext::get().gameSession();
        model.account.playerID = 1001;
        model.selectedCharacterID = 99;
        model.selectedCharacter.characterID = 99;
        model.selectedCharacter.classID = 1;
        model.selectedCharacter.level = 1;
        auto identity = model.party.begin(PartyPlayerId{1001}, 99);
        auto& params = m_net.emplace();
        params.kind = kind;
        params.battleId = 71;
        if (kind == NetBattleKind::PartyDungeon)
        {
            params.partyDungeonId = 9001;
            params.copyId = 101;
            REQUIRE(model.party.startDungeon(identity, params.battleId, params.partyDungeonId, params.copyId));
        }
        m_battleMode = std::make_unique<Online>(params, m_network);
        REQUIRE(m_battleMode->init(*getContent()->displayObject()));
        return static_cast<Online&>(*m_battleMode);
    }
    template <typename Push>
    void receive(const Push& push)
    {
        std::string bytes;
        REQUIRE(push.SerializeToString(&bytes));
        (m_network.*BattleDispatch::dispatch)(static_cast<uint16_t>(Push::Id), bytes);
    }
    void endDuel(uint32_t battleId, int64_t playerId, int reason = 2, int slot = 0, uint32_t endFrame = 0)
    {
        PB::Battle::BattleEndPush push;
        push.set_battle_id(battleId);
        push.set_reason(reason);
        push.set_end_frame(endFrame);
        auto* result = push.add_players();
        result->set_player_id(playerId);
        result->set_slot(slot);
        receive(push);
    }
    void failRecovery()
    {
        PB::Battle::BattleStartPush push;
        push.set_battle_id(m_net->battleId);
        push.set_setup("invalid");
        receive(push);
    }
    void resumeDuel(uint64_t startMs)
    {
        mugen::sim::WorldSetup setup;
        setup.roomId = m_net->roomId;
        setup.pvp = true;
        setup.aiEnabled = false;
        PB::Battle::BattleStartPush push;
        push.set_battle_id(m_net->battleId);
        push.set_local_slot(1);
        push.set_slot_count(2);
        push.set_frame_ms(33);
        push.set_input_delay_frames(2);
        push.set_start_server_time_ms(startMs);
        push.set_resume(true);
        for (uint32_t slot : {0u, 1u})
        {
            auto spec = m_net->players.at(slot);
            spec.slot = slot;
            spec.camp = slot == 0 ? 2 : 8;
            setup.players.push_back(spec);
            auto* player = push.add_players();
            player->set_slot(slot);
            player->set_class_id(slot == 1 ? 1 : 2);
            player->set_player_id(slot == 1 ? 1001 : 1002);
            player->set_name(slot == 1 ? "Self" : "Opponent");
        }
        push.set_setup(mugen::sim::net::encodeWorldSetup(setup));
        receive(push);
    }
    void onEnter() override
    {
        if (m_net)
        {
            GameScreen::onEnter();
            return;
        }
        m_battleMode = std::make_unique<Mode>();
        m_battleInitialized = true;
    }
    void onPrepareLoad() override
    {
        // 空加载队列保留真实加载遮盖和进入时序，避免预载 IO 影响推送顺序。
        if (m_net)
            (void)getResourceLoader();
        else
            GameScreen::onPrepareLoad();
    }
    bool initialized() const { return m_battleInitialized; }
    void useOfflineLaunch() { m_local.emplace().offlineLaunch = true; }
    bool hasMode() const { return static_cast<bool>(m_battleMode); }
    NetBattleMode* netMode() const { return dynamic_cast<NetBattleMode*>(m_battleMode.get()); }
    std::function<void()> recoveryConfirmationForTest() { return recoveryConfirmation(); }
    void showResult() { openDungeonResult(static_cast<Mode&>(*m_battleMode), DungeonBattleResult{}); }
    void showCandidateFailure() { presentEntryFailure(); }
    void failEntry()
    {
        static_cast<Mode&>(*m_battleMode).failEntry();
        presentEntryFailure();
        REQUIRE(m_entryFailureShown);
    }
    bool paused() const { return static_cast<const Mode&>(*m_battleMode).paused(); }
    bool shown() const { return m_resultShown; }
    NavigationTicket ticket() const { return m_navigation; }
    std::weak_ptr<void> lifetime() const { return m_callbacks; }
};

namespace
{
class ReturnDispatch final : public PartyClient
{
public:
    static void deliver()
    {
        PB::Game::PartyDungeonReturnPush push;
        push.set_battle_id(71);
        push.set_party_dungeon_id(9001);
        push.set_copy_id(101);
        push.set_enter_id(300);
        push.mutable_scene()->set_type(PB::Types::Map);
        push.mutable_scene()->set_map_id(41);
        push.add_players()->set_player_id(1001);
        std::string bytes;
        REQUIRE(push.SerializeToString(&bytes));
        auto dispatch = &ReturnDispatch::dispatchPush;
        (AppContext::get().partyClient()->*dispatch)(static_cast<uint16_t>(PB::Game::PartyDungeonReturnPush::Id), bytes);
    }
};

// 绕开引用计数直接登记同名包，使 FGUIPackageManager::acquire 确实失败。
class PackageConflict
{
public:
    explicit PackageConflict(const std::string& name) : m_path("UI/" + name + "/" + name)
    {
        REQUIRE_FALSE(UIPackage::getByName(name));
        REQUIRE(UIPackage::addPackage(m_path));
    }
    ~PackageConflict() { UIPackage::removePackage(m_path); }

private:
    std::string m_path;
};

class BattlePageCameraAccess final : public ax::Camera
{
public:
    static ax::Camera* current() { return _visitingCamera; }
    static void setCurrent(ax::Camera* camera) { _visitingCamera = camera; }
};

class BattlePageCameraScope
{
public:
    explicit BattlePageCameraScope(ax::Camera& camera) : m_previous(BattlePageCameraAccess::current())
    {
        auto* director = ax::Director::getInstance();
        director->pushMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION);
        director->pushMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_MODELVIEW);
        director->loadMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION, camera.getViewProjectionMatrix());
        director->loadIdentityMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_MODELVIEW);
        BattlePageCameraAccess::setCurrent(&camera);
    }
    ~BattlePageCameraScope()
    {
        BattlePageCameraAccess::setCurrent(m_previous);
        auto* director = ax::Director::getInstance();
        director->popMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_MODELVIEW);
        director->popMatrix(ax::MATRIX_STACK_TYPE::MATRIX_STACK_PROJECTION);
    }

private:
    ax::Camera* m_previous;
};

// 对话框音效会异步回调调度器，测试退出时调度器可能已销毁。
class BattlePageAudioScope
{
public:
    BattlePageAudioScope() { ax::AudioEngine::setEnabled(false); }
    ~BattlePageAudioScope() { ax::AudioEngine::setEnabled(m_wasEnabled); }

private:
    bool m_wasEnabled = ax::AudioEngine::isEnabled();
};

class BattlePageContext
{
public:
    explicit BattlePageContext(bool rejoin = false)
    {
        auto* director = ax::Director::getInstance();
        if (!director->getRenderView())
        {
            auto* view = ax::RenderViewImpl::createWithRect("GameScreenFailure", ax::Rect(0, 0, 1136, 640));
            REQUIRE(view);
            director->setRenderView(view);
            view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
        }
        if (rejoin)
            m_running.emplace();
        m_context.create();
        m_scene = ax::Scene::create();
        AppContext::get().init(m_scene.get());
        m_scene->onEnter();
        NavigationTicket entry;
        if (rejoin)
        {
            auto& config = mugen::conf::Config::instance();
            REQUIRE((config.loaded() || config.load("/mugen/config/config.bin")));
            auto* assets = mugen::AvatarAssetCache::getInstance();
            REQUIRE((assets->isLoaded() || assets->load("/mugen/config/avatar.bin")));
            auto& model = *AppContext::get().gameSession();
            model.account.playerID = 1001;
            model.selectedCharacterID = 99;
            model.selectedCharacter.characterID = 99;
            model.selectedCharacter.classID = 1;
            model.selectedCharacter.level = 1;
            NetBattleParams params;
            params.kind = NetBattleKind::Duel;
            params.battleId = 71;
            params.roomId = 30002;
            params.opponentPlayerId = 1002;
            for (int classId : {2, 1})
            {
                auto player = resolveClassPlayerSetup(classId);
                REQUIRE(player.has_value());
                params.players.push_back(*player);
            }
            params.rejoinIdentity = model.party.begin(PartyPlayerId{1001}, 99);
            entry = screens().switchScreen<GameScreenFailureFixture>(std::move(params));
        }
        else
            entry = screens().switchScreen<GameScreenFailureFixture>();
        screens().update(0);
        REQUIRE(entry.committed());
    }
    ~BattlePageContext()
    {
        m_scene->onExit();
        if (!m_running)
            return;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (mugen::SpineBody::pendingResourceRequests() && std::chrono::steady_clock::now() < deadline)
        {
            ax::Director::getInstance()->getScheduler()->update(1.0f / 60);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(mugen::SpineBody::pendingResourceRequests() == 0);
    }
    ScreenManager& screens() const { return *AppContext::get().screenManager(); }
    UIManager& ui() const { return *screens().getUIManager(); }
    GameScreenFailureFixture& page() const
    {
        auto* current = dynamic_cast<GameScreenFailureFixture*>(screens().getCurrentScreen());
        REQUIRE(current);
        return *current;
    }
    void frames(int count)
    {
        for (int i = 0; i < count; ++i)
        {
            TweenManager::update(1.0f / 60);
            screens().update(1.0f / 60);
        }
    }
    void finishDialogAnimation()
    {
        for (int i = 0; i < 40; ++i)
            TweenManager::update(1.0f / 60);
    }
    GObject* hitTest(GObject& object)
    {
        auto* root = object.getRoot();
        auto* scene = root->displayObject()->getScene();
        REQUIRE(scene);
        auto* camera = scene->getDefaultCamera();
        REQUIRE(camera);
        BattlePageCameraScope scope(*camera);
        const auto local = ax::Vec2(object.getWidth() / 2, object.getHeight() / 2);
        return root->hitTest(root->rootToWorld(object.localToGlobal(local)), camera);
    }
    void clickConfirm(std::string_view expected = {})
    {
        auto* dialog = dynamic_cast<MessageDialog*>(ui().getTopRenderedWidget());
        REQUIRE(dialog);
        REQUIRE(dialog->getState() == UIState::Visible);
        if (!expected.empty())
        {
            auto* label = dialog->getContent()->getChild("textContent")->as<GLabel>();
            CHECK(std::string_view(label->getText()).find(expected) != std::string_view::npos);
        }
        auto* content = dialog->getContent();
        const bool single = content->getController("c1")->getSelectedPage() == "single";
        content->getChild(single ? "confirmButtonCenter" : "confirmButton")->dispatchEvent(UIEventType::Click);
    }
    NavigationTicket confirm()
    {
        clickConfirm();
        auto ticket = page().ticket();
        REQUIRE(ticket.pending());
        return ticket;
    }
    NavigationTicket retry()
    {
        auto* panel = dynamic_cast<BattleResultPanel*>(ui().getTopRenderedWidget());
        REQUIRE(panel);
        panel->getContent()->getChild("btnRetry")->dispatchEvent(UIEventType::Click);
        auto ticket = page().ticket();
        REQUIRE(ticket.pending());
        return ticket;
    }

private:
    BattlePageAudioScope m_audio;
    std::optional<ghost_render_test::SceneScope> m_running;
    ax::RefPtr<ax::Scene> m_scene;
    test::WidgetTestContext m_context;
};

}  // namespace

TEST_SUITE("GameScreenFailure")
{
    TEST_CASE("rejoin failure remains actionable above the loading cover and invalidates the old page")
    {
        BattlePageContext context(true);
        auto& page = context.page();
        REQUIRE(page.isLoading());
        REQUIRE(page.isLoadingCovered());
        context.frames(45);
        REQUIRE(page.initialized());
        REQUIRE(page.hasMode());
        auto* net = page.netMode();
        REQUIRE(net);
        CHECK_FALSE(page.isReadyToReveal());
        REQUIRE(page.isLoadingCovered());
        SUBCASE("malformed Start") { page.failRecovery(); }
        SUBCASE("otherwise valid resume Start with a missing clock") { page.resumeDuel(0); }
        CHECK_FALSE(net->hasReceivedStart());
        REQUIRE(net->recoveryFailed());
        context.frames(1);
        const auto oldLifetime = page.lifetime();

        context.finishDialogAnimation();
        CHECK_FALSE(net->canSubmitInput());
        CHECK_FALSE(page.isReadyToReveal());
        REQUIRE(page.isLoadingCovered());
        auto* dialog = dynamic_cast<MessageDialog*>(context.ui().getTopRenderedWidget());
        REQUIRE(dialog);
        auto* confirm = dialog->getChild<GButton>("confirmButtonCenter");
        REQUIRE(confirm);
        CHECK(confirm->getTitle() == "返回登录");
        auto* content = dialog->getChild<GLabel>("textContent");
        REQUIRE(content);
        CHECK(std::string_view(content->getText()).find("恢复失败") != std::string_view::npos);
        auto* hit = context.hitTest(*confirm);
        REQUIRE(hit);
        const bool confirmReceivedHit = hit == confirm || confirm->isAncestorOf(hit);
        CHECK(confirmReceivedHit);

        context.clickConfirm("恢复失败");
        CHECK(oldLifetime.expired());
        CHECK_FALSE(page.isPartyBattle(71));
        CHECK_FALSE(context.ui().hasRenderedWidget());
        CHECK(context.screens().isLeaving(page));
        context.frames(1);
        REQUIRE(dynamic_cast<LoginScreen*>(context.screens().getCurrentScreen()));
    }

    TEST_CASE("current duel End supersedes a visible recovery failure without logging out")
    {
        BattlePageContext context(true);
        auto& page = context.page();
        context.frames(45);
        auto* net = page.netMode();
        REQUIRE(net);
        page.resumeDuel(100000);
        REQUIRE(net->hasReceivedStart());
        REQUIRE(net->isAwaitingSnapshot());
        PB::Battle::BattleSnapshotPush snapshot;
        snapshot.set_battle_id(71);
        snapshot.set_frame(5);
        snapshot.set_server_time_ms(100165);
        snapshot.set_world("invalid");
        page.receive(snapshot);
        REQUIRE(net->recoveryFailed());
        context.frames(45);
        REQUIRE(page.isLoadingCovered());
        REQUIRE_FALSE(page.isReadyToReveal());
        auto* dialog = dynamic_cast<MessageDialog*>(context.ui().getTopRenderedWidget());
        REQUIRE(dialog);
        REQUIRE(dialog->getState() == UIState::Visible);
        REQUIRE(dialog->getChild<GButton>("confirmButtonCenter")->getTitle() == "返回登录");
        auto recovery = dialog->weak_from_this();
        auto stale = page.recoveryConfirmationForTest();
        auto life = page.lifetime();

        int reason = 0;
        SUBCASE("Disconnect") { reason = 3; }
        SUBCASE("Surrender") { reason = 2; }
        page.endDuel(72, 1001, reason, 1);
        page.endDuel(71, 1002, reason, 1);
        page.endDuel(71, 1001, reason, 0);
        context.frames(1);
        REQUIRE_FALSE(net->hasEnded());
        REQUIRE(context.ui().getTopRenderedWidget() == dialog);
        page.endDuel(71, 1001, reason, 1);
        REQUIRE(net->hasEnded());
        REQUIRE(net->ending().stage() == BattleEndingFlow::Stage::Immediate);
        stale();
        REQUIRE_FALSE(life.expired());
        REQUIRE_FALSE(context.screens().isLeaving(page));
        REQUIRE(net->currentParticipation());
        context.frames(90);
        REQUIRE(&context.page() == &page);
        CHECK(recovery.expired());
        CHECK_FALSE(net->canSubmitInput());
        stale();
        REQUIRE_FALSE(life.expired());
        REQUIRE(net->currentParticipation());
        REQUIRE_FALSE(context.screens().isLeaving(page));
        context.clickConfirm(reason == 3 ? "连接中断" : "投降");
        auto town = page.ticket();
        REQUIRE(town.pending());
        CHECK(town.cancel());
    }

    TEST_CASE("disconnect while loading cannot enter the invalidated online page")
    {
        BattlePageContext context(true);
        auto& page = context.page();
        REQUIRE(page.isLoading());
        REQUIRE(page.isLoadingCovered());
        REQUIRE_FALSE(page.initialized());
        REQUIRE_FALSE(page.hasMode());
        const auto oldLifetime = page.lifetime();
        auto staleConfirmation = page.recoveryConfirmationForTest();

        page.invalidateBattleSession();
        CHECK(oldLifetime.expired());
        CHECK_FALSE(page.isPartyBattle(71));
        staleConfirmation();
        CHECK_FALSE(context.screens().isLeaving(page));

        context.frames(45);
        CHECK_FALSE(page.initialized());
        CHECK_FALSE(page.hasMode());
        CHECK(page.isLoadingCovered());
        CHECK_FALSE(page.isReadyToReveal());
    }

    TEST_CASE("party HUD failure retries only an explicit rejection and waits for 1424 after acceptance")
    {
        BattlePageContext context;
        PackageConflict battle("Screen_Battle");
        auto& mode = context.page().online(NetBattleKind::PartyDungeon);
        auto& party = AppContext::get().gameSession()->party;
        context.frames(40);
        CHECK(mode.requests() == 0);
        context.clickConfirm("退出队伍");
        REQUIRE(mode.leavePending());
        REQUIRE_FALSE(mode.leaveUnknown());
        auto old = mode.callback();
        REQUIRE(static_cast<bool>(old));
        mode.requestLeave();
        context.frames(90);
        CHECK(mode.requests() == 1);
        CHECK_FALSE(context.ui().hasRenderedWidget());
        CHECK(context.page().ticket().status() == NavigationStatus::Empty);
        SUBCASE("unknown transport outcome does not imply rejection")
        {
            mode.respond(kPartyLocalRejected);
            REQUIRE(mode.leaveUnknown());
            REQUIRE_FALSE(mode.partyLeaveRejected());
            REQUIRE(party.dungeonParticipation().has_value());
            REQUIRE_FALSE(party.dungeonParticipation()->leavePending);
            // 传输层已释放请求标志，旧回调和重复退出都不能把未知结果变成明确拒绝。
            old(PartyOpResult{7, {}});
            REQUIRE(mode.leaveUnknown());
            mode.requestLeave();
            REQUIRE(mode.requests() == 1);
            context.frames(120);
            CHECK_FALSE(context.ui().hasRenderedWidget());
            CHECK(mode.requests() == 1);
            CHECK_FALSE(context.screens().isLeaving(context.page()));
        }
        SUBCASE("rejection and retry")
        {
            mode.respond(7);
            REQUIRE(mode.partyLeaveRejected());
            REQUIRE_FALSE(mode.leavePending());
            REQUIRE_FALSE(mode.leaveUnknown());
            context.frames(45);
            const auto opened = context.ui().openSequence();
            context.frames(45);
            CHECK(context.ui().openSequence() == opened);
            CHECK(mode.requests() == 1);
            context.clickConfirm("重新申请退出队伍");
            REQUIRE(mode.requests() == 2);
            old(PartyOpResult{7, {}});
            REQUIRE(mode.leavePending());
            REQUIRE_FALSE(mode.partyLeaveRejected());
            mode.respond(0);
            mode.requestLeave();
            context.frames(90);
            CHECK(mode.requests() == 2);
            CHECK_FALSE(context.ui().hasRenderedWidget());
            REQUIRE(party.dungeonParticipation().has_value());
            CHECK(party.dungeonParticipation()->leavePending);
            CHECK_FALSE(context.screens().isLeaving(context.page()));
            auto& config = mugen::conf::Config::instance();
            REQUIRE((config.loaded() || config.load("/mugen/config/config.bin")));
            ReturnDispatch::deliver();
            REQUIRE(party.pendingReturnCount() == 1);
            CHECK_FALSE(context.screens().isLeaving(context.page()));
            AppContext::get().partyClient()->update();
            CHECK(context.screens().isLeaving(context.page()));
            CHECK(context.page().ticket().status() == NavigationStatus::Empty);
        }
    }

    TEST_CASE("a correlated End prevents a visible scene retry from reaching the battle mode")
    {
        BattlePageContext context;
        auto& page = context.page();
        auto& mode = page.online(NetBattleKind::Duel);
        mode.failCandidate();
        page.showCandidateFailure();
        context.finishDialogAnimation();
        auto* dialog = dynamic_cast<MessageDialog*>(context.ui().getTopRenderedWidget());
        REQUIRE(dialog);
        REQUIRE(dialog->getChild<GButton>("confirmButton")->getTitle() == "重建场景");
        SUBCASE("ordinary failure reaches retry")
        {
            context.clickConfirm("重建");
            CHECK(mode.retries() == 1);
        }
        SUBCASE("KO arrives before the next screen update")
        {
            page.endDuel(71, 1001, 0, 0, 42);
            REQUIRE(mode.ending().stage() == BattleEndingFlow::Stage::Draining);
            context.clickConfirm("重建");
            CHECK(mode.retries() == 0);
            CHECK(mode.requests() == 0);
            CHECK(page.ticket().status() == NavigationStatus::Empty);
        }
    }

    TEST_CASE("duel back confirmation cancels without surrender and rechecks End on click")
    {
        BattlePageContext context;
        auto& page = context.page();
        auto& mode = page.online(NetBattleKind::Duel);
        page.onBack();
        context.finishDialogAnimation();
        auto* dialog = dynamic_cast<MessageDialog*>(context.ui().getTopRenderedWidget());
        REQUIRE(dialog);
        REQUIRE(dialog->getState() == UIState::Visible);
        REQUIRE(dialog->getContent()->getController("c1")->getSelectedPage() == "double");
        CHECK(dialog->getChild<GButton>("confirmButton")->getTitle() == "确认投降");
        auto opened = context.ui().openSequence();
        page.onBack();
        CHECK(context.ui().openSequence() == opened);
        SUBCASE("back cancels") { REQUIRE(context.ui().requestBack()); }
        SUBCASE("cancel button") { dialog->getChild<GButton>("cancelButton")->dispatchEvent(UIEventType::Click); }
        SUBCASE("End arrives before the visible confirmation callback")
        {
            page.endDuel(71, 1001, 3);
            REQUIRE(mode.ending().stage() == BattleEndingFlow::Stage::Immediate);
            context.clickConfirm("投降将判负");
        }
        context.finishDialogAnimation();
        REQUIRE_FALSE(context.ui().hasRenderedWidget());
        CHECK(mode.requests() == 0);
        CHECK_FALSE(mode.leavePending());
        CHECK(page.ticket().status() == NavigationStatus::Empty);
        CHECK_FALSE(context.screens().isLeaving(page));
        if (mode.hasEnded())
        {
            context.frames(1);
            context.finishDialogAnimation();
            context.clickConfirm("连接中断");
            auto ticket = page.ticket();
            REQUIRE(ticket.pending());
            CHECK(ticket.cancel());
        }
    }

    TEST_CASE("a timed out duel surrender cannot be sent again and a correlated End takes priority")
    {
        BattlePageContext context;
        PackageConflict battle("Screen_Battle");
        auto& page = context.page();
        auto& mode = page.online(NetBattleKind::Duel);
        context.frames(40);
        context.clickConfirm("投降");
        REQUIRE(mode.requests() == 1);
        REQUIRE(mode.leavePending());
        // 单独推进模式时钟，在页面处理连接恢复之前交付权威终局。
        mode.onUpdate(11.0f);
        REQUIRE(mode.leaveUnknown());
        REQUIRE_FALSE(mode.leavePending());
        mode.requestLeave();
        REQUIRE(mode.requests() == 1);
        page.endDuel(72, 1001, 3);
        REQUIRE(mode.leaveUnknown());
        page.endDuel(71, 1001, 3);
        REQUIRE(mode.ending().stage() == BattleEndingFlow::Stage::Immediate);
        CHECK_FALSE(mode.leaveUnknown());
        CHECK_FALSE(mode.leavePending());
        mode.requestLeave();
        CHECK(mode.requests() == 1);
        CHECK(mode.ending().dialog() == "连接中断，本场已结束。");
    }

    TEST_CASE("party HUD failure keeps a terminal missing frame ahead of a late leave rejection until 1424")
    {
        BattlePageContext context;
        PackageConflict battle("Screen_Battle");
        auto& page = context.page();
        auto& mode = page.online(NetBattleKind::PartyDungeon);
        context.frames(40);
        context.clickConfirm("退出队伍");
        REQUIRE(mode.requests() == 1);
        context.frames(45);
        page.endDuel(71, 1002, 0, 1, 42);
        REQUIRE_FALSE(mode.hasEnded());
        page.endDuel(71, 1001, 0, 0, 42);
        REQUIRE(mode.ending().stage() == BattleEndingFlow::Stage::Draining);
        mode.respond(7);
        context.frames(1);
        REQUIRE(mode.ending().stage() == BattleEndingFlow::Stage::Failed);
        REQUIRE_FALSE(mode.delivery().retryable);
        CHECK_FALSE(mode.retryPresentation(mode.delivery().candidate));
        context.finishDialogAnimation();
        context.clickConfirm("战斗已结束，无法展示终局画面\n请等待返城。");
        mode.requestLeave();
        context.frames(60);
        REQUIRE(mode.requests() == 1);
        REQUIRE_FALSE(context.ui().hasRenderedWidget());
        REQUIRE(page.ticket().status() == NavigationStatus::Empty);
        REQUIRE_FALSE(context.screens().isLeaving(page));
        auto& config = mugen::conf::Config::instance();
        REQUIRE((config.loaded() || config.load("/mugen/config/config.bin")));
        ReturnDispatch::deliver();
        REQUIRE(AppContext::get().gameSession()->party.pendingReturnCount() == 1);
        AppContext::get().partyClient()->update();
        CHECK(context.screens().isLeaving(page));
        CHECK(page.ticket().status() == NavigationStatus::Empty);
    }

    TEST_CASE("duel HUD failure requires surrender confirmation and a correlated battle end before Town")
    {
        BattlePageContext context;
        PackageConflict battle("Screen_Battle");
        auto& page = context.page();
        auto& mode = page.online(NetBattleKind::Duel);
        SUBCASE("already ended")
        {
            page.endDuel(71, 1001);
            REQUIRE(mode.hasEnded());
            context.frames(40);
            auto ticket = context.confirm();
            CHECK(mode.requests() == 0);
            CHECK(ticket.cancel());
        }
        SUBCASE("ends while the confirmation is visible")
        {
            context.frames(40);
            page.endDuel(71, 1001);
            auto ticket = context.confirm();
            CHECK(mode.requests() == 0);
            CHECK(ticket.cancel());
        }
        SUBCASE("ongoing")
        {
            context.frames(40);
            CHECK(mode.requests() == 0);
            context.clickConfirm("投降");
            REQUIRE(mode.requests() == 1);
            mode.requestLeave();
            page.endDuel(72, 1001);
            page.endDuel(71, 1002);
            context.frames(90);
            CHECK_FALSE(mode.hasEnded());
            CHECK(mode.requests() == 1);
            CHECK_FALSE(context.ui().hasRenderedWidget());
            CHECK(page.ticket().status() == NavigationStatus::Empty);
            page.endDuel(71, 1001);
            REQUIRE(mode.hasEnded());
            CHECK_FALSE(context.screens().isLeaving(page));
            PackageConflict town("Screen_Town");
            context.frames(1);
            CHECK(page.ticket().status() == NavigationStatus::Rejected);
            context.frames(45);
            auto retry = context.confirm();
            CHECK(mode.requests() == 1);
            CHECK(retry.cancel());
        }
    }

    TEST_CASE("duel HUD failure waits for authoritative KO or timeout confirmation when surrender is pending")
    {
        BattlePageContext context;
        PackageConflict battle("Screen_Battle");
        auto& page = context.page();
        auto& mode = page.online(NetBattleKind::Duel);
        context.frames(40);
        context.clickConfirm("投降");
        context.frames(45);
        REQUIRE(mode.requests() == 1);
        REQUIRE_FALSE(mode.hasEnded());
        REQUIRE_FALSE(context.ui().hasRenderedWidget());
        REQUIRE(page.ticket().status() == NavigationStatus::Empty);
        REQUIRE(mode.leavePending());

        int reason = 0;
        SUBCASE("KO") { reason = 0; }
        SUBCASE("Timeout") { reason = 1; }
        page.endDuel(71, 1001, reason, 0, 42);
        REQUIRE(mode.hasEnded());
        REQUIRE(mode.ending().endFrame() == 42);
        REQUIRE(mode.ending().stage() == BattleEndingFlow::Stage::Draining);
        REQUIRE(mode.ending().dialog().empty());
        page.endDuel(71, 1001, 2);
        REQUIRE(mode.ending().stage() == BattleEndingFlow::Stage::Draining);
        REQUIRE(mode.ending().endFrame() == 42);

        // 夹具没有同步基线，无法取得第 42 帧。拦住提前切城，让错误导航留下 Rejected 票据。
        PackageConflict town("Screen_Town");
        context.frames(1);
        REQUIRE(&context.page() == &page);
        REQUIRE(mode.ending().stage() == BattleEndingFlow::Stage::Failed);
        REQUIRE_FALSE(mode.ending().dialog().empty());
        REQUIRE(page.ticket().status() == NavigationStatus::Empty);
        REQUIRE_FALSE(context.screens().isLeaving(page));

        CHECK(mode.ending().dialog() == "战斗已结束，无法展示终局画面");
        CHECK_FALSE(mode.delivery().retryable);
        CHECK_FALSE(mode.retryPresentation(mode.delivery().candidate));
        context.finishDialogAnimation();
        context.clickConfirm(mode.ending().dialog());
        auto ticket = page.ticket();
        REQUIRE(ticket.pending());
        CHECK(mode.requests() == 1);
        CHECK(ticket.cancel());
    }

    TEST_CASE("offline launch can cancel exit then return to the entry and request another battle")
    {
        BattlePageContext context;
        auto& page = context.page();
        page.useOfflineLaunch();
        const auto life = page.lifetime();
        page.onBack();
        context.finishDialogAnimation();
        auto* question = dynamic_cast<MessageDialog*>(context.ui().getTopRenderedWidget());
        REQUIRE(question);
        REQUIRE(question->getState() == UIState::Visible);
        REQUIRE(question->getChild<GButton>("cancelButton")->getTitle() == "取消");
        question->getChild<GButton>("cancelButton")->dispatchEvent(UIEventType::Click);
        context.finishDialogAnimation();
        REQUIRE_FALSE(context.ui().hasRenderedWidget());
        REQUIRE_FALSE(life.expired());
        REQUIRE(&context.page() == &page);
        REQUIRE_FALSE(context.screens().isLeaving(page));
        REQUIRE(page.ticket().status() == NavigationStatus::Empty);

        page.onBack();
        context.finishDialogAnimation();
        context.clickConfirm("结束本次离线战斗，返回启动入口？");
        const auto exit = page.ticket();
        REQUIRE(exit.pending());
        context.frames(1);
        REQUIRE(exit.committed());
        REQUIRE(life.expired());

        context.frames(45);
        auto* entry = context.screens().getCurrentScreen();
        REQUIRE(entry);
        REQUIRE_FALSE(context.screens().isLeaving(*entry));
        auto* dialog = dynamic_cast<MessageDialog*>(context.ui().getTopRenderedWidget());
        REQUIRE(dialog);
        REQUIRE(dialog->getChild<GButton>("confirmButton")->getTitle() == "重新进入");
        REQUIRE(dialog->getChild<GButton>("cancelButton")->getTitle() == "退出游戏");
        context.clickConfirm("离线战斗已结束。是否重新进入？");
        // 只观察入口页已发起切换，下一帧才会启动真实战斗加载。
        CHECK(context.screens().isLeaving(*entry));
    }

    TEST_CASE("initial presentation failure offers another exit after Town acquisition fails")
    {
        BattlePageContext context;
        PackageConflict town("Screen_Town");
        context.page().failEntry();
        context.finishDialogAnimation();
        auto first = context.confirm();
        context.frames(50);
        CHECK(first.status() == NavigationStatus::Rejected);
        auto second = context.confirm();
        CHECK(second.id() != first.id());
        CHECK(second.cancel());
    }

    TEST_CASE("failed HUD or result keeps one exit and rejected Town acquisition restores confirmation")
    {
        BattlePageContext context;
        auto& page = context.page();
        auto life = page.lifetime();
        PackageConflict battle("Screen_Battle");
        const auto before = context.ui().openSequence();
        SUBCASE("HUD") { context.frames(1); }
        SUBCASE("result") { page.showResult(); }
        CHECK_FALSE(page.isReadyToReveal());
        CHECK_FALSE(page.shown());
        CHECK_FALSE(page.paused());
        const auto opened = context.ui().openSequence();
        REQUIRE(opened == before + 1);
        REQUIRE(dynamic_cast<MessageDialog*>(context.ui().getTopRenderedWidget()));
        context.frames(40);
        CHECK(context.ui().openSequence() == opened);
        CHECK_FALSE(page.isReadyToReveal());
        CHECK_FALSE(page.shown());
        CHECK_FALSE(page.paused());
        PackageConflict town("Screen_Town");
        auto first = context.confirm();
        context.frames(50);
        CHECK(first.status() == NavigationStatus::Rejected);
        REQUIRE(&context.page() == &page);
        auto second = context.confirm();
        CHECK(second.id() != first.id());
        REQUIRE(second.cancel());
        context.frames(50);
        auto third = context.confirm();
        ++AppContext::get().gameSession()->selectedCharacterID;
        context.frames(50);
        CHECK(third.status() == NavigationStatus::Expired);
        auto fourth = context.confirm();
        REQUIRE(fourth.cancel());
        auto replacement = context.screens().switchFrom<Screen>(page);
        context.frames(1);
        CHECK(replacement.committed());
        CHECK(life.expired());
    }

    TEST_CASE("cancelled and expired replay restore both the panel and its consumed action")
    {
        BattlePageContext context;
        auto& page = context.page();
        page.showResult();
        REQUIRE(page.paused());
        REQUIRE(page.shown());
        auto first = context.retry();
        REQUIRE(first.cancel());
        context.frames(1);
        CHECK(page.paused());
        auto second = context.retry();
        CHECK(second.id() != first.id());
        ++AppContext::get().gameSession()->selectedCharacterID;
        context.frames(2);
        CHECK(second.status() == NavigationStatus::Expired);
        auto third = context.retry();
        CHECK(third.id() != second.id());
        CHECK(third.cancel());
    }
}
}  // namespace gameui
