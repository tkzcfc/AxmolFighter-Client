#pragma once

#include "mugen/sim/input/FrameInput.h"
#include "mugen/sim/input/InputSampler.h"
#include "mugen/sim/World.h"

#include <array>
#include <cstddef>
#include <optional>

namespace gameui
{

class LocalAutoFightController
{
public:
    void reset();
    void stop();
    // 当前是否处于自动战斗生效状态；物理输入接手或 stop 后立即为假。
    bool isActive() const { return m_active; }

    // 采样本帧玩家输入：自动战斗生效且无物理输入时返回合成输入；
    // 物理输入出现即停用并回传采样；已停用时空采样也回传（缺帧会保留旧方向）。
    std::optional<mugen::sim::PlayerInput> sample(const mugen::sim::World& world,
                                                  mugen::Entity player,
                                                  mugen::sim::InputSampler& sampler);

private:
    // 神器活动槽数量，与 sim 的 kArtifactSlotCount 一致。
    static constexpr size_t kArtifactSlotCount = 2;

    // 自动施放选择：优先未发过键的就绪神器槽，再回退装配栏与普攻；
    // 会推进各槽“本次连续就绪期间已发键”标记，因此不是纯查询。
    std::optional<mugen::sim::InputKey> chooseAction(const mugen::sim::World& world, mugen::Entity player);
    mugen::sim::InputDirection chooseDirection(const mugen::sim::World& world,
                                               mugen::Entity player) const;

    bool m_active = false;
    mugen::sim::InputKey m_syntheticHeld = mugen::sim::InputKey::None;
    // 各神器槽在“占用+可施放+允许自动+存在敌对目标”连续成立期间是否已自动发过键；
    // 条件断开、槽位行缺失、reset 或 stop 后清零。
    std::array<bool, kArtifactSlotCount> m_artifactEmitted{};
};

}  // namespace gameui
