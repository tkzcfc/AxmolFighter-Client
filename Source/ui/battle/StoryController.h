#pragma once

#include "model/StoryGate.h"
#include "model/StoryIds.h"
#include "model/StoryMetadata.h"
#include "net/NetAgent.h"

#include <cstdint>
#include <string>

namespace gameui
{

class LocalBattleMode;

// 本地剧情门控与播放边界。只读取房间事实，不修改世界、房间状态或已看集合。
// 只有服务端确认的 StoryCompleteResp 才允许写入已看集合。
class StoryController : public net::NetAgent
{
public:
    StoryController();
    ~StoryController() override;

    StoryController(const StoryController&)            = delete;
    StoryController& operator=(const StoryController&) = delete;

    // 每帧读取当前房间事实。仅在严格门控通过且播放资源可用时请求 StoryBegin。
    void update(LocalBattleMode& battle);
    // 播放结束：请求服务端记录已看；未收到成功回应前不写本地已看。
    void completePlayback();
    // 放弃当前请求或确认；不写已看，并在下一帧请求恢复房间转场。
    void cancel();

private:
    enum class Phase : std::uint8_t
    {
        Idle,
        Requested,
        Acknowledging,
        Finished,
    };

    void ensureMetadata();
    void ensurePlayback();
    bool storyPlayable(game::model::StoryId storyId, std::string& reason) const;
    void logGateReason(int32_t roomId, game::model::StoryEligibilityReason reason);
    void finishWithoutSeen();

    game::model::StoryMetadataStore m_metadata;
    bool m_metadataAttempted = false;
    bool m_metadataReady     = false;
    std::string m_metadataError;

    const bool m_holdsPackage;
    bool m_playbackChecked = false;
    bool m_playbackReady   = false;

    // 本房间已记录的门控原因，避免每帧重复日志。
    int32_t m_loggedRoomId                             = 0;
    game::model::StoryEligibilityReason m_loggedReason = game::model::StoryEligibilityReason::NoStory;

    Phase m_phase                  = Phase::Idle;
    game::model::StoryId m_storyId = 0;
    int32_t m_roomId               = 0;
    // 当前房间已确认不可播放，避免重复请求；换房后重新评估。
    int32_t m_blockedRoomId        = 0;
    bool m_finished                = false;
    bool m_resumePending           = false;
};

}  // namespace gameui
