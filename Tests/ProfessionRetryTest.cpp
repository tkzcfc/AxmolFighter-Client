#include "doctest/doctest.h"
#include "mugen/core/StdC.h"

#if defined(RUNTIME_IN_AXMOL) && _AX_TESTS
#    include "NetRecoveryTransportTest.h"
#    include "WidgetTestContext.h"
#    include "audio/AudioEngine.h"
#    include "model/GameSessionModel.h"
#    include "mugen/conf/CharacterClassRules.h"
#    include "mugen/conf/ProfessionRules.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/conf/tables/LoadoutTables.h"
#    include "mugen/conf/tables/ProfessionTables.h"
#    include "net/client_game.pb.h"
#    include "ui/widgets/common/MessageDialog.h"
#    include "ui/widgets/profession/ProfessionPanel.h"
#    include "ui/widgets/skill/SkillLocalState.h"

#    include <algorithm>
#    include <cstddef>
#    include <cstdint>
#    include <memory>
#    include <string>

namespace
{
using namespace gameui;
using namespace fairygui;
using Wire = net::NetRecoveryTransportTest;
constexpr int kConnection = 73;
constexpr int64_t kCharacter = 91000005001LL;

// 禁止按钮音效启动异步解码，直到界面和场景都已释放。
class ProfessionAudioScope
{
public:
    ProfessionAudioScope() { ax::AudioEngine::setEnabled(false); }
    ~ProfessionAudioScope() { ax::AudioEngine::setEnabled(m_wasEnabled); }

private:
    bool m_wasEnabled = ax::AudioEngine::isEnabled();
};

class ProfessionFixture
{
public:
    ProfessionFixture()
    {
        auto* director = ax::Director::getInstance();
        if (!director->getRenderView())
        {
            auto* view = ax::RenderViewImpl::createWithRect("ProfessionRetry", ax::Rect(0, 0, 1136, 640));
            REQUIRE(view);
            director->setRenderView(view);
            view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
        }
        m_previousRoot = GRoot::getInstance();
        m_previousForcedRoot = GRoot::_forceRefInst;
        m_context->create();
        m_scene = ax::Scene::create();
        REQUIRE(m_scene);
        AppContext::get().init(m_scene.get());
        m_scene->onEnter();
    }

    ~ProfessionFixture()
    {
        manager().closeAll();
        client().invalidateSession();
        skills().resetSession();
        m_scene->onExit();
        m_context.reset();
        m_scene.reset();
        GRoot::_forceRefInst = m_previousForcedRoot;
        CHECK(GRoot::getInstance() == m_previousRoot);
    }

    UIManager& manager() { return *AppContext::get().uiManager(); }
    net::NetClient& client() { return *AppContext::get().netClient(); }
    SkillLocalState& skills() { return SkillLocalState::instance(); }
    game::model::GameSessionModel& session() { return *AppContext::get().gameSession(); }
    int32_t serial() { return Wire::lastSerial(client()); }

    void selectCharacter()
    {
        auto& config = mugen::conf::Config::instance();
        REQUIRE((config.loaded() || config.load("/mugen/config/config.bin")));
        Wire::begin(client(), kConnection);
        Wire::event(client(), kConnection, net::YasioClient::Event::ConnectSuccess);
        REQUIRE(client().isConnected());
        Wire::captureProfessions(client());
        PB::Game::LoginResp login;
        login.set_player_id(1001);
        REQUIRE(session().setFromLoginResp(login, "profession-retry"));
        PB::Game::SelectCharacterResp selection;
        selection.mutable_inventory();
        auto* character = selection.mutable_character();
        character->set_character_id(kCharacter);
        character->set_name("ProfessionRetry");
        character->set_class_id(1);
        character->set_profession_id(11);
        character->set_level(60);
        // 完整空栏位避免首次登录自动提交装配，确保流水号只来自被测操作。
        for (const auto& slot : config.table<mugen::conf::HotbarSlotConfig>())
            character->add_skill_slots()->set_slot(static_cast<int32_t>(slot.id));
        REQUIRE(session().setSelectedFromSelectResp(selection, kCharacter));
        skills().hydrateFromCharacter(*character);
        REQUIRE(skills().characterId() == kCharacter);
        REQUIRE(skills().professionId() == character->profession_id());
        REQUIRE_FALSE(client().isBusy());
    }

    std::shared_ptr<ProfessionPanel> openPanel()
    {
        auto panel = manager().open<ProfessionPanel>().lock();
        REQUIRE(panel);
        REQUIRE(panel->getState() == UIState::Visible);
        REQUIRE(manager().getTopRenderedWidget() == panel.get());
        return panel;
    }

    void checkProfessionRequest(std::size_t count, int32_t targetId)
    {
        static_assert(static_cast<uint16_t>(PB::Game::ProfessionChangeReq::Id) == 1508);
        const auto& requests = Wire::professionRequests(client());
        REQUIRE(requests.size() == count);
        PB::Game::ProfessionChangeReq request;
        REQUIRE(request.ParseFromString(requests.back()));
        CHECK(request.profession_id() == targetId);
    }

    void failWrite(int32_t before)
    {
        REQUIRE(serial() == before + 1);
        REQUIRE(Wire::pending(client(), serial()));
        REQUIRE(skills().saving());
        // 合成连接没有 Yasio 通道，真实 writeFrame 失败后由超时队列报告确定未发送。
        Wire::tick(client());
        REQUIRE_FALSE(client().isBusy());
        REQUIRE_FALSE(skills().saving());
        REQUIRE_FALSE(skills().resultUnknown());
        REQUIRE(skills().hasConflict());
    }

    template<class Response>
    void acknowledge(int32_t before, const Response& response)
    {
        REQUIRE(serial() == before + 1);
        REQUIRE(Wire::pending(client(), serial()));
        Wire::sent(client(), serial());
        Wire::receive(client(), kConnection, serial(), response.SerializeAsString(), net::CMD_BUSINESS,
                      static_cast<uint16_t>(Response::Id));
        CHECK_FALSE(client().isBusy());
        CHECK_FALSE(skills().hasConflict());
        CHECK_FALSE(skills().resultUnknown());
    }

private:
    ProfessionAudioScope m_audio;
    std::unique_ptr<gameui::test::WidgetTestContext> m_context = std::make_unique<gameui::test::WidgetTestContext>();
    ax::RefPtr<ax::Scene> m_scene;
    GRoot* m_previousRoot = nullptr;
    GRoot* m_previousForcedRoot = nullptr;
};

GButton& control(ProfessionPanel& panel, const char* name)
{
    auto* container = panel.getChild<GComponent>("container");
    REQUIRE(container);
    auto* child = container->getChild(name);
    REQUIRE(child);
    auto* button = child->as<GButton>();
    REQUIRE(button);
    return *button;
}

void click(GButton& button)
{
    REQUIRE(button.isVisible());
    REQUIRE(button.isTouchable());
    button.dispatchEvent(UIEventType::Click);
}

void confirmRetry(UIManager& manager, const std::string& expected, const std::string& other)
{
    auto* dialog = dynamic_cast<MessageDialog*>(manager.getTopRenderedWidget());
    REQUIRE(dialog);
    for (auto property : {TweenPropType::Scale, TweenPropType::ScaleY})
    {
        auto* tween = GTween::getTween(dialog->getContent(), property);
        REQUIRE(tween);
        tween->kill(true);
    }
    REQUIRE(dialog->getState() == UIState::Visible);
    const std::string text(dialog->getChild<GLabel>("textContent")->getText());
    CAPTURE(text);
    CHECK(text.find(expected) != std::string::npos);
    CHECK(text.find(other) == std::string::npos);
    click(*dialog->getChild<GButton>("confirmButton"));
}
}  // namespace

TEST_SUITE("ProfessionRetry")
{
    TEST_CASE_FIXTURE(ProfessionFixture, "unsent profession keeps the selected card and confirms the same target")
    {
        selectCharacter();
        auto panel = openPanel();
        // 主动选择非默认卡，防止刷新时重置到第一项也误通过。
        auto& a = control(*panel, "choiceRight");
        auto& b = control(*panel, "choiceLeft");
        auto& submit = control(*panel, "confirmButton");
        const std::string nameA(a.getChild("nameText")->getText());
        const std::string nameB(b.getChild("nameText")->getText());
        REQUIRE_FALSE(nameA.empty());
        REQUIRE_FALSE(nameB.empty());
        REQUIRE(nameA != nameB);
        const auto classId = mugen::character_class::fromId(session().selectedCharacter.classID);
        REQUIRE(classId.has_value());
        const auto baseId = mugen::profession::baseProfession(*classId).id;
        const auto& rows = mugen::conf::Config::instance().table<mugen::conf::ProfessionConfig>();
        const auto target = std::find_if(rows.begin(), rows.end(), [&](const auto& row) {
            return row.name == nameA && row.baseClassId == *classId && row.parentProfessionId == baseId;
        });
        REQUIRE(target != rows.end());
        const auto targetId = static_cast<int32_t>(target->id);
        REQUIRE(targetId != skills().professionId());
        click(a);
        REQUIRE(a.isSelected());
        REQUIRE_FALSE(b.isSelected());
        const auto before = serial();
        click(submit);
        failWrite(before);
        checkProfessionRequest(1, targetId);
        const auto first = serial();
        // 即使卡已禁用，仍向真实监听器派发一次遗留点击。
        b.dispatchEvent(UIEventType::Click);
        CHECK(a.isSelected());
        CHECK_FALSE(b.isSelected());
        click(submit);
        REQUIRE(serial() == first);
        confirmRetry(manager(), nameA, nameB);
        checkProfessionRequest(2, targetId);

        PB::Game::ProfessionChangeResp reply;
        reply.set_profession_id(targetId);
        for (const auto& slot : mugen::conf::Config::instance().table<mugen::conf::HotbarSlotConfig>())
            reply.add_slots()->set_slot(static_cast<int32_t>(slot.id));
        acknowledge(first, reply);
        CHECK(skills().professionId() == targetId);
        CHECK(session().selectedCharacter.professionId == targetId);
    }

    TEST_CASE_FIXTURE(ProfessionFixture, "profession controls cannot submit or discard an unsent skill upgrade")
    {
        selectCharacter();
        const auto leaves = skills().allLeaves();
        const auto leaf = std::find_if(leaves.begin(), leaves.end(), [&](const auto& entry) {
            return skills().upgradeState(entry.leafId).canUpgrade;
        });
        REQUIRE(leaf != leaves.end());
        const auto before = serial();
        skills().upgradeLeaf(leaf->leafId, {});
        failWrite(before);
        const auto first = serial();
        auto panel = openPanel();
        REQUIRE(Wire::professionRequests(client()).empty());
        SUBCASE("submit cannot open a retry dialog")
        {
            auto& submit = control(*panel, "confirmButton");
            CHECK_FALSE(submit.isTouchable());
            submit.dispatchEvent(UIEventType::Click);
            CHECK(manager().getTopRenderedWidget() == panel.get());
        }
        SUBCASE("close cannot offer to discard the upgrade")
        {
            click(control(*panel, "closeButton"));
            CHECK_FALSE(manager().hasRenderedWidget());
        }
        CHECK(Wire::professionRequests(client()).empty());
        REQUIRE(serial() == first);
        REQUIRE(skills().hasConflict());
        manager().closeAll();
        // 原操作仍须可提交，并接受同一条目的权威升级结果。
        skills().retryDraft();
        CHECK(Wire::professionRequests(client()).empty());
        PB::Game::SkillUpgradeResp reply;
        reply.set_character_id(kCharacter);
        reply.set_profession_id(session().selectedCharacter.professionId);
        reply.set_leaf_id(leaf->leafId);
        reply.set_level(leaf->level + 1);
        acknowledge(first, reply);
        REQUIRE(skills().findLeaf(leaf->leafId));
        CHECK(skills().findLeaf(leaf->leafId)->level == reply.level());
    }
}
#endif
