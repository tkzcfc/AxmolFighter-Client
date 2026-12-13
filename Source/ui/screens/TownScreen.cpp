#include "TownScreen.h"
#include "mugen/sim/town/TownCommands.h"
#include "ui/battle/LocalPresentationBatch.h"

#include "AppContext.h"
#include "DungeonSelectScreen.h"
#include "GameScreen.h"
#include "model/GameSessionModel.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/render/battle/WorldPresenter.h"
#include "core/event/EventDispatcher.h"
#include "core/event/GameEvents.h"
#include "mugen/sim/input/FrameInput.h"
#include "mugen/sim/view/WorldView.h"
#include "resource/builtin/MapResource.h"
#include "resource/builtin/SpineResource.h"
#include "ui/battle/LocalRoleUtils.h"
#include "ui/input/InputFocus.h"
#include "ui/core/FeatureEntry.h"
#include "ui/party/PartyInvitePrompt.h"
#include "ui/party/TeamPanel.h"
#include "mugen/render/spine/MgSkeletonAnimation.h"
#include "fairygui/GLoader3D.h"
#include "ui/widgets/common/MessageDialog.h"
#include "ui/widgets/settings/ClickRunModePanel.h"
#include "ui/town/TownFixed.h"
#include "ui/town/TownSync.h"
#include "ui/town/TownNpcInteraction.h"
#include "ui/town/NpcInteractionData.h"
#include "ui/widgets/pet/PetLocalState.h"
#include "mugen/conf/BattleConst.h"

#include "imgui.h"

#include <net/client_game.pb.h>
#include <net/client_town.pb.h>

#include <algorithm>
#include <chrono>
#include <optional>
#include <random>

using namespace mugen;

namespace gameui
{

namespace
{
PresentationAck mapPresentationAck(mugen::PresentationStatus status)
{
    switch (status)
    {
    case mugen::PresentationStatus::Preparing:
        return PresentationAck::Preparing;
    case mugen::PresentationStatus::Presented:
        return PresentationAck::Presented;
    case mugen::PresentationStatus::Failed:
        return PresentationAck::Failed;
    }
}

constexpr int32_t DEFAULT_TOWN_ID = 41;
// 移动上报频率上限（10 Hz）。
constexpr float REPORT_INTERVAL   = 1.0f / 10.0f;
constexpr float LOGIC_DT          = 1.0f / 30.0f;
constexpr float MAIN_MENU_SLIDE_TIME = 0.25f;
constexpr int32_t kDestTypeFunction = 1;
constexpr int32_t kDestTypeCity     = 5;

int32_t uiRandom(int32_t minimum, int32_t maximum)
{
    static std::mt19937 random(std::random_device{}());
    return std::uniform_int_distribution<int32_t>(minimum, maximum)(random);
}

int64_t monotonicNowMs()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

bool canEnterDuel(PartySessionIdentity identity)
{
    const auto& session = *AppContext::get().gameSession();
    return session.party.matches(identity) && session.account.playerID == identity.playerId.value &&
           session.selectedCharacter.characterID == identity.characterId &&
           session.selectedCharacterID == identity.characterId && !session.party.dungeonParticipation();
}
}  // namespace

class TownScreen::WorldPresenterHolder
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

void TownScreen::onPrepareLoad()
{
    setLoadingMessage("正在进入城镇…");
    const auto* town = conf::Config::instance().find<conf::TownConfig>(m_boot.townId);
    if (!town || town->mapKey.empty())
        return;
    std::string layer = town->mapKey;
    if (!layer.ends_with(".layer"))
        layer = "/mugen/map/" + layer + ".layer";
    else if (!layer.starts_with("/"))
        layer.insert(layer.begin(), '/');
    getResourceLoader().add<gameres::MapResource>(layer);
    for (const int32_t portalId : town->portalIds)
    {
        const auto* portalRow = conf::Config::instance().find<conf::PortalConfig>(portalId);
        if (portalRow && portalRow->resSpineId > 0)
            getResourceLoader().add<gameres::SpineResource>(portalRow->resSpineId);
    }
    for (const int32_t npcId : town->npcIds)
    {
        const auto* npc = conf::Config::instance().find<conf::NpcConfig>(npcId);
        if (!npc)
            continue;
        if (npc->resSpineId > 0)
            getResourceLoader().add<gameres::SpineResource>(npc->resSpineId);
        if (npc->resSpineIdExt > 0)
            getResourceLoader().add<gameres::SpineResource>(npc->resSpineIdExt);
        if (npc->shadow > 0)
            getResourceLoader().add<gameres::SpineResource>(2203);
    }
}

TownScreen::TownScreen() : TownScreen(TownBootParams{}) {}

TownScreen::~TownScreen()
{
    stopTownSync();
    if (m_npcInteraction)
        m_npcInteraction->shutdown();
}

void TownScreen::stopTownSync()
{
    if (!m_townSync)
        return;
    // 推送监听挂在页面上，初始化失败时页面仍可能存活。先撤销回调，再释放同步器和表现层。
    m_entryRetryLifetime.reset();
    detach();
    m_townSync->clear();
    m_townSync.reset();
}

TownScreen::TownScreen(TownBootParams boot) : m_boot(std::move(boot))
{
    const auto& session = *AppContext::get().gameSession();
    m_identity = session.party.identity();
    m_playerId = session.account.playerID;
    m_characterId = session.selectedCharacter.characterID;
    if (m_boot.townId <= 0)
        m_boot.townId = DEFAULT_TOWN_ID;
    m_townSync = std::make_unique<TownSync>(m_world, *this);
    if (m_boot.serverReturn)
        m_enterId = m_townSync->beginServerEnterAttempt(m_boot.serverReturn->enterId);
    // 构造时接收加载窗口内的增量；入场编号必须先于监听生效。
    m_townSync->start();
}

bool TownScreen::sameSession() const
{
    const auto& session = *AppContext::get().gameSession();
    return session.party.identity() == m_identity && session.account.playerID == m_playerId &&
           session.selectedCharacter.characterID == m_characterId && session.selectedCharacterID == m_characterId;
}

bool TownScreen::isCurrentTown() const
{
    return getScreenManager()->getCurrentScreen() == this && !getScreenManager()->isLeaving(*this) && sameSession();
}

void TownScreen::onEnter()
{
    Super::onEnter();
    if (!sameSession())
    {
        stopTownSync();
        return;
    }
    m_entryRetryLifetime = std::make_shared<EntryRetryLifetime>(EntryRetryLifetime{this});
    bindMainMenuUi();
    bindJoystick();
    if (!initTown())
    {
        stopTownSync();
        m_presenter.reset();
        MessageDialog::showGlobal("初始化失败", []() { ax::Director::getInstance()->end(); });
        return;
    }
    subscribeAppearanceEvents();
    addMessagePushReceiver();
    // 组队副本返城：服务端已代办入场，直接落地权威场景；否则走本地请求。
    if (m_boot.serverReturn)
        applyServerReturn();
    else
        sendEnterScene();
}

void TownScreen::onExit()
{
    stopTownSync();
    if (m_npcInteraction)
        m_npcInteraction->shutdown();
    m_npcInteraction.reset();
    if (m_mainMenu)
    {
        GTween::kill(m_mainMenu, TweenPropType::None, false);
        destroyMainMenu();
    }
    if (m_maskLayer)
    {
        m_maskLayer->setVisible(false);
        m_maskLayer->setTouchable(false);
    }
    m_mainMenuAnimating = false;
    m_joystick.release();
    if (InputFocus::sampler() == &m_sampler)
    {
        InputFocus::releaseHeld();
        InputFocus::setSampler(nullptr);
    }

    if (m_keyboardListener)
    {
        ax::Director::getInstance()->getEventDispatcher()->removeEventListener(m_keyboardListener);
        m_keyboardListener = nullptr;
    }
    if (auto* ed = AppContext::get().eventDispatcher())
        ed->unsubscribeAll(this);
    m_presenter.reset();
    m_presentationBatch.clear();
    m_lastAck = PresentationAck::Preparing;
    m_hasPublishedPresentation = false;
    m_entryFailureShown = false;
    m_freezeHeldReleased = false;
    m_initialized = false;
    m_enteredScene = false;
    m_pendingEnterNetworkError.reset();
    m_pendingCorrection.reset();
    Super::onExit();
}

void TownScreen::onUpdate(float delta)
{
    if (!m_initialized || !isCurrentTown())
        return;
    if (m_pendingEnterNetworkError)
        presentEnterNetworkError();
    if (InputFocus::sampler() != &m_sampler)
    {
        cancelNpcInteraction();
        bindNpcInputFocus();
    }
    applyLocalCorrection();
    m_accumulator    = std::min(m_accumulator + delta, 4.0f * LOGIC_DT);
    uint32_t catchUp = 0;
    const bool frozen = gameplayControlsFrozen();
    if (frozen)
    {
        if (!m_freezeHeldReleased)
        {
            // 不走 InputFocus::releaseHeld：失焦回调会取消 NPC 对话。冻结只松开方向按住。
            m_joystick.release();
            m_sampler.releaseAll();
            m_freezeHeldReleased = true;
        }
    }
    else
        m_freezeHeldReleased = false;
    while (m_accumulator >= LOGIC_DT && catchUp < 4)
    {
        m_townSync->tick(LOGIC_DT);
        mugen::sim::FrameInput input;
        input.frame = mugen::sim::view::worldFrame(m_world) + 1;
        // 进入场景前不把本地控制输入喂进模拟：避免在服务器尚未就绪时移动，
        // 使首帧上报被服务器按出生点钳制。状态没变且无边沿时不发输入。
        // 冻结后仍采样：把上升沿收成的松开交给模拟，避免缺席槽位沿用走动。
        if (const auto hero = localNpcHero())
            if (const auto player = m_npcInteraction->sample(*hero, m_sampler, m_enteredScene))
                input.players.push_back(*player);
        input.puppetUpdates = m_townSync->takePuppetUpdates();
        if (!m_world.tick(input))
        {
            AXLOGE("World rejected frame input");
            break;
        }
        if (m_enteredScene)
            if (const auto hero = localNpcHero())
                m_npcInteraction->observeContacts(*hero);
        m_presentationBatch.collect(m_world);
        m_accumulator -= LOGIC_DT;
        ++catchUp;
    }
    m_townSync->updatePresentation(m_localEntity, m_selectedPlayerId, m_interactingPlayerId);
    (void)m_presenter->presenter->textEpoch();
    const auto status =
        m_presenter->presenter->presentEvents(m_presentationBatch.events(), m_world, m_accumulator / LOGIC_DT, delta);
    applyPresentationAck(mapPresentationAck(status));
    presentEntryFailure();
    if (m_enteredScene && m_initialized)
        updatePortalTriggers();
    // 传送与进副本都延迟提交，本帧就要停止原城镇的交互和上报。
    if (!isCurrentTown())
        return;
    updatePartyInvitation();
    if (isCurrentTown())
        reportLocalState(delta);
}

bool TownScreen::isReadyToReveal() const
{
    return m_initialized && isCurrentTown() && m_hasPublishedPresentation && m_presenter &&
           m_presenter->presenter->presentationReady();
}

void TownScreen::applyPresentationAck(PresentationAck ack)
{
    m_lastAck = ack;
    if (ack == PresentationAck::Presented)
        m_hasPublishedPresentation = true;
    m_presentationBatch.consumeIfPresented(ack);
}

void TownScreen::presentEntryFailure()
{
    if (m_entryFailureShown || m_lastAck != PresentationAck::Failed)
        return;
    m_entryFailureShown = true;
    if (!m_hasPublishedPresentation)
    {
        setLoadingMessage("场景准备失败");
        const std::weak_ptr<EntryRetryLifetime> weak = m_entryRetryLifetime;
        MessageDialog::show("无法进入场景，请返回。", [weak]() {
            const auto lifetime = weak.lock();
            if (!lifetime)
                return;
            auto& town = *lifetime->screen;
            town.m_entryFailureShown = false;
            if (town.isCurrentTown() && !town.m_hasPublishedPresentation && town.m_lastAck == PresentationAck::Failed)
                town.getScreenManager()->switchFrom<TownScreen>(town, town.m_boot);
        });
        return;
    }
    MessageDialog::show("无法进入场景，请返回。");
}

void TownScreen::bindMainMenuUi()
{
    m_maskLayer      = getChild<GComponent>("maskLayer");
    m_mainMenuButton = getChild<GComponent>("mainMenuButton");

    m_maskLayer->setVisible(false);
    m_maskLayer->setTouchable(false);
    m_mainMenuButton->setTouchable(true);

    setupMainMenuButtonIcon();

    const std::weak_ptr<EntryRetryLifetime> weak = m_entryRetryLifetime;
    addClickListener(m_mainMenuButton, [weak](EventContext* event) {
        if (const auto owner = weak.lock())
            owner->screen->onClickMainMenuButton(event);
    });
    addClickListener(m_maskLayer, [weak](EventContext*) {
        if (const auto owner = weak.lock(); owner && owner->screen->isCurrentTown())
            owner->screen->getScreenManager()->requestBack();
    });
}

void TownScreen::setupMainMenuButtonIcon()
{
    auto* loader = m_mainMenuButton->getChild("loaderIcon")->as<GLoader3D>();
    AXASSERT(loader, "TownScreen: mainMenuButton.loaderIcon missing");

    // 主城菜单角色 spine（设计动画名：animation / animation2）。
    constexpr const char* kSkel = "/mugen/spine/ui/afy_maincity/ui_tx_zhucheng_renwucaidan.skel";
    auto* skeleton = mugen::MgSkeletonAnimation::createFromCache(kSkel);
    if (!skeleton)
    {
        AXLOGW("TownScreen: failed to load main menu spine '{}'", kSkel);
        return;
    }

    // Fit the ~100x100 loader; spine atlas is large (1024x2048).
    constexpr float kScale = 0.22f;
    skeleton->setScale(kScale);
    skeleton->setPosition(loader->getWidth() * 0.5f, 8.0f);
    skeleton->setAnimation(0, "animation", true);
    skeleton->setAutoUpdate(true);
    loader->setContent(skeleton);
    AXLOGI("TownScreen: main menu button spine loaded");
}

void TownScreen::onClickMainMenuButton(EventContext*)
{
    if (!isCurrentTown() || m_mainMenuAnimating || m_mainMenu ||
        getScreenManager()->getUIManager()->getTopRenderedWidget())
        return;
    openMainMenu();
}

void TownScreen::onBack()
{
    if (!isCurrentTown() || m_showDuelInvite || m_duelPopupVisible || m_mainMenuAnimating || !m_mainMenu)
        return;
    closeMainMenu();
}

void TownScreen::setMainMenuInteractive(bool enabled)
{
    if (m_mainMenu)
        m_mainMenu->setTouchable(enabled);
    if (m_maskLayer)
        m_maskLayer->setTouchable(enabled);
}

void TownScreen::layoutMainMenu(bool offscreen)
{
    const float screenW = getContent()->getWidth();
    const float screenH = getContent()->getHeight();
    const float designH = m_mainMenu->getHeight();
    const float scale   = screenH / designH;
    m_mainMenu->setScale(scale, scale);

    const float scaledW = m_mainMenu->getWidth() * scale;
    const float endX    = screenW - scaledW;
    const float startX  = screenW;
    m_mainMenu->setPosition(offscreen ? startX : endX, 0.0f);
}

void TownScreen::bindMainMenuFeatureButtons()
{
    const std::weak_ptr<EntryRetryLifetime> weak = m_entryRetryLifetime;
    const auto active = [weak, menu = m_mainMenu]() {
        const auto owner = weak.lock();
        if (!owner)
            return false;
        auto& town = *owner->screen;
        return town.m_mainMenu == menu && !town.m_mainMenuAnimating && town.isCurrentTown() &&
               town.getContent()->isVisible() && !town.getScreenManager()->getUIManager()->getTopRenderedWidget();
    };
    auto bind = [this, active](const char* childName, FeatureId featureId) {
        auto* button = m_mainMenu->getChild(childName)->as<GComponent>();
        AXASSERT(button, ("MainMenu child not found: " + std::string(childName)).c_str());
        addClickListener(button, [this, active, featureId](EventContext*) {
            if (!active())
                return;
            FeatureEntry::open(featureId);
            closeMainMenu();
        });
    };

    bind("dressButton", FeatureId::Dress);
    bind("weaponButton", FeatureId::Weapon);
    bind("skillButton", FeatureId::Skill);
    bind("petButton", FeatureId::Pet);
    bind("professionButton", FeatureId::Profession);

    // 主菜单副本入口：节点名冻结为 dungeonButton；发布包尚未包含该节点时整体跳过并只告警一次。
    if (auto* dungeonButton = m_mainMenu->getChild("dungeonButton"))
    {
        addClickListener(dungeonButton, [this, active](EventContext*) {
            if (!active())
                return;
            // 菜单入口不带门上下文：Stage 全量可见目录；返城来源取当前站位。
            openDungeonSelect(DungeonEntryCategory::Stage);
            closeMainMenu();
        });
    }
    else
    {
        static bool s_warnedMissingDungeonButton = false;
        if (!s_warnedMissingDungeonButton)
        {
            s_warnedMissingDungeonButton = true;
            AXLOGW("TownScreen: dungeonButton is missing in published Screen_Town.fui; skipping dungeon menu entry");
        }
    }

    // 主菜单组队入口：与其它功能入口同级的必备节点。
    auto* teamButton = m_mainMenu->getChild("teamButton")->as<GButton>();
    AXASSERT(teamButton, "MainMenu teamButton is required");
    addClickListener(teamButton, [this, active](EventContext*) {
        if (!active())
            return;
        cancelNpcInteraction();
        m_joystick.release();
        InputFocus::releaseHeld();
        getScreenManager()->getUIManager()->open<TeamPanel>();
        closeMainMenu();
    });

    auto* setupButton = m_mainMenu->getChild("setupButton")->as<GButton>();
    AXASSERT(setupButton, "MainMenu setupButton is required");
    addClickListener(setupButton, [this, active](EventContext*) {
        if (!active())
            return;
        cancelNpcInteraction();
        m_joystick.release();
        InputFocus::releaseHeld();
        ClickRunModePanel::show();
        closeMainMenu();
    });
}

void TownScreen::refreshMainMenuPlayerInfo()
{
    auto* session = AppContext::get().gameSession();
    if (!session || !m_mainMenu)
        return;

    auto* nameText  = m_mainMenu->getChild("nameText")->as<GTextField>();
    auto* levelText = m_mainMenu->getChild("levelText")->as<GTextField>();
    nameText->setText(session->selectedCharacter.name);
    levelText->setText(fmt::format("{}级", session->selectedCharacter.level));
}

void TownScreen::openMainMenu()
{
    if (m_mainMenu || m_mainMenuAnimating)
        return;

    cancelNpcInteraction();
    m_joystick.release();

    m_maskLayer->setVisible(true);
    m_mainMenu = UIPackage::createObject("Screen_Town", "MainMenu")->as<GComponent>();
    getContent()->addChild(m_mainMenu);

    bindMainMenuFeatureButtons();
    refreshMainMenuPlayerInfo();
    layoutMainMenu(true);

    const float screenW = getContent()->getWidth();
    const float scaledW = m_mainMenu->getWidth() * m_mainMenu->getScaleX();
    const float startX  = screenW;
    const float endX    = screenW - scaledW;

    m_mainMenuAnimating = true;
    setMainMenuInteractive(false);

    const std::weak_ptr<EntryRetryLifetime> weak = m_entryRetryLifetime;
    GTween::to(startX, endX, MAIN_MENU_SLIDE_TIME)
        ->setEase(EaseType::CubicOut)
        ->setTarget(m_mainMenu, TweenPropType::X)
        ->onComplete([this, weak, menu = m_mainMenu]() {
            if (weak.expired() || m_mainMenu != menu || !sameSession())
                return;
            m_mainMenuAnimating = false;
            setMainMenuInteractive(true);
        });
}

void TownScreen::closeMainMenu()
{
    if (!m_mainMenu || m_mainMenuAnimating)
        return;

    const float screenW = getContent()->getWidth();
    const float startX  = m_mainMenu->getX();
    const float endX    = screenW;

    m_mainMenuAnimating = true;
    setMainMenuInteractive(false);
    GTween::kill(m_mainMenu, TweenPropType::X, false);

    const std::weak_ptr<EntryRetryLifetime> weak = m_entryRetryLifetime;
    GTween::to(startX, endX, MAIN_MENU_SLIDE_TIME)
        ->setEase(EaseType::CubicIn)
        ->setTarget(m_mainMenu, TweenPropType::X)
        ->onComplete([this, weak, menu = m_mainMenu]() {
            // 选关页可能已盖住城镇，仍须收完原菜单的遮罩。
            if (weak.expired() || m_mainMenu != menu || !sameSession())
                return;
            destroyMainMenu();
            m_maskLayer->setVisible(false);
            m_maskLayer->setTouchable(false);
            m_mainMenuAnimating = false;
        });
}

void TownScreen::destroyMainMenu()
{
    if (!m_mainMenu)
        return;
    GTween::kill(m_mainMenu, TweenPropType::None, false);
    m_mainMenu->removeFromParent();
    m_mainMenu = nullptr;
}

bool TownScreen::initTown()
{
    if (m_initialized)
        return true;
    if (!conf::Config::instance().find<conf::TownConfig>(m_boot.townId))
    {
        AXLOGE("TownScreen: town {} missing", m_boot.townId);
        return false;
    }

    const auto* town = conf::Config::instance().find<conf::TownConfig>(m_boot.townId);
    const int32_t spawnX = m_boot.spawnX >= 0 ? m_boot.spawnX : town->actorPosX;
    const int32_t spawnZ = m_boot.spawnZ >= 0 ? m_boot.spawnZ : town->actorPosZ;
    const auto localRoleId = resolveLocalPlayerRoleId();
    if (!localRoleId)
    {
        AXLOGE("TownScreen: cannot resolve local player role");
        return false;
    }
    m_roleRadius              = Fixed::fromInt(conf::Config::instance().getById<conf::battle::RoleDef>(*localRoleId).radius);
    mugen::sim::WorldSetup setup;
    setup.seed   = 1;
    setup.mode   = mugen::sim::WorldMode::Town;
    setup.roomId = m_boot.townId;
    const auto clickRunMode = resolveSessionClickRunMode();
    if (!clickRunMode)
    {
        AXLOGE("TownScreen: cannot resolve selected character click run mode");
        return false;
    }
    mugen::sim::PlayerSetup player;
    player.slot         = 0;
    player.roleId       = *localRoleId;
    player.level        = 1;
    player.clickRunMode = *clickRunMode;
    setup.players.push_back(player);
    if (!m_world.init(setup))
        return false;
    const mugen::FixedVec3 spawnPos{Fixed::fromInt(spawnX), {}, Fixed::fromInt(spawnZ)};
    const int32_t facing = m_boot.facing < 0 ? -1 : 1;
    m_localEntity        = mugen::sim::town::spawnTownRole(m_world, *localRoleId, 1, spawnPos, facing, 0);
    auto* root = ax::Node::create();
    getContent()->displayObject()->addChild(root, -1);
    m_presenter = std::make_unique<WorldPresenterHolder>(*root);
    // loadMap 仍是预载包装；候选暂存与失败保留已发布房间由 WorldPresenter 拥有。
    m_presenter->presenter->loadMap(town->mapKey);
    if (!m_presenter->presenter->setupTownNpcs(m_boot.townId))
        return false;
    m_presenter->presenter->setFollowEntity(m_localEntity);
    m_townSync->setPresenter(*m_presenter->presenter);
    if (auto* session = AppContext::get().gameSession())
        m_townSync->setLocalPlayerId(session->account.playerID);
    m_presenter->presenter->setEntityPet(m_localEntity, PetLocalState::instance().activeId());
    initPortals();
    if (!initInput())
        return false;
    m_initialized = true;
    initNpcInteraction();
    m_presentationBatch.collect(m_world);
    return true;
}

std::optional<mugen::sim::VisualEntityView> TownScreen::localNpcHero() const
{
    std::vector<mugen::sim::VisualEntityView> entities;
    mugen::sim::view::collectVisualEntities(m_world, entities);
    const auto hero = std::find_if(entities.begin(), entities.end(), [this](const auto& view) {
        return view.entity == m_localEntity;
    });
    return hero == entities.end() ? std::nullopt : std::optional{*hero};
}

bool TownScreen::npcOverlayPresent(const UIWidget* excluded) const
{
    return isLoadingCovered() || m_mainMenu || m_mainMenuAnimating || m_showDuelInvite || m_duelPopupVisible ||
           getScreenManager()->getUIManager()->hasRenderedWidget(excluded);
}

void TownScreen::cancelNpcInteraction()
{
    if (m_npcInteraction)
        m_npcInteraction->cancel();
}

void TownScreen::initNpcInteraction()
{
    auto data = std::make_shared<NpcInteractionData>();
    std::string error;
    const auto text = ax::FileUtils::getInstance()->getStringFromFile("/UI/npc_text.json");
    const auto functions = ax::FileUtils::getInstance()->getStringFromFile("/UI/npc_functions.json");
    if (!data->load(text, functions, error))
        AXLOGE("TownScreen: NPC interaction data unavailable: {}", error);

    TownNpcInteractionServices services;
    services.townActive = [this]() {
        return m_initialized && m_enteredScene && isCurrentTown() &&
               getContent()->isVisible() && InputFocus::sampler() == &m_sampler;
    };
    services.overlayPresent = [this](const UIWidget* excluded) { return npcOverlayPresent(excluded); };
    services.uiSequence = [this]() { return getScreenManager()->getUIManager()->openSequence(); };
    services.logicFrame = [this]() { return mugen::sim::view::worldFrame(m_world); };
    const auto role = mugen::sim::view::readEntityRoleInfo(m_world, m_localEntity);
    const auto& row = conf::Config::instance().getById<conf::battle::RoleDef>(role.roleId);
    const Fixed step = row.velocity * conf::kRunRate * mugen::sim::view::logicDtMs();
    services.maxLogicStep = {step, step * conf::kZRate};
    services.pick = [this](const ax::Vec2& point) { return m_presenter->presenter->pickTownNpc(point); };
    services.query = [this](const TownNpcHandle& handle) { return m_presenter->presenter->queryTownNpc(handle); };
    services.targets = [this]() { return m_presenter->presenter->townNpcTargets(); };
    services.touching = [this](const TownNpcHandle& handle, const mugen::sim::VisualEntityView& hero) {
        const auto contact = m_presenter->presenter->queryTownNpcContact(handle, hero);
        return contact && contact->touching;
    };
    services.setPressed = [this](std::optional<TownNpcHandle> handle) {
        m_presenter->presenter->setTownNpcPressed(std::move(handle));
    };
    services.dialogue = [data](int32_t npcId) -> std::optional<NpcDialogueParams> {
        const auto* npc = conf::Config::instance().find<conf::NpcConfig>(npcId);
        if (!npc)
            return std::nullopt;
        return makeTownNpcDialogue(*npc, *data, uiRandom);
    };
    services.levelGateBeforeDialogue = [](int32_t npcId) {
        const auto* npc = conf::Config::instance().find<conf::NpcConfig>(npcId);
        return npc && !npc->closeSystemPx.empty() && npc->closeSystemPx.front() > 0;
    };
    services.feature = [data](int32_t npcId) {
        const auto* npc = conf::Config::instance().find<conf::NpcConfig>(npcId);
        if (!npc)
        {
            NpcFunctionResolution resolution;
            resolution.status = NpcFunctionStatus::UnknownFunction;
            return resolution;
        }
        const auto* session = AppContext::get().gameSession();
        return data->resolve(npc->systemId, session ? session->selectedCharacter.level : 0);
    };
    services.openDialogue = [this](NpcDialogueParams params) {
        return getScreenManager()->getUIManager()->open<NpcDialogue>(std::move(params));
    };
    services.openFeature = [](FeatureId feature) { FeatureEntry::open(feature); };
    services.feedback = [](std::string message) { MessageDialog::show(message); };
    services.random = uiRandom;
    m_npcInteraction = std::make_shared<TownNpcInteraction>(std::move(services));
    auto* background = GComponent::create();
    background->name = "npcWorldInput";
    background->setSize(getContent()->getWidth(), getContent()->getHeight());
    background->addRelation(getContent(), RelationType::Size);
    background->setOpaque(true);
    getContent()->addChildAt(background, 0);
    m_npcInteraction->bindPointer(*background);
    if (const auto hero = localNpcHero())
        m_npcInteraction->initializeContacts(*hero);
    bindNpcInputFocus();
}

void TownScreen::bindNpcInputFocus()
{
    InputFocus::setSampler(&m_sampler);
    const std::weak_ptr<TownNpcInteraction> weak = m_npcInteraction;
    const std::weak_ptr<EntryRetryLifetime> owner = m_entryRetryLifetime;
    InputFocus::setReleaseCallback(&m_sampler, [weak, owner]() {
        if (const auto interaction = weak.lock())
            interaction->cancel();
        if (const auto lifetime = owner.lock())
            lifetime->screen->m_joystick.release();
    });
}

void TownScreen::subscribeAppearanceEvents()
{
    auto* ed = AppContext::get().eventDispatcher();
    if (!ed)
        return;
    auto refresh = [this]() { refreshLocalAppearance(); };
    ed->subscribe(game::GameEvent::FashionWornChanged, this, refresh);
    ed->subscribe(game::GameEvent::ArmamentAppearanceChanged, this, refresh);
    ed->subscribe(game::GameEvent::PetFollowChanged, this, [this]() { refreshLocalPet(); });
}

void TownScreen::refreshLocalAppearance()
{
    if (!m_presenter || !m_initialized)
        return;
    if (!m_presenter->presenter->refreshLocalPlayerAppearance(m_world))
        AXLOGW("TownScreen: refreshLocalPlayerAppearance skipped (avatar not ready)");
}

void TownScreen::refreshLocalPet()
{
    if (!m_presenter || !m_initialized)
        return;
    m_presenter->presenter->setEntityPet(m_localEntity, PetLocalState::instance().activeId());
}


void TownScreen::requestEnterScene(const PB::Game::EnterSceneReq& request,
                                   std::function<void(const PB::Game::EnterSceneResp*, std::string_view)> reply)
{
    call(request, std::move(reply));
}

void TownScreen::presentEnterNetworkError()
{
    // 选关页出栈不会再次调用 onEnter；原城镇重新可见时消费一次失败信息。
    if (!isCurrentTown() || !getContent()->isVisible())
        return;
    const auto error = std::move(*m_pendingEnterNetworkError);
    m_pendingEnterNetworkError.reset();
    const std::weak_ptr<EntryRetryLifetime> weak = m_entryRetryLifetime;
    MessageDialog::showNetErr(error, [weak, enterId = m_enterId]() {
        const auto lifetime = weak.lock();
        if (!lifetime)
            return;
        auto& town = *lifetime->screen;
        if (town.m_enterId == enterId && town.isCurrentTown() && town.getContent()->isVisible())
            town.sendEnterScene();
    });
}

void TownScreen::sendEnterScene()
{
    cancelNpcInteraction();
    m_pendingEnterNetworkError.reset();
    const uint64_t enterId = m_townSync->beginEnterAttempt();
    m_enterId = enterId;
    m_enteredScene = false;
    m_pendingCorrection.reset();
    m_lastCorrectionSeq = 0;
    m_ackCorrectionSeq = 0;
    m_forceReport = false;
    PB::Game::EnterSceneReq req;
    req.set_enter_id(enterId);
    req.set_type(PB::Types::SceneEnterType::Map);
    req.set_map_id(static_cast<uint32_t>(m_boot.townId));
    fillLocalMovement(req.mutable_movement());

    const std::weak_ptr<EntryRetryLifetime> weak = m_entryRetryLifetime;
    requestEnterScene(req, [this, weak, enterId](const PB::Game::EnterSceneResp* resp, std::string_view error) {
        if (weak.expired() || !sameSession() || !m_townSync->isCurrentEnterAttempt(enterId))
            return;
        if (!resp)
        {
            m_townSync->abortEnterAttempt(enterId);
            m_pendingEnterNetworkError.emplace(error);
            presentEnterNetworkError();
            return;
        }

        if (resp->enter_id() != enterId)
            return;

        if (resp->code() != 0)
        {
            m_townSync->abortEnterAttempt(enterId);
            if (isCurrentTown())
                MessageDialog::show(resp->message().empty() ? "进入城镇失败" : resp->message());
            return;
        }

        if (!m_townSync->applyEnterPlayers(*resp))
            return;
        m_enteredScene = true;
        initializePortalLatches();
        if (const auto hero = localNpcHero())
            m_npcInteraction->initializeContacts(*hero);
        // 新场景进入：服务端已重置校正 pending，本端 ack 状态也重置。
        m_ackCorrectionSeq = 0;
        m_forceReport      = false;
        AXLOGI("TownScreen: entered scene, players={}", resp->players_size());
    });
}

std::optional<bool> TownScreen::acceptsNewerServerEnter(std::uint64_t enterId) const
{
    if (!m_townSync)
        return std::nullopt;
    return sameSession() && enterId > m_townSync->currentEnterId();
}

void TownScreen::applyServerReturn()
{
    cancelNpcInteraction();
    const TownServerReturn& serverReturn = *m_boot.serverReturn;
    // 服务端已接受入场：采用其编号并把本地计数推进，之后正常走移动上报/校正链路。
    // 构造时已经建立入场编号；不能在此清掉加载期间收到的 FIFO。
    m_enteredScene = false;
    m_pendingCorrection.reset();
    m_lastCorrectionSeq = 0;
    m_ackCorrectionSeq = 0;
    m_forceReport = false;
    if (!m_townSync->applyReturnPlayers(m_enterId, serverReturn.players))
    {
        // 理论不可达（新界面刚清空同步状态）；失败即停在本界面，绝不二次发 EnterSceneReq。
        AXLOGE("TownScreen: server return snapshot rejected, enterId={}", m_enterId);
        return;
    }
    m_enteredScene = true;
    initializePortalLatches();
    if (const auto hero = localNpcHero())
        m_npcInteraction->initializeContacts(*hero);
    // 返城视作新入场：校正 pending 已被服务端重置，本地 ack 同步清零。
    m_ackCorrectionSeq = 0;
    m_forceReport = false;
    AXLOGI("TownScreen: server-entered town after party dungeon, enterId={}, players={}", m_enterId,
           serverReturn.players.size());
}

void TownScreen::fillLocalMovement(PB::Types::TownMovement* movement) const
{
    if (!m_initialized)
        return;
    const auto move = mugen::sim::view::readTownMovement(m_world, m_localEntity);
    auto* pos       = movement->mutable_pos();
    pos->set_x(townToFixedPoint(move.position.x.toFloatForRender()));
    pos->set_y(townToFixedPoint(move.position.y.toFloatForRender()));
    pos->set_z(townToFixedPoint(move.position.z.toFloatForRender()));
    movement->set_facing(move.towardX < 0 ? 0 : 1);
    movement->set_state(move.motionName);
    movement->set_moving(move.moving);
    auto* vel = movement->mutable_vel();
    vel->set_x(move.velocity.x.toFloatForRender());
    vel->set_y(move.velocity.y.toFloatForRender());
    vel->set_z(move.velocity.z.toFloatForRender());
}

void TownScreen::reportLocalState(float delta)
{
    if (!m_enteredScene || !m_initialized)
        return;

    const auto move          = mugen::sim::view::readTownMovement(m_world, m_localEntity);
    const int32_t facing     = move.towardX < 0 ? 0 : 1;
    const bool moving        = move.moving;
    const std::string& state = move.motionName;
    const bool changed = facing != m_lastFacing || moving != m_lastMoving || state != m_lastState;
    m_reportTimer += delta;
    const bool periodic = moving && m_reportTimer >= REPORT_INTERVAL;
    const bool force    = m_forceReport;
    if (!changed && !periodic && !force)
        return;

    PB::Town::TownMoveReport report;
    report.set_enter_id(m_enterId);
    report.set_client_seq(++m_clientSeq);
    report.set_client_time_ms(static_cast<uint64_t>(monotonicNowMs()));
    report.set_ack_correction_seq(m_ackCorrectionSeq);
    fillLocalMovement(report.mutable_movement());
    this->notify(report);

    m_reportTimer  = 0.0f;
    m_forceReport  = false;
    m_lastFacing   = facing;
    m_lastMoving   = moving;
    m_lastState    = state;
}

void TownScreen::applyLocalCorrection()
{
    if (!m_pendingCorrection)
        return;
    cancelNpcInteraction();
    mugen::sim::town::setTownEntityPosition(m_world, m_localEntity, *m_pendingCorrection);
    m_pendingCorrection.reset();
    // 校正已吸附到权威位置：确认该校正序号，并强制下一帧立即上报 ack。
    m_ackCorrectionSeq = m_lastCorrectionSeq;
    m_forceReport      = true;
    // 校正后重置逐门锁存：吸附本身不制造触发边沿（决策 5）。
    mugen::FixedVec3 position;
    if (mugen::sim::view::readEntityPosition(m_world, m_localEntity, position))
        m_portalTrigger.reinitializeAfterCorrection(position.x, position.z);
}

void TownScreen::addMessagePushReceiver()
{
    this->listenPush([this](PB::Town::TownPositionCorrectionPush& push) { receivePositionCorrection(push); });

    this->listenPush([this](PB::Game::DuelInvitePush& push) {
        if (!isCurrentTown())
            return;
        cancelNpcInteraction();
        m_joystick.release();
        m_duelInviterId        = push.from_player_id();
        m_duelInviterName      = push.from_name();
        m_showDuelInvite       = true;
        m_interactingPlayerId = push.from_player_id();
    });

    this->listenPush([this](PB::Game::DuelStartPush& push) {
        // 决斗可能在选关页覆盖城镇后才成立，入场只依赖原会话和有效场次。
        if (!canEnterDuel(m_identity) || !push.battle_id() || push.room_id() <= 0 || push.class_ids_size() != 2 ||
            push.opponent_player_id() <= 0 || push.opponent_player_id() == m_playerId ||
            !conf::Config::instance().find<conf::RoomConfig>(push.room_id()))
            return;
        if (m_duelEntry && m_duelBattleId == push.battle_id())
            return;
        NetBattleParams params;
        params.battleId        = push.battle_id();
        params.roomId          = push.room_id();
        params.opponentPlayerId = push.opponent_player_id();
        params.opponentName    = push.opponent_name();
        for (const int32_t classId : push.class_ids())
        {
            auto setup = resolveClassPlayerSetup(classId);
            if (!setup)
            {
                AXLOGE("TownScreen: refusing duel with invalid class {}", classId);
                return;
            }
            params.players.push_back(std::move(*setup));
        }
        cancelNpcInteraction();
        m_duelEntry.cancel();
        m_duelBattleId = params.battleId;
        m_duelEntry = getScreenManager()->switchFor<GameScreen>(
            NavigationPriority::Entry, [identity = m_identity]() { return canEnterDuel(identity); }, std::move(params));
        if (!m_duelEntry)
            AXLOGW("TownScreen: duel entry rejected for battle {}", m_duelBattleId);
    });

    this->listenPush([this](PB::Game::DuelEndPush& push) {
        if (!sameSession())
            return;
        cancelNpcInteraction();
        m_duelPopupVisible    = false;
        m_showDuelInvite      = false;
        m_interactingPlayerId = 0;
        if (isCurrentTown())
            MessageDialog::show(push.message().empty() ? "决斗已取消" : push.message());
    });
}

void TownScreen::receivePositionCorrection(const PB::Town::TownPositionCorrectionPush& push)
{
    // 同时验证请求编号与进入状态，拒绝换城、重试和等待响应期间的旧校正。
    if (!sameSession() || !m_enteredScene || push.enter_id() != m_enterId ||
        !m_townSync->isCurrentEnterAttempt(push.enter_id()))
        return;
    if (push.client_seq() < m_lastCorrectionSeq)
        return;
    m_lastCorrectionSeq = push.client_seq();
    if (!push.has_pos())
        return;
    cancelNpcInteraction();
    m_pendingCorrection = mugen::FixedVec3{townFromFixedPoint(push.pos().x()), townFromFixedPoint(push.pos().y()),
                                         townFromFixedPoint(push.pos().z())};
    AXLOGD("TownScreen: position correction seq={} -> ({},{},{})", push.client_seq(), push.pos().x(), push.pos().y(),
           push.pos().z());
}

void TownScreen::initPortals()
{
    m_portals.clear();
    std::vector<mugen::Entity> hotspots;
    std::vector<TownPortalGate> gates;
    const auto* town = conf::Config::instance().find<conf::TownConfig>(m_boot.townId);
    if (!town || town->portalIds.empty())
    {
        m_presenter->presenter->setTownHotspots(hotspots);
        m_portalTrigger.resetGates(std::move(gates));
        AXLOGI("TownScreen: town {} has no portals", m_boot.townId);
        return;
    }

    const auto valueAt = [](const std::vector<int32_t>& values, size_t index) {
        return index < values.size() ? values[index] : 0;
    };
    const auto firstAt = [](const std::vector<std::vector<int32_t>>& values, size_t index) {
        return index < values.size() && !values[index].empty() ? values[index].front() : 0;
    };
    for (size_t index = 0; index < town->portalIds.size(); ++index)
    {
        const auto id   = town->portalIds[index];
        const auto slot = valueAt(town->portalSlots, index);
        if (id <= 0 || slot <= 0)
            continue;

        TownPortal portal;
        portal.portalId = id;
        portal.slot     = slot;
        portal.posX     = Fixed::fromInt(valueAt(town->portalPosX, index));
        portal.posZ     = Fixed::fromInt(valueAt(town->portalPosZ, index));
        if (const auto* portalRow = conf::Config::instance().find<conf::PortalConfig>(id))
            portal.radius = Fixed::fromInt(portalRow->radius);
        portal.destType = valueAt(town->portalDestType, index);
        if (index < town->portalDestRoomIds.size() && !town->portalDestRoomIds[index].empty())
        {
            const auto realRoomId = firstAt(town->portalDestRealRoomIds, index);
            portal.destTownId     = realRoomId > 0 ? realRoomId : firstAt(town->portalDestRoomIds, index);
            portal.destPosX       = firstAt(town->portalDestPosX, index);
            portal.destPosZ       = firstAt(town->portalDestPosZ, index);
            const auto facing     = firstAt(town->portalDestVectorX, index);
            portal.destFacing     = facing != 0 ? facing : 1;
        }
        portal.entity = mugen::sim::town::spawnTownPortal(m_world, id, {portal.posX, Fixed{}, portal.posZ});
        // Function 门热点登记条件：源功能码能解码出入口类别（Stage/Nest 进门都有反馈）。
        const auto category =
            portal.destType == kDestTypeFunction ? dungeonCategoryFromFunctionCode(portal.destTownId)
                                                  : std::optional<DungeonEntryCategory>{};
        const bool supportedDestination =
            category.has_value() ||
            (portal.destType == kDestTypeCity && portal.destTownId > 0 &&
             conf::Config::instance().find<conf::TownConfig>(portal.destTownId));
        if (portal.entity.value != 0 && supportedDestination)
            hotspots.push_back(portal.entity);
        m_portals.push_back(portal);
        // 触发圆沿用既有展开半径：门配置半径 + 角色半径。
        gates.push_back(TownPortalGate{portal.portalId, portal.posX, portal.posZ, portal.radius + m_roleRadius});
    }
    m_presenter->presenter->setTownHotspots(hotspots);
    m_portalTrigger.resetGates(std::move(gates));
}

bool TownScreen::initInput()
{
    auto* scene = ax::Director::getInstance()->getRunningScene();
    if (!scene)
    {
        AXLOGE("TownScreen: running scene is null");
        return false;
    }
    m_keyBindings.load();
    m_keyboardListener                = ax::EventListenerKeyboard::create();
    m_keyboardListener->onKeyPressed  = AX_CALLBACK_2(TownScreen::onKeyPressed, this);
    m_keyboardListener->onKeyReleased = AX_CALLBACK_2(TownScreen::onKeyReleased, this);
    // 先记录方向键松开，再让对话消耗事件；隐藏界面也不能遗留物理按住。
    ax::Director::getInstance()->getEventDispatcher()->addEventListenerWithFixedPriority(m_keyboardListener, -20);
    InputFocus::setSampler(&m_sampler);
    return true;
}

void TownScreen::onKeyPressed(ax::EventKeyboard::KeyCode code, ax::Event*)
{
    if (code == ax::EventKeyboard::KeyCode::KEY_ESCAPE || gameplayControlsFrozen() || !isCurrentTown() ||
        npcOverlayPresent())
        return;
    setInputFromKey(code, true);
}

void TownScreen::onKeyReleased(ax::EventKeyboard::KeyCode code, ax::Event*)
{
    setInputFromKey(code, false);
}

void TownScreen::setInputFromKey(ax::EventKeyboard::KeyCode code, bool pressed)
{
    // 城镇只用方向，其余逻辑键忽略。
    const auto bound = m_keyBindings.find(code);
    if (!bound || !bound->isDirection)
        return;
    m_sampler.setDirectionKey(bound->direction, pressed, mugen::sim::InputSource::Keyboard,
                              static_cast<uint32_t>(code));
}

void TownScreen::bindJoystick()
{
    auto* joystick = dynamic_cast<GComponent*>(getContent()->getChild("joystick"));
    if (!m_joystick.bind(joystick, [this](mugen::sim::DirectionKey key, bool pressed) {
            m_sampler.setDirectionKey(key, pressed, mugen::sim::InputSource::Touch);
        }, [this]() {
            return m_initialized && m_enteredScene && !gameplayControlsFrozen() &&
                   isCurrentTown() && !npcOverlayPresent();
        }))
    {
        static bool s_warnedMissingJoystick = false;
        if (!s_warnedMissingJoystick)
        {
            s_warnedMissingJoystick = true;
            AXLOGW("TownScreen: joystick is missing in published Screen_Town.fui; skipping virtual joystick");
        }
    }
}

void TownScreen::initializePortalLatches()
{
    // 进场/出生初始化：按当前落点同步逐门锁存，出生在门内不制造触发边沿。
    mugen::FixedVec3 position;
    if (mugen::sim::view::readEntityPosition(m_world, m_localEntity, position))
        m_portalTrigger.initializeAt(position.x, position.z);
}

void TownScreen::updatePortalTriggers()
{
    // 门禁：任意遮罩/加载盖、非栈顶或输入焦点不在本机操控采样器期间，只跟踪圈内状态。
    const bool gated = npcOverlayPresent() || !isCurrentTown() ||
                       InputFocus::sampler() != &m_sampler;
    m_portalTrigger.setGated(gated);
    mugen::FixedVec3 position;
    if (!mugen::sim::view::readEntityPosition(m_world, m_localEntity, position))
        return;
    // 至多触发一扇门；门下标与 m_portals 顺序一一对应。
    if (const auto fired = m_portalTrigger.update(position.x, position.z))
        onPortalTriggered(m_portals[*fired]);
}

void TownScreen::onPortalTriggered(const TownPortal& portal)
{
    cancelNpcInteraction();
    AXLOGI("TownScreen: portal triggered id={} slot={} destType={} dest={}", portal.portalId, portal.slot,
           portal.destType, portal.destTownId);

    if (portal.destType == kDestTypeCity)
    {
        if (portal.destTownId <= 0 || !conf::Config::instance().find<conf::TownConfig>(portal.destTownId))
        {
            MessageDialog::show("目标城镇配置不存在");
            return;
        }

        TownBootParams boot;
        boot.townId = portal.destTownId;
        boot.spawnX = portal.destPosX;
        boot.spawnZ = portal.destPosZ;
        boot.facing = portal.destFacing;
        getScreenManager()->switchFrom<TownScreen>(*this, boot);
        return;
    }

    if (portal.destType == kDestTypeFunction)
    {
        // 源功能码解码只有 dungeonCategoryFromFunctionCode 一个入口（14=Stage、19=Nest）。
        const auto category = dungeonCategoryFromFunctionCode(portal.destTownId);
        if (!category)
        {
            AXLOGI("TownScreen: unsupported portal function code {}", portal.destTownId);
            return;
        }
        switch (*category)
        {
        case DungeonEntryCategory::Stage:
            openDungeonSelect(DungeonEntryCategory::Stage);
            return;
        case DungeonEntryCategory::Nest:
            // 巢穴未接通：固定文案反馈，不开页面、不回退 Stage。
            AXLOGI("TownScreen: nest portal is not open, portal={}", portal.portalId);
            m_joystick.release();
            InputFocus::releaseHeld();
            MessageDialog::show("巢穴暂未开放");
            return;
        }
    }

    AXLOGI("TownScreen: unsupported portal destType={}", portal.destType);
}

void TownScreen::openDungeonSelect(DungeonEntryCategory category)
{
    if (!isCurrentTown())
        return;
    // 捕获返城来源：战后回到本城镇、触发时刻的站位附近；来源只属于客户端启动上下文。
    const auto move = mugen::sim::view::readTownMovement(m_world, m_localEntity);
    DungeonSelectParams params;
    params.category     = category;
    params.returnSource = TownReturnSource{move.position.x, move.position.z, move.towardX < 0 ? -1 : 1,
                                           m_boot.townId};
    // 推送页面前释放输入，避免遗留按键继续驱动角色。
    cancelNpcInteraction();
    m_joystick.release();
    InputFocus::releaseHeld();
    AXLOGI("TownScreen: open dungeon select, category={} town={}", static_cast<int>(category), m_boot.townId);
    getScreenManager()->pushFrom<DungeonSelectScreen>(*this, params);
}

// 新到组队邀请的弹窗调度：同一邀请只弹一次，已有弹窗处理期间不叠加。
void TownScreen::updatePartyInvitation()
{
    auto* model = AppContext::get().gameSession();
    if (!model)
        return;
    const auto& invitation = model->party.invitation();
    const std::uint64_t invitationId = invitation ? invitation->invitationId : 0;
    if (invitationId == 0 || invitationId == m_lastPromptedInvitationId)
        return;
    if (!isCurrentTown() || !getContent()->isVisible())
        return;
    if (auto existing = m_partyPrompt.lock())
        return;
    m_lastPromptedInvitationId = invitationId;
    m_partyPrompt = getScreenManager()->getUIManager()->open<PartyInvitePrompt>(*invitation);
    AXLOGI("TownScreen: showing party invitation {}", invitationId);
}

void TownScreen::sendDuelInvite(int64_t targetPlayerId)
{
    if (!isCurrentTown() || !m_enteredScene || targetPlayerId <= 0)
        return;

    cancelNpcInteraction();

    auto* session = AppContext::get().gameSession();
    if (session && targetPlayerId == session->account.playerID)
    {
        MessageDialog::show("不能和自己决斗");
        return;
    }

    PB::Game::DuelInviteReq req;

    req.set_target_player_id(targetPlayerId);
    m_interactingPlayerId = targetPlayerId;
    const std::weak_ptr<EntryRetryLifetime> weak = m_entryRetryLifetime;
    call(req, [this, weak, targetPlayerId](const PB::Game::DuelInviteResp* resp, std::string_view err) {
        if (weak.expired() || !isCurrentTown())
            return;
        if ((!resp || resp->code() != 0) && m_interactingPlayerId == targetPlayerId)
            m_interactingPlayerId = 0;
        if (!resp)
        {
            MessageDialog::showNetErr(err);
            return;
        }
        if (resp->code() != 0)
            MessageDialog::show(resp->message().empty() ? "决斗邀请失败" : resp->message());
    });
}

void TownScreen::respondDuelInvite(int32_t accept)
{
    if (!isCurrentTown() || !m_duelPopupVisible || (accept != 0 && accept != 1))
        return;
    cancelNpcInteraction();
    const int64_t interactingPlayerId = m_interactingPlayerId;
    if (accept == 0)
        m_interactingPlayerId = 0;
    PB::Game::DuelRespondReq req;
    req.set_accept(accept);
    const std::weak_ptr<EntryRetryLifetime> weak = m_entryRetryLifetime;
    call(req, [this, weak, interactingPlayerId](const PB::Game::DuelRespondResp* resp, std::string_view err) {
        if (weak.expired() || !isCurrentTown())
            return;
        if ((!resp || resp->code() != 0) && m_interactingPlayerId == interactingPlayerId)
            m_interactingPlayerId = 0;
        if (!resp)
        {
            MessageDialog::showNetErr(err);
            return;
        }
        if (resp->code() != 0)
            MessageDialog::show(resp->message().empty() ? "决斗回应失败" : resp->message());
    });
}

void TownScreen::onImGUIRender()
{
    if (!isCurrentTown())
        return;
    ImGui::SetNextWindowPos(ImVec2(20.0f, 60.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(260.0f, 280.0f), ImGuiCond_FirstUseEver);
    ImGui::Begin("城镇");

    if (!m_enteredScene)
        ImGui::TextUnformatted("正在进入城镇...");
    else
        ImGui::TextUnformatted("Town is being rebuilt");

    ImGui::Separator();
    ImGui::Text("当前城镇: %d", m_boot.townId);
    ImGui::Text("传送门: %d", static_cast<int>(m_portals.size()));
    for (size_t i = 0; i < m_portals.size(); ++i)
    {
        const auto& portal = m_portals[i];
        ImGui::Text("  slot=%d id=%d dest=%d -> town %d", portal.slot, portal.portalId, portal.destType,
                    portal.destTownId);
    }

    if (ImGui::Button(m_mainMenu ? "关闭主菜单" : "打开主菜单", ImVec2(-1, 0)))
    {
        if (m_mainMenu)
            closeMainMenu();
        else
            openMainMenu();
    }

    ImGui::Separator();
    const auto remotes = m_townSync ? m_townSync->remotePlayers() : std::vector<TownSync::RemotePlayerInfo>{};
    ImGui::Text("同场景玩家: %d", static_cast<int>(remotes.size()));
    if (remotes.empty())
        ImGui::TextDisabled("  (暂无其他玩家)");
    for (const auto& remote : remotes)
    {
        const std::string label = fmt::format("  {}  Lv{}  职业{}##town_player_{}",
                                             remote.name.empty() ? "???" : remote.name, remote.level,
                                             remote.classId, remote.playerId);
        if (ImGui::Selectable(label.c_str(), m_selectedPlayerId == remote.playerId, ImGuiSelectableFlags_None,
                              ImGui::CalcTextSize(label.c_str(), nullptr, true)))
            m_selectedPlayerId = m_selectedPlayerId == remote.playerId ? 0 : remote.playerId;
        ImGui::SameLine();
        const std::string btn = fmt::format("邀请决斗##duel_{}", remote.playerId);
        ImGui::BeginDisabled(!m_enteredScene);
        if (ImGui::SmallButton(btn.c_str()))
            sendDuelInvite(remote.playerId);
        ImGui::EndDisabled();
    }

    if (m_showDuelInvite)
    {
        ImGui::OpenPopup("duel_invite");
        m_showDuelInvite = false;
        m_duelPopupVisible = true;
    }
    if (ImGui::BeginPopupModal("duel_invite", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::Text("%s 邀请你决斗", m_duelInviterName.empty() ? "???" : m_duelInviterName.c_str());
        ImGui::Separator();
        if (ImGui::Button("接受", ImVec2(120, 0)))
        {
            respondDuelInvite(1);
            m_duelPopupVisible = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("拒绝", ImVec2(120, 0)))
        {
            respondDuelInvite(0);
            m_duelPopupVisible = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    ImGui::End();
}

}  // namespace gameui
