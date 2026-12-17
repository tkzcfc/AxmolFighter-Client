#include "ui/battle/LocalBattleMode.h"

#include "axmol.h"
#include "mugen/conf/CharacterClassRules.h"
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
      m_autotestFrames(params.autotestFrames), m_offlinePractice(params.offlinePractice), m_level(params.level),
      m_opponentRoleId(params.opponentRoleId), m_opponentLevel(params.opponentLevel),
      m_opponentPolicy(params.opponentPolicy)
{}

LocalBattleMode::~LocalBattleMode() = default;

bool LocalBattleMode::init(ax::Node& screenRoot)
{
    if (m_initialized)
        onExit();
    m_presentation.reset();
    m_controlsBlocked = false;
    m_presentationBatch.clear();
    m_accumulator     = 0.0f;
    m_debugPaused     = false;
    m_debugSingleStep = false;
    m_systemCommands.clear();
    m_roomMessage.clear();
    m_result.reset();
    m_resultPresented = false;
    m_hud = {};
    m_inputBoundary = {};
    m_sampler.releaseAll();
    m_sampler.resetBaseline(mugen::sim::InputDirection::Neutral, mugen::sim::InputKey::None);
    m_localPlayer    = {};
    m_opponentPlayer = {};
    // 默认手动开战：自动战斗只在 HUD 开关显式开启后生效。
    m_autoFight.stop();
    m_opponentAutoFight.stop();
    m_opponentSampler.releaseAll();

    auto& config     = mugen::conf::Config::instance();
    const auto* room = config.find<mugen::conf::RoomConfig>(m_roomId);
    if (!room)
    {
        AXLOGE("Room not found: {}", m_roomId);
        std::cerr << "Room not found\n";
        std::exit(1);
        return false;
    }
    if (m_offlinePractice &&
        std::any_of(room->monsterIds.begin(), room->monsterIds.end(), [](const int32_t id) { return id > 0; }))
    {
        AXLOGE("LocalBattleMode: offline practice requires a room without configured monsters (room={})", m_roomId);
        return false;
    }
    mugen::sim::WorldSetup setup;
    setup.seed      = 1;
    setup.mode      = mugen::sim::WorldMode::Battle;
    setup.roomId    = m_roomId;
    setup.pvp       = m_offlinePractice;
    setup.aiEnabled = !m_offlinePractice;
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
    if (m_level > 0)
        playerSetup->level = m_level;
    playerSetup->slot = 0;
    if (m_offlinePractice)
        playerSetup->camp = 2;
    setup.players.push_back(*playerSetup);

    if (m_offlinePractice)
    {
        int32_t opponentRoleId = m_opponentRoleId > 0 ? m_opponentRoleId : m_roleId;
        if (opponentRoleId <= 0)
        {
            const auto localRoleId = resolveLocalPlayerRoleId();
            if (localRoleId)
                opponentRoleId = *localRoleId;
        }
        if (opponentRoleId <= 0 || m_opponentLevel <= 0)
        {
            AXLOGE("LocalBattleMode: offline practice requires an opponent role and positive level");
            return false;
        }
        auto opponentSetup = makeExplicitOfflinePlayerSetup(opponentRoleId);
        if (!opponentSetup)
        {
            AXLOGE("LocalBattleMode: explicit offline opponent role {} has no default loadout", opponentRoleId);
            return false;
        }
        opponentSetup->slot = 1;
        opponentSetup->level = m_opponentLevel;
        opponentSetup->camp = 8;
        opponentSetup->isAi = false;
        setup.players.push_back(*opponentSetup);
    }
    const auto players     = mugen::sim::bootstrapBattle(m_world, setup);
    if (players.empty() || (m_offlinePractice && players.size() != 2))
        return false;
    // 引导帧零也属于首个呈现批次，不能等下一 tick 清队列后再读取。
    m_presentationBatch.collect(m_world);
    const mugen::Entity player = players.front();
    auto* root = ax::Node::create();
    screenRoot.addChild(root, 10);
    m_presenter = std::make_unique<WorldPresenterHolder>(*root);
    // loadMap 仍是预载包装；候选暂存与失败保留已发布房间由 WorldPresenter 拥有。
    m_presenter->presenter->loadMap(room->mapKey);
    m_presenter->presenter->prewarmEffects(setup);
    m_presenter->presenter->setFollowEntity(player);
    mugen::sim::view::ViewerContext viewer;
    const auto currentViewer = mugen::sim::view::playerEntity(m_world, 0);
    if (currentViewer.value != 0)
        viewer = currentViewer;
    m_presenter->presenter->setViewerContext(viewer);
    m_presenter->presenter->setPet(resolveFollowPetId());
    m_localPlayer = player;
    if (m_offlinePractice)
    {
        m_opponentPlayer = players[1];
        switch (m_opponentPolicy)
        {
        case OfflineOpponentPolicy::ChaseAndTap:
            m_opponentAutoFight.reset();
            break;
        }
    }
    m_replay      = {};
    m_replay.configSchemaHash = mugen::conf::configSchemaHash();
    m_replay.setup = setup;
    m_initialized  = true;
    syncControlFreeze(false);
    subscribeAppearanceEvents();
    AXLOGI("LocalBattleMode: ready (room={})", m_roomId);
    return true;
}

bool LocalBattleMode::presentationReady() const
{
    return m_initialized && m_presenter && m_presenter->presenter->presentationReady();
}

bool LocalBattleMode::retryPresentation(uint64_t candidate)
{
    return m_initialized && m_presentation.retry(*m_presenter->presenter, candidate);
}

void LocalBattleMode::acknowledgeReveal(uint64_t batch)
{
    const bool wasFrozen = gameplayControlsFrozen();
    m_presentation.reveal(batch);
    syncControlFreeze(wasFrozen);
}

void LocalBattleMode::setControlsBlocked(bool blocked)
{
    const bool wasFrozen = gameplayControlsFrozen();
    m_controlsBlocked = blocked;
    if (blocked)
        m_autoFight.observeWorld(m_world, m_localPlayer);
    syncControlFreeze(wasFrozen);
}

bool LocalBattleMode::gameplayControlsFrozen() const
{
    // 追帧中途可能已经切房，此时 present 尚未看到新入口。
    return m_controlsBlocked || m_presentation.frozen() || m_hud.frozen() ||
           delivery().map != mugen::sim::view::readMapPresentation(m_world);
}

void LocalBattleMode::syncControlFreeze(bool wasFrozen)
{
    const bool frozen = gameplayControlsFrozen();
    if (wasFrozen == frozen)
        return;
    // HUD 也能直接写入触屏采样器，揭盖时丢弃遮挡期间产生的触点和边沿。
    if (!frozen)
    {
        if (m_sampler.hasChange())
            m_inputBoundary.freeze(m_sampler, m_touchInput);
        return;
    }
    m_inputBoundary.freeze(m_sampler, m_touchInput);
    // 冻结期间 updateFrame 不采样自动输入；保留开关状态，让临时冻结结束后继续自动战斗。
    // 剧情恢复与已确认的回城仍须由下一次逻辑步处理。
    std::erase_if(m_systemCommands, [](const auto& command) {
        return std::holds_alternative<mugen::sim::ReviveCommand>(command);
    });
}

void LocalBattleMode::onUpdate(float delta)
{
    if (updateFrame(delta))
        std::exit(0);
}

bool LocalBattleMode::updateFrame(float delta)
{
    if (!m_initialized)
        return false;
    m_accumulator    = std::min(m_accumulator + delta, 4.0f / 30.0f);
    uint32_t catchUp = 0;
    const auto targetReached = [this]() {
        return m_autotestFrames > 0 && mugen::sim::view::worldFrame(m_world) >= static_cast<uint64_t>(m_autotestFrames);
    };
    while (m_accumulator >= (1.0f / 30.0f) && catchUp < 4 && (!m_debugPaused || m_debugSingleStep) && !targetReached())
    {
        const bool frozen = gameplayControlsFrozen();
        m_touchInput.syncWarning(mugen::sim::view::readBossWarning(m_world));
        mugen::sim::FrameInput input;
        input.frame          = mugen::sim::view::worldFrame(m_world) + 1;
        input.systemCommands = std::move(m_systemCommands);
        m_systemCommands.clear();
        if (const auto neutral = m_inputBoundary.pendingNeutral(0))
            input.players.push_back(*neutral);
        else if (frozen && !m_offlinePractice)
            // 普通手动模式无操作时也逐帧提交槽位 0，保持首屏输入与单步回放一致。
            input.players.emplace_back();
        else if (!frozen && m_offlinePractice)
        {
            if (m_sampler.hasChange())
                input.players.push_back(m_sampler.sample(0));
        }
        else if (!frozen)
        {
            if (const auto playerInput = m_autoFight.sample(m_world, m_localPlayer, m_sampler))
                input.players.push_back(*playerInput);
        }
        if (frozen && m_offlinePractice)
        {
            // 缺席会沿用练习对手上一步的追击方向。
            input.players.emplace_back().slot = 1;
        }
        else if (m_offlinePractice)
        {
            if (const auto opponentInput =
                    m_opponentAutoFight.sample(m_world, m_opponentPlayer, m_opponentSampler))
            {
                auto inputForOpponent = *opponentInput;
                inputForOpponent.slot = 1;
                input.players.push_back(inputForOpponent);
            }
        }
        if (!m_world.tick(input))
        {
            AXLOGE("World rejected frame input");
            break;
        }
        // 在输入采样与待提交 Neutral 分支之后观察新世界，避免中和帧错过状态变化。
        m_autoFight.observeWorld(m_world, m_localPlayer);
        if (!input.players.empty() && input.players.front().slot == 0)
            m_inputBoundary.submitted(input.players.front());
        m_presentationBatch.collect(m_world);
        m_touchInput.syncWarning(mugen::sim::view::readBossWarning(m_world));
        for (const auto& event : mugen::sim::view::worldEvents(m_world))
        {
            using namespace mugen::sim;
            if (std::holds_alternative<Victory>(event.payload))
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
            else if (const auto* change = std::get_if<RoomStateChanged>(&event.payload))
                if (change->state == static_cast<int32_t>(mugen::RoomState::FightRevive))
                    m_roomMessage = "Revive available";
        }
        if (!m_replayPath.empty())
            m_replay.frames.push_back(input);
        m_accumulator -= 1.0f / 30.0f;
        ++catchUp;
        m_debugSingleStep = false;
        syncControlFreeze(frozen);
    }
    mugen::sim::view::ViewerContext viewer;
    const auto currentViewer = mugen::sim::view::playerEntity(m_world, 0);
    if (currentViewer.value != 0)
        viewer = currentViewer;
    m_presenter->presenter->setViewerContext(viewer);
    (void)m_presenter->presenter->textEpoch();
    const bool frozen = gameplayControlsFrozen();
    const auto ack = m_presentation.present(*m_presenter->presenter, m_presentationBatch.events(), m_world,
                                            m_accumulator * 30.0f, delta);
    applyPresentationAck(ack);
    syncControlFreeze(frozen);
    if (targetReached())
    {
        const auto frame = mugen::sim::view::worldFrame(m_world);
        const uint64_t hash = m_world.hash();
        AXLOGI("world hash {} {:016x}", frame, hash);
        std::cout << fmt::format("world hash {} {:016x}\n", frame, hash);
        std::cout.flush();
        return true;
    }
    return false;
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
    if (m_presenter)
        m_presenter->presenter->resetTextPresentation();
    m_inputBoundary.freeze(m_sampler, m_touchInput);
    m_systemCommands.clear();
    m_presentation.reset();
    m_controlsBlocked = false;
    m_autoFight.stop();
    m_opponentAutoFight.stop();
    m_opponentSampler.releaseAll();
    m_opponentPlayer = {};
    m_hud = {};
    m_inputBoundary = {};
    m_resultPresented = false;
    m_presenter.reset();
    m_presentationBatch.clear();
    m_accumulator = 0.0f;
    m_initialized = false;
}

std::uint64_t LocalBattleMode::textEpoch() const noexcept
{
    return m_presenter ? m_presenter->presenter->textEpoch() : 0;
}

std::vector<mugen::sim::PresentationEvent> LocalBattleMode::takeTextBatch()
{
    // 揭盖前的破坏性读取必须保持表现层待交付队列不变。
    if (!textPresentationRevealed() || !m_presenter)
        return {};
    return m_presenter->presenter->takeTextBatch();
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
    m_resultPresented = false;
    // 结算暂停后不会再采样玩家输入，须在胜负确定的当帧关闭自动。
    m_autoFight.stop();
    m_debugPaused = true;
}

void LocalBattleMode::applyPresentationAck(PresentationAck ack)
{
    const auto revision = m_presenter->presenter->publishedRevision();
    m_hud.apply(ack, revision, m_world, localPlayer(), m_presentationBatch.events());
    if (ack == PresentationAck::Presented && m_result)
        m_resultPresented = true;
    m_presentationBatch.consumeIfPresented(ack);
}

const mugen::sim::World& LocalBattleMode::hudWorld() const
{
    if (m_hud.published())
        return m_hud.world();
    return m_world;
}

mugen::Entity LocalBattleMode::hudLocalPlayer() const
{
    if (m_hud.published())
        return m_hud.player();
    return localPlayer();
}

void LocalBattleMode::subscribeAppearanceEvents()
{
    auto* ed = AppContext::get().eventDispatcher();
    if (!ed)
        return;
    auto refresh = [this]() { refreshLocalAppearance(); };
    ed->subscribe(game::GameEvent::FashionWornChanged, this, refresh);
    ed->subscribe(game::GameEvent::ProfessionAppearanceChanged, this, refresh);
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

void LocalBattleMode::renderDebugPanel(const std::function<void()>& onLeave)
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
            requestRevive();
        ImGui::EndDisabled();
        if (ImGui::Button("Back to town"))
            onLeave();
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

void LocalBattleMode::requestStoryBegin(std::int64_t storyId)
{
    m_systemCommands.push_back(mugen::sim::StoryBeginCommand{storyId});
}

void LocalBattleMode::requestStoryResume()
{
    m_systemCommands.push_back(mugen::sim::StoryResumeCommand{});
}

int32_t LocalBattleMode::storyRoleClassId() const
{
    const auto info = mugen::sim::view::readEntityRoleInfo(m_world, m_localPlayer);
    if (!info.valid)
        return 0;
    const auto cls = mugen::character_class::fromRoleId(info.roleId);
    return cls ? static_cast<int32_t>(*cls) : 0;
}

void LocalBattleMode::setKey(mugen::sim::InputKey key, bool down, mugen::sim::InputSource source,
                             uint32_t physicalId)
{
    if (gameplayControlsFrozen() && down)
        return;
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
    if (gameplayControlsFrozen() && down)
        return;
    if (source == mugen::sim::InputSource::Touch)
    {
        m_touchInput.syncWarning(mugen::sim::view::readBossWarning(m_world));
        m_touchInput.setDirectionKey(key, down);
    }
    else
        m_sampler.setDirectionKey(key, down, source, physicalId);
}

}  // namespace gameui
