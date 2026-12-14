#pragma once

#include "net/NetAgent.h"
#include "net/client_game.pb.h"
#include "net/game_types.pb.h"
#include "ui/input/ArtifactLoadoutData.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <string>
#include <vector>

namespace gameui
{

// AppContext-owned NetAgent that hydrates LocalStates from SelectCharacter and
// pushes fashion/armament/skill/pet progress to the lobby game server.
class FeatureProgressSync : public net::NetAgent
{
public:
    FeatureProgressSync() = default;

    // Facade → AppContext::featureProgressSync(); asserts AppContext exists.
    static FeatureProgressSync* getInstance();
    static FeatureProgressSync& instance() { return *getInstance(); }

    using ProfessionChangeCompletion = std::function<void(bool success, std::string_view error)>;

    void resetSession();
    // 每次刷新本地状态，只有选角确认后的首次装载允许补种。
    void hydrateFromCharacter(const PB::Types::CharacterInfo& character);

    // 切职单一入口。成功：原子更新 session.selectedCharacter.professionId+skillSlots 并刷新 SkillLocalState。
    // 失败不改本地状态。completion 的 error 为英文，成功时为空。
    void changeProfession(int32_t professionId, ProfessionChangeCompletion completion);

    void syncFashionWear(const PB::Game::FashionWearReq& req);
    void syncArmaments();
    void syncSkillSlots();
    // level>0 为已核验的权威等级；success=false 且 level>0 仅表示 code=7 的过期刷新。
    // 其余失败 level=0，拒绝、发送失败和超时均通知 completion。
    using SkillUpgradeCompletion = std::function<void(bool, int32_t, const std::string&)>;
    void upgradeSkill(int32_t leafId, int32_t professionId, int32_t expectedLevel,
                      SkillUpgradeCompletion completion);
    bool professionChangePending() const { return m_professionChangeInFlight; }
    void syncPets();

    // 双槽神器装配推送；空向量表示清空全部槽位（服务端按缺位 DELETE-replace）。
    // 成功：先写本地存储再回调 completion(true, "")；失败 error 为英文且不写库。
    using ArtifactSlotSyncCompletion = std::function<void(bool success, std::string_view error)>;
    void syncArtifactSlots(const std::vector<mugen::sim::ArtifactSlotSetup>& slots,
                           ArtifactSlotSyncCompletion completion);

    // 在途请求快照（按值拷贝）：无在途返回空；在途且脏返回最新待发装配，
    // 否则返回已发送的装配。供面板在 ack 写库前回填草稿，避免读到过期存储。
    std::optional<std::vector<mugen::sim::ArtifactSlotSetup>> pendingArtifactSlots() const;

private:
    void scheduleMissingSeeds(const PB::Types::CharacterInfo& character);
    uint64_t m_hydrationEpoch = 0;
    uint64_t m_seededGeneration = 0;
    bool m_professionChangeInFlight = false;
    uint32_t m_professionChangeEpoch = 0;
    bool m_skillSlotsInFlight = false;
    bool m_skillSlotsDirty = false;
    uint64_t m_skillSlotsEpoch = 0;
    // 神器槽位沿用技能槽在途模式；Pending 为在途期间记住的最新装配与回调，
    // 在途请求成功确认后自动补发。Requested 为本次实际发送的装配快照，
    // 生命周期与 InFlight 一致，供 pendingArtifactSlots 读取。
    bool m_artifactSlotsInFlight = false;
    bool m_artifactSlotsDirty = false;
    uint64_t m_artifactSlotsEpoch = 0;
    std::vector<mugen::sim::ArtifactSlotSetup> m_artifactSlotsPending;
    ArtifactSlotSyncCompletion m_artifactSlotsPendingCompletion;
    std::vector<mugen::sim::ArtifactSlotSetup> m_artifactSlotsRequested;
    // 同步回调可能销毁整个上下文，检查代次前先确认同步器仍然存活。
    std::shared_ptr<const int> m_syncLifetime = std::make_shared<const int>(0);
};

}  // namespace gameui
