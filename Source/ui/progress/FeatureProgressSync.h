#pragma once

#include "net/NetAgent.h"
#include "net/client_game.pb.h"
#include "net/game_types.pb.h"

#include <cstdint>
#include <functional>
#include <string_view>
#include <string>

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

    // Apply CharacterInfo progress fields into LocalStates (after select character).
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

private:
    bool m_professionChangeInFlight = false;
    uint32_t m_professionChangeEpoch = 0;
    bool m_skillSlotsInFlight = false;
    bool m_skillSlotsDirty = false;
    uint64_t m_skillSlotsEpoch = 0;
};

}  // namespace gameui
