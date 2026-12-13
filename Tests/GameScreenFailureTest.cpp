#include "WidgetTestContext.h"
#include "mugen/conf/ReflectedConfig.h"
#include "net/client_game.pb.h"
#include "ui/battle/BattleResultPanel.h"
#include "ui/battle/LocalBattleMode.h"
#include "ui/battle/NetBattleMode.h"
#include "ui/party/PartyClient.h"
#include "ui/screens/GameScreen.h"
#include "ui/widgets/common/MessageDialog.h"

namespace gameui
{
// 只替代战斗启动与表现输入。包管理、挂接、按钮、导航提交和页面销毁均使用实际实现。
class GameScreenFailureFixture final : public GameScreen
{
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
    class Online final : public NetBattleMode
    {
    public:
        using NetBattleMode::NetBattleMode;
        bool presentationReady() const override { return true; }
        bool hasPublishedPresentation() const override { return true; }
        int requests() const { return m_requests; }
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
        m_battleMode = std::make_unique<Online>(params, *this);
        REQUIRE(m_battleMode->init(*getContent()->displayObject()));
        return static_cast<Online&>(*m_battleMode);
    }
    void endDuel(uint32_t battleId, int64_t playerId)
    {
        PB::Battle::BattleEndPush push;
        push.set_battle_id(battleId);
        push.set_reason(2);
        push.add_players()->set_player_id(playerId);
        std::string bytes;
        REQUIRE(push.SerializeToString(&bytes));
        dispatchPush(static_cast<uint16_t>(PB::Battle::BattleEndPush::Id), bytes);
    }
    void onEnter() override
    {
        m_battleMode = std::make_unique<Mode>();
        m_battleInitialized = true;
    }
    void showResult() { openDungeonResult(static_cast<Mode&>(*m_battleMode), DungeonBattleResult{}); }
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

class BattlePageContext
{
public:
    BattlePageContext()
    {
        auto* director = ax::Director::getInstance();
        if (!director->getRenderView())
        {
            auto* view = ax::RenderViewImpl::createWithRect("GameScreenFailure", ax::Rect(0, 0, 1136, 640));
            REQUIRE(view);
            director->setRenderView(view);
            view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
        }
        m_context.create();
        m_scene = ax::Scene::create();
        AppContext::get().init(m_scene.get());
        m_scene->onEnter();
        auto entry = screens().switchScreen<GameScreenFailureFixture>();
        screens().update(0);
        REQUIRE(entry.committed());
    }
    ~BattlePageContext() { m_scene->onExit(); }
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
        dialog->getContent()->getChild("confirmButtonCenter")->dispatchEvent(UIEventType::Click);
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
    ax::RefPtr<ax::Scene> m_scene;
    test::WidgetTestContext m_context;
};
}  // namespace

TEST_SUITE("GameScreenFailure")
{
    TEST_CASE("party HUD failure retries only an explicit rejection and waits for 1424 after acceptance")
    {
        BattlePageContext context;
        PackageConflict battle("Screen_Battle");
        auto& mode = context.page().online(NetBattleKind::PartyDungeon);
        auto& party = AppContext::get().gameSession()->party;
        context.frames(40);
        CHECK(mode.requests() == 0);
        context.clickConfirm("退出队伍");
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
            context.frames(120);
            CHECK_FALSE(context.ui().hasRenderedWidget());
            CHECK(mode.requests() == 1);
            CHECK_FALSE(context.screens().isLeaving(context.page()));
        }
        SUBCASE("rejection and retry")
        {
            mode.respond(7);
            context.frames(45);
            const auto opened = context.ui().openSequence();
            context.frames(45);
            CHECK(context.ui().openSequence() == opened);
            CHECK(mode.requests() == 1);
            context.clickConfirm("重新申请退出队伍");
            REQUIRE(mode.requests() == 2);
            old(PartyOpResult{7, {}});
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
