#include "ui/battle/LocalBattleMode.h"

#include "axmol.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/render/battle/WorldPresenter.h"
#include "AppContext.h"
#include "core/event/EventDispatcher.h"
#include "core/event/GameEvents.h"
#include "mugen/sim/BattleBootstrap.h"
#include "mugen/sim/input/FrameInput.h"
#include "mugen/sim/present/PresentationEvent.h"
#include "mugen/sim/view/HudView.h"
#include "mugen/sim/view/WorldView.h"
#include "ui/battle/LocalLoadout.h"
#include "ui/battle/LocalRoleUtils.h"
#include "ui/widgets/pet/PetLocalState.h"
#include "imgui.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <utility>
#include <variant>

namespace gameui
{
class LocalBattleMode::WorldPresenterHolder
{
public:
    explicit WorldPresenterHolder(ax::Node& root) : root(&root), presenter(std::in_place, root) {}
    ~WorldPresenterHolder()
    {
        // AvatarPresenter::clear 会访问场景节点，必须在摘掉 root 之前销毁 presenter。
        presenter.reset();
        if (root)
            root->removeFromParent();
    }

    ax::Node* root;
    std::optional<mugen::WorldPresenter> presenter;
};

LocalBattleMode::LocalBattleMode() = default;

LocalBattleMode::LocalBattleMode(int32_t roomId) : m_roomId(roomId) {}

LocalBattleMode::LocalBattleMode(LocalBattleParams params)
    : m_roomId(params.roomId), m_copyId(params.copyId), m_roleId(params.roleId), m_petId(params.petId),
      m_autotestFrames(params.autotestFrames)
{}

LocalBattleMode::~LocalBattleMode() = default;

bool LocalBattleMode::init(ax::Node& screenRoot)
{
    if (m_initialized)
        onExit();
    m_presentationBatch.clear();
    m_accumulator     = 0.0f;
    m_debugPaused     = false;
    m_debugSingleStep = false;
    m_systemCommands.clear();
    m_roomMessage.clear();
    m_result.reset();
    m_lastHurtTarget = {};
    m_localPlayer    = {};

    auto& config     = mugen::conf::Config::instance();
    const auto* room = config.find<mugen::conf::RoomConfig>(m_roomId);
    if (!room)
    {
        AXLOGE("Room not found: {}", m_roomId);
        std::cerr << "Room not found\n";
        std::exit(1);
        return false;
    }
    mugen::sim::WorldSetup setup;
    setup.seed      = 1;
    setup.mode      = mugen::sim::WorldMode::Battle;
    setup.roomId    = m_roomId;
    setup.aiEnabled = true;
    setup.copyId    = m_copyId;
    std::optional<mugen::sim::PlayerSetup> playerSetup;
    if (m_roleId > 0)
    {
        // 命令行显式角色：创角职业基础默认装配。
        playerSetup = makeExplicitOfflinePlayerSetup(m_roleId);
        if (!playerSetup)
        {
            AXLOGE("LocalBattleMode: explicit role {} has no default loadout", m_roleId);
            return false;
        }
    }
    else
    {
        playerSetup = resolveSessionPlayerSetup();
        if (!playerSetup)
        {
            AXLOGE("LocalBattleMode: cannot resolve session player loadout");
            return false;
        }
    }
    playerSetup->slot  = 0;
    playerSetup->level = 1;
    setup.players.push_back(*playerSetup);
    const auto players     = mugen::sim::bootstrapBattle(m_world, setup);
    if (players.empty())
        return false;
    // 引导帧零也属于首个呈现批次，不能等下一 tick 清队列后再读取。
    m_presentationBatch.collect(m_world);
    const mugen::Entity player = players.front();
    auto* root = ax::Node::create();
    screenRoot.addChild(root, 10);
    m_presenter = std::make_unique<WorldPresenterHolder>(*root);
    m_presenter->presenter->loadMap(room->mapKey);
    m_presenter->presenter->prewarmEffects(setup);
    m_presenter->presenter->setFollowEntity(player);
    m_presenter->presenter->setPet(resolveFollowPetId());
    m_localPlayer = player;
    m_replay      = {};
    m_replay.configSchemaHash = mugen::conf::configSchemaHash();
    m_replay.setup = setup;
    m_initialized  = true;
    subscribeAppearanceEvents();
    AXLOGI("LocalBattleMode: ready (room={})", m_roomId);
    return true;
}

bool LocalBattleMode::presentationReady() const
{
    return m_initialized && m_presenter && m_presenter->presenter->presentationReady();
}

void LocalBattleMode::onUpdate(float delta)
{
    if (!m_initialized)
        return;
    m_accumulator    = std::min(m_accumulator + delta, 4.0f / 30.0f);
    uint32_t catchUp = 0;
    while (m_accumulator >= (1.0f / 30.0f) && catchUp < 4 && (!m_debugPaused || m_debugSingleStep))
    {
        m_touchInput.syncWarning(mugen::sim::view::readBossWarning(m_world));
        mugen::sim::FrameInput input;
        input.frame          = mugen::sim::view::worldFrame(m_world) + 1;
        input.systemCommands = std::move(m_systemCommands);
        m_systemCommands.clear();
        // 状态没变且无边沿时不发输入：缺输入 = 状态不变。
        if (m_sampler.hasChange())
            input.players.push_back(m_sampler.sample(0));
        m_world.tick(input);
        m_presentationBatch.collect(m_world);
        m_touchInput.syncWarning(mugen::sim::view::readBossWarning(m_world));
        for (const auto& event : mugen::sim::view::worldEvents(m_world))
        {
            using namespace mugen::sim;
            if (std::holds_alternative<HurtNumber>(event.payload))
            {
                const auto info = mugen::sim::view::readEntityRoleInfo(m_world, event.entity);
                if (info.valid && info.roleType != mugen::EntityRoleType::kHero)
                    m_lastHurtTarget = event.entity;
            }
            else if (std::holds_alternative<Victory>(event.payload))
            {
                m_roomMessage    = "Victory";
                const auto room = mugen::sim::view::readBattleRoom(m_world, m_localPlayer);
                if (!room.hasNextRoom)
                    latchResult(true);
            }
            else if (std::holds_alternative<Failure>(event.payload))
            {
                m_roomMessage = "Defeat";
                latchResult(false);
            }
            else if (const auto* warning = std::get_if<RoomWarning>(&event.payload))
            {
                m_roomMessage = warning->boss ? "Boss incoming" : "Warning";
            }
            else if (const auto* tip = std::get_if<Tips>(&event.payload))
                m_roomMessage = "Room tip: " + tip->text;
            else if (const auto* change = std::get_if<RoomStateChanged>(&event.payload))
                if (change->state == static_cast<int32_t>(mugen::RoomState::FightRevive))
                    m_roomMessage = "Revive available";
        }
        if (!m_replayPath.empty())
            m_replay.frames.push_back(input);
        m_accumulator -= 1.0f / 30.0f;
        ++catchUp;
        m_debugSingleStep = false;
    }
    m_presenter->presenter->presentEvents(m_presentationBatch.events(), m_world, m_accumulator * 30.0f, delta);
    m_presentationBatch.clear();
    if (m_autotestFrames > 0 && mugen::sim::view::worldFrame(m_world) >= static_cast<uint64_t>(m_autotestFrames))
    {
        const uint64_t hash = m_world.hash();
        AXLOGI("world hash {} {:016x}", m_autotestFrames, hash);
        std::cout << fmt::format("world hash {} {:016x}\n", m_autotestFrames, hash);
        std::cout.flush();
        std::exit(0);
    }
}

void LocalBattleMode::onExit()
{
    if (!m_replayPath.empty() && !m_replay.frames.empty())
    {
        m_replay.finalWorldHash = m_world.hash();
        std::string error;
        if (!m_replay.save(m_replayPath, error))
            AXLOGE("LocalBattleMode: replay save failed: {}", error);
    }
    if (auto* ed = AppContext::get().eventDispatcher())
        ed->unsubscribeAll(this);
    m_presenter.reset();
    m_presentationBatch.clear();
    m_accumulator = 0.0f;
    m_initialized = false;
}

void LocalBattleMode::latchResult(bool win)
{
    if (m_result)
        return;
    DungeonBattleResult result;
    result.win = win;
    const auto room       = mugen::sim::view::readBattleRoom(m_world, m_localPlayer);
    result.copyId         = room.copyId;
    result.roomId         = room.roomId;
    const int64_t seconds = room.gameSeconds.toInt();
    result.timeSec        = seconds > 0 ? static_cast<int32_t>(seconds) : 0;
    result.maxCombo       = room.maxCombo;
    result.maxEvaluate    = room.maxEvaluate;
    m_result = result;
    // 同一帧不再继续推进，结算界面打开前战斗停住。
    m_debugPaused = true;
}

void LocalBattleMode::subscribeAppearanceEvents()
{
    auto* ed = AppContext::get().eventDispatcher();
    if (!ed)
        return;
    auto refresh = [this]() { refreshLocalAppearance(); };
    ed->subscribe(game::GameEvent::FashionWornChanged, this, refresh);
    ed->subscribe(game::GameEvent::ArmamentAppearanceChanged, this, refresh);
    ed->subscribe(game::GameEvent::PetFollowChanged, this, [this]() { refreshFollowPet(); });
}

void LocalBattleMode::refreshLocalAppearance()
{
    if (!m_presenter || !m_initialized)
        return;
    if (!m_presenter->presenter->refreshLocalPlayerAppearance(m_world))
        AXLOGW("LocalBattleMode: refreshLocalPlayerAppearance skipped (avatar not ready)");
}

int32_t LocalBattleMode::resolveFollowPetId() const
{
    if (m_petId > 0)
        return m_petId;
    const int32_t activeId = PetLocalState::instance().activeId();
    return activeId > 0 ? activeId : 17102;
}

void LocalBattleMode::refreshFollowPet()
{
    if (!m_presenter || !m_initialized)
        return;
    m_presenter->presenter->setPet(resolveFollowPetId());
}

void LocalBattleMode::renderDebugPanel()
{
    if (m_initialized)
    {
        auto& debugDraw     = m_presenter->presenter->debugDraw();
        bool collisionDebug = debugDraw.enabled();
        m_debugPanel.render(m_world, m_debugPaused, m_debugSingleStep, collisionDebug);
        debugDraw.setEnabled(collisionDebug);

        const auto room = mugen::sim::view::readBattleRoom(m_world, m_localPlayer);
        ImGui::Begin("Room");
        ImGui::TextUnformatted(m_roomMessage.c_str());
        ImGui::Text("State %d", static_cast<int>(room.state));
        ImGui::Text("Wave %d / %d", room.wave, room.totalWaves);
        ImGui::Text("Revives %d / %d", room.usedRevives, room.maxRevives);
        ImGui::BeginDisabled(!room.reviving || room.failure);
        if (ImGui::Button("Revive"))
            m_systemCommands.push_back(mugen::sim::ReviveCommand{});
        ImGui::EndDisabled();
        if (ImGui::Button("Back to town"))
            requestReturnToTown();
        ImGui::End();
    }
}

void LocalBattleMode::toggleCollisionDebug()
{
    if (!m_initialized)
        return;
    auto& debugDraw = m_presenter->presenter->debugDraw();
    debugDraw.setEnabled(!debugDraw.enabled());
}

void LocalBattleMode::setKey(mugen::sim::InputKey key, bool down, mugen::sim::InputSource source,
                             uint32_t physicalId)
{
    if (source == mugen::sim::InputSource::Touch)
    {
        m_touchInput.syncWarning(mugen::sim::view::readBossWarning(m_world));
        m_touchInput.setKey(key, down);
    }
    else
        m_sampler.setKey(key, down, source, physicalId);
}

void LocalBattleMode::setDirectionKey(mugen::sim::DirectionKey key, bool down, mugen::sim::InputSource source,
                                      uint32_t physicalId)
{
    if (source == mugen::sim::InputSource::Touch)
    {
        m_touchInput.syncWarning(mugen::sim::view::readBossWarning(m_world));
        m_touchInput.setDirectionKey(key, down);
    }
    else
        m_sampler.setDirectionKey(key, down, source, physicalId);
}

}  // namespace gameui
