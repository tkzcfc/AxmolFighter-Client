#include "ui/battle/StoryController.h"

#include "axmol.h"
#include "FairyGUI.h"

#include "AppContext.h"
#include "model/GameSessionModel.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/view/HudView.h"
#include "net/client_game.pb.h"
#include "ui/battle/LocalBattleMode.h"
#include "ui/core/FGUIPackageManager.h"

#include <string_view>
#include <utility>

namespace gameui
{
namespace
{
// 设计器约定的 StoryPanel 条目；未发布时不得创建占位界面。
constexpr const char* kStoryPanelUrl     = "ui://mipzrni9stry5";
constexpr const char* kStoryPanelPackage = "UI/Screen_Battle";
constexpr const char* kStoryMetadataPath = "/UI/story_metadata.json";
// 当前没有可绑定的剧情面板，命中剧情条目也无法播放。
constexpr bool kStoryPanelRuntimeBound = false;

const char* gateReasonText(game::model::StoryEligibilityReason reason)
{
    switch (reason)
    {
    case game::model::StoryEligibilityReason::Eligible:
    case game::model::StoryEligibilityReason::NoStory:
    case game::model::StoryEligibilityReason::Seen:
        return nullptr;
    case game::model::StoryEligibilityReason::InvalidRoomStoryShape:
        return "room story list has an unsupported shape";
    case game::model::StoryEligibilityReason::MissingMetadata:
        return "story metadata is missing";
    case game::model::StoryEligibilityReason::RoomStateMismatch:
        return "story room state does not match";
    case game::model::StoryEligibilityReason::Unavailable:
        return "story metadata marks the record unavailable";
    case game::model::StoryEligibilityReason::UnsupportedTrigger:
        return "story trigger type is unsupported";
    case game::model::StoryEligibilityReason::TaskTriggered:
        return "task-triggered story is unsupported";
    case game::model::StoryEligibilityReason::PreStoryUnmet:
        return "prerequisite story is not seen";
    case game::model::StoryEligibilityReason::TaskGateUnsupported:
        return "task gate is unsupported";
    case game::model::StoryEligibilityReason::SystemParameterUnsupported:
        return "story system parameter is unsupported";
    }
    return "unknown story gate result";
}
}  // namespace

StoryController::StoryController()
    : m_holdsPackage(FGUIPackageManager::getInstance().load({kStoryPanelPackage}))
{
}

StoryController::~StoryController()
{
    if (m_holdsPackage)
        FGUIPackageManager::getInstance().unload({kStoryPanelPackage});
}

void StoryController::update(LocalBattleMode& battle)
{
    if (m_resumePending)
    {
        m_resumePending = false;
        battle.requestStoryResume();
    }
    if (m_finished || !m_holdsPackage)
        return;

    ensureMetadata();
    ensurePlayback();
    if (!m_metadataReady || !m_playbackReady)
    {
        // 缺少 JSON 或 StoryPanel 条目时不请求剧情，战斗流程保持原样。
        m_finished = true;
        return;
    }

    const auto room = mugen::sim::view::readBattleRoom(battle.world(), battle.localPlayer());
    if (m_phase == Phase::Acknowledging)
    {
        if (room.failure || room.victory || room.returnToTown)
            cancel();
        return;
    }
    if (m_phase == Phase::Requested)
    {
        if (room.failure || room.victory || room.returnToTown || room.roomId != m_roomId)
        {
            cancel();
            return;
        }
        if (room.state == mugen::RoomState::StoryDoing)
        {
            // 必须先观察到权威 StoryDoing，且保留的房间/剧情身份仍匹配，才允许打开播放。
            // 未绑定播放面板时不打开界面，也不写已看。
            AXLOGW("StoryController: StoryDoing observed for room {} story {}; StoryPanel playback is unavailable",
                   m_roomId, m_storyId);
            cancel();
            return;
        }
        if (room.state >= mugen::RoomState::Process)
        {
            AXLOGW("StoryController: StoryBegin for room {} story {} was not observed before Process", m_roomId,
                   m_storyId);
            cancel();
        }
        return;
    }
    if (m_phase != Phase::Idle)
        return;
    if (room.roomId == m_blockedRoomId)
        return;
    if (!room.enabled || room.paused || room.returnToTown || room.failure || room.victory)
        return;

    const auto* config = mugen::conf::Config::instance().find<mugen::conf::RoomConfig>(room.roomId);
    if (!config)
        return;

    auto* session = AppContext::get().gameSession();
    const game::model::StorySeenState emptySeen;
    const game::model::StorySeenState seen =
        session ? session->selectedCharacter.storySeen : emptySeen;
    const auto eligibility = game::model::evaluateStoryEligibility(
        m_metadata, config->storyId, battle.storyRoleClassId(), static_cast<int32_t>(room.state), seen);
    if (!eligibility.eligible)
    {
        logGateReason(room.roomId, eligibility.reason);
        return;
    }
    if (eligibility.seenPersistence != game::model::StorySeenPersistence::ServerBacked)
    {
        AXLOGW("StoryController: story {} in room {} requires server-backed seen state; playback skipped",
               eligibility.storyId, room.roomId);
        m_finished = true;
        return;
    }

    std::string reason;
    if (!storyPlayable(eligibility.storyId, reason))
    {
        AXLOGW("StoryController: story {} in room {} is not playable: {}", eligibility.storyId, room.roomId, reason);
        m_blockedRoomId = room.roomId;
        return;
    }

    m_storyId = eligibility.storyId;
    m_roomId  = room.roomId;
    m_phase   = Phase::Requested;
    battle.requestStoryBegin(m_storyId);
    AXLOGI("StoryController: requested StoryBegin room={} story={} set={}", m_roomId, m_storyId,
           eligibility.storySetId);
}

void StoryController::completePlayback()
{
    if (m_phase != Phase::Requested)
        return;

    PB::Game::StoryCompleteReq req;
    req.set_story_id(m_storyId);
    m_phase = Phase::Acknowledging;
    AXLOGI("StoryController: StoryCompleteReq room={} story={}", m_roomId, m_storyId);
    const int32_t serial = this->call(req, [this](const PB::Game::StoryCompleteResp* resp, std::string_view error) {
        if (m_phase != Phase::Acknowledging)
            return;
        if (!resp)
        {
            AXLOGW("StoryController: StoryCompleteReq failed: {}", error);
            finishWithoutSeen();
            return;
        }
        if (resp->code() != 0)
        {
            AXLOGW("StoryController: StoryCompleteReq rejected code={} message={}", resp->code(), resp->message());
            finishWithoutSeen();
            return;
        }
        if (resp->story_id() != m_storyId)
        {
            AXLOGW("StoryController: StoryCompleteResp story echo {} does not match {}", resp->story_id(), m_storyId);
            finishWithoutSeen();
            return;
        }
        auto* session = AppContext::get().gameSession();
        if (!session)
        {
            AXLOGW("StoryController: StoryCompleteResp has no selected character session");
            finishWithoutSeen();
            return;
        }
        if (resp->character_id() != 0 && resp->character_id() != session->selectedCharacter.characterID)
        {
            AXLOGW("StoryController: StoryCompleteResp character {} does not match selected character {}",
                   resp->character_id(), session->selectedCharacter.characterID);
            finishWithoutSeen();
            return;
        }
        if (!session->applyConfirmedStorySeen(m_storyId))
        {
            AXLOGW("StoryController: confirmed story {} could not be applied to the selected character", m_storyId);
            finishWithoutSeen();
            return;
        }
        m_phase         = Phase::Finished;
        m_resumePending = true;
        AXLOGI("StoryController: story {} confirmed seen", m_storyId);
    });
    if (serial == 0)
    {
        AXLOGW("StoryController: StoryCompleteReq could not be sent");
        finishWithoutSeen();
    }
}

void StoryController::cancel()
{
    if (m_phase == Phase::Idle || m_phase == Phase::Finished)
        return;
    if (m_phase == Phase::Acknowledging)
        detach();
    AXLOGI("StoryController: cancelled story {} without seen write", m_storyId);
    finishWithoutSeen();
}

void StoryController::ensureMetadata()
{
    if (m_metadataAttempted)
        return;
    m_metadataAttempted = true;
    m_metadataReady     = m_metadata.loadFromVfs(kStoryMetadataPath, m_metadataError);
    if (!m_metadataReady)
        AXLOGW("StoryController: story metadata unavailable: {}", m_metadataError);
}

void StoryController::ensurePlayback()
{
    if (m_playbackChecked)
        return;
    m_playbackChecked = true;
    if (!fairygui::UIPackage::getItemByURL(kStoryPanelUrl))
    {
        AXLOGW("StoryController: StoryPanel {} is not published; story playback disabled", kStoryPanelUrl);
        return;
    }
    if (!kStoryPanelRuntimeBound)
    {
        AXLOGW("StoryController: StoryPanel runtime binding is not implemented; story playback disabled");
        return;
    }
    m_playbackReady = true;
}

bool StoryController::storyPlayable(game::model::StoryId storyId, std::string& reason) const
{
    const auto* story = m_metadata.findStory(storyId);
    if (!story)
    {
        reason = "story " + std::to_string(storyId) + " is missing metadata";
        return false;
    }
    if (story->storyDataIds.empty())
    {
        reason = "story " + std::to_string(storyId) + " has no story data";
        return false;
    }
    for (const auto dataId : story->storyDataIds)
    {
        const auto* data = m_metadata.findStoryData(dataId);
        if (!data)
        {
            reason = "story data " + std::to_string(dataId) + " is missing metadata";
            return false;
        }
        if (!data->available)
        {
            reason = "story data " + std::to_string(dataId) + " is unavailable: " + data->unavailableReason;
            return false;
        }
        if (data->textId > 0 && !m_metadata.findText(data->textId))
        {
            reason = "story data " + std::to_string(dataId) + " text " + std::to_string(data->textId) + " is missing";
            return false;
        }
    }
    return true;
}

void StoryController::logGateReason(int32_t roomId, game::model::StoryEligibilityReason reason)
{
    const char* text = gateReasonText(reason);
    if (!text)
        return;
    if (m_loggedRoomId == roomId && m_loggedReason == reason)
        return;
    m_loggedRoomId = roomId;
    m_loggedReason = reason;
    AXLOGW("StoryController: room {} story playback skipped: {}", roomId, text);
}

void StoryController::finishWithoutSeen()
{
    m_phase         = Phase::Finished;
    m_resumePending = true;
}
}  // namespace gameui
