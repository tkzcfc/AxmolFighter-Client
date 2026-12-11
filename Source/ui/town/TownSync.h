#pragma once

#include "mugen/sim/World.h"
#include "mugen/sim/input/FrameInput.h"
#include "mugen/sim/view/WorldView.h"
#include "mugen/core/math/FixedVec3.h"
#include "mugen/render/battle/TownPresentation.h"
#include "mugen/render/battle/WorldPresenter.h"
#include "net/NetAgent.h"
#include "net/client_game.pb.h"
#include "net/client_town.pb.h"
#include "net/game_types.pb.h"
#include "ui/town/TownCrowdSelection.h"

#include <cstdint>
#include <map>
#include <string>
#include <variant>
#include <vector>

namespace gameui
{

// 城镇远端玩家同步器：
// - 维护每个远端玩家的服务端状态快照缓冲（以 server_time_ms 为键）；
// - 估计服务端时钟偏移，按「估计服务端现在 - 插值延迟」采样并线性插值；
// - 把插值结果喂给现有的木偶更新路径，并把服务端下发的 TownAppearance / pet_id 应用到表现层。
class TownSync
{
public:
    TownSync(mugen::sim::World& world, net::NetAgent& agent);
    // 加载期间先接收增量；提交全量前绑定已初始化的表现层。
    void setPresenter(mugen::WorldPresenter& presenter) { m_presenter = &presenter; }

    // 注册城镇推送监听（enter/leave/appearance/states）。在 Agent 生命周期内调用一次。
    void start();

    // 每次请求分配进程内递增的非零标识，并清理上次入场的同步状态。
    uint64_t beginEnterAttempt();
    // 服务器代发的返城入场：采用服务端接受的编号，并把本地计数推进到不小于该值。
    uint64_t beginServerEnterAttempt(uint64_t acceptedEnterId);
    void abortEnterAttempt(uint64_t enterId);
    bool isCurrentEnterAttempt(uint64_t enterId) const;
    uint64_t currentEnterId() const { return m_enterId; }
    bool isReady() const { return m_enterPlayersReady; }

    // 首次成功入场先应用全量快照，再按接收顺序重放此前的增量。
    bool applyEnterPlayers(const PB::Game::EnterSceneResp& resp);
    // 组队副本返城：服务端已接受入场，直接应用返城推送里的全量玩家快照。
    bool applyReturnPlayers(uint64_t enterId, const std::vector<PB::Types::TownPlayerInfo>& players);

    // 每个逻辑帧调用一次：推进插值并产出木偶更新。
    void tick(float logicDt);

    // 取走并清空本逻辑帧累积的木偶更新。
    std::vector<mugen::sim::PuppetUpdate> takePuppetUpdates();

    // 每次呈现前更新远端显示策略；选中和正在交互的玩家立即提升优先级。
    void updatePresentation(mugen::Entity localEntity, int64_t selectedPlayerId, int64_t interactingPlayerId);
    void setCrowdQuality(TownCrowdQuality quality) { m_crowdSelection.setQuality(quality); }

    // 清空全部远端玩家（含宠物）。
    void clear();

    void setLocalPlayerId(int64_t id) { m_localPlayerId = id; }

    // 远端玩家摘要（供调试面板列出并发起决斗邀请）。
    struct RemotePlayerInfo
    {
        int64_t playerId = 0;
        std::string name;
        int32_t classId = 0;
        int32_t level   = 0;
    };

    // 按 player_id 升序返回当前场景内的远端玩家。
    std::vector<RemotePlayerInfo> remotePlayers() const;

private:
    // 回调由主线程串行分发；入场响应前的四类增量共用一个 FIFO。
    using PendingPush = std::variant<PB::Town::ScenePlayerEnterPush,
                                    PB::Town::ScenePlayerLeavePush,
                                    PB::Town::ScenePlayerAppearancePush,
                                    PB::Town::ScenePlayerStatesPush>;

    // 入场数据缺少服务端时间，不能与真实状态共用单调去重基线。
    enum class SnapshotSource
    {
        Entry,
        Server,
    };

    // 单个服务端状态快照（线路定点已转成像素浮点，仅供表现层插值）。
    struct Snapshot
    {
        uint64_t serverTimeMs = 0;
        float x               = 0.0f;
        float y               = 0.0f;
        float z               = 0.0f;
        float vx              = 0.0f;
        float vy              = 0.0f;
        float vz              = 0.0f;
        int32_t towardX       = 1;
        bool moving           = false;
        std::string motionName;
    };

    struct RemotePlayer
    {
        mugen::Entity entity;
        std::map<uint64_t, Snapshot> snapshots;  // 以 server_time_ms 为键
        bool hasServerSnapshot = false;
        // 完整保留服务器外观（含 pet），隐藏期间换装与重新显示共用这份事实。
        PB::Types::TownAppearance appearance;
        mugen::TownRemotePresentation presentation;
    };

    static void rememberAppearance(RemotePlayer& player, const PB::Types::TownAppearance& appearance);

    void receivePush(PendingPush push);
    void handlePush(const PB::Town::ScenePlayerEnterPush& push);
    void handlePush(const PB::Town::ScenePlayerLeavePush& push);
    void handlePush(const PB::Town::ScenePlayerAppearancePush& push);
    void handlePush(const PB::Town::ScenePlayerStatesPush& push);

    void addRemotePlayer(const PB::Types::TownPlayerInfo& info);
    void removeRemotePlayer(int64_t playerId);
    void applyAppearance(mugen::Entity entity, const PB::Types::TownAppearance& appearance);
    void pushSnapshot(int64_t playerId,
                     uint64_t serverTimeMs,
                     const PB::Types::TownMovement& movement,
                     SnapshotSource source);
    void updateClockOffset(uint64_t serverTimeMs);

    // 估计服务端当前时间（本地单调时钟 + 平滑偏移）。
    uint64_t estimatedServerNowMs() const;

    // 在指定渲染时刻采样某玩家状态；缓冲为空返回 false。
    bool sampleRemote(const RemotePlayer& player, uint64_t renderTimeMs, Snapshot* out) const;

    static mugen::FixedVec3 toFixedVec3(float x, float y, float z);

    mugen::sim::World& m_world;
    mugen::WorldPresenter* m_presenter = nullptr;
    net::NetAgent& m_agent;
    int64_t m_localPlayerId = 0;

    // 服务端时钟偏移（ms，= 服务端时间 - 本地单调时钟），EMA 平滑。
    double m_clockOffsetMs = 0.0;
    bool m_hasOffset       = false;

    uint64_t m_enterId = 0;
    bool m_enterPlayersReady = false;
    std::vector<PendingPush> m_pendingPushes;
    std::map<int64_t, RemotePlayer> m_players;
    std::vector<mugen::sim::PuppetUpdate> m_pendingPuppetUpdates;
    TownCrowdSelection m_crowdSelection;
};

}  // namespace gameui
