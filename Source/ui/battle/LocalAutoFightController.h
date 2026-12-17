#pragma once

#include "mugen/sim/input/FrameInput.h"
#include "mugen/sim/input/InputSampler.h"
#include "mugen/sim/World.h"
#include "ui/battle/AutoFightSkills.h"
#include "ui/battle/AutoFightTactics.h"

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
    // 临时手动接管期间仍保持开启，允许玩家随时主动关闭。
    bool isActive() const { return m_active; }

    // 同步房间与玩家状态；输入冻结时也要检查终止条件，避免漏掉短暂状态变化。
    void observeWorld(const mugen::sim::World& world, mugen::Entity player);

    // 真实操作优先；松手后连续空采样满一秒，下一帧恢复自动输入。
    std::optional<mugen::sim::PlayerInput> sample(const mugen::sim::World& world,
                                                  mugen::Entity player,
                                                  mugen::sim::InputSampler& sampler);

private:
    // 神器活动槽数量，与 sim 的 kArtifactSlotCount 一致。
    static constexpr size_t kArtifactSlotCount = 2;

    // 清除房间内的选敌、指令和施放记录，不改变手动接管时间和输入基线。
    void resetRoom();

    // 仅在自动控制且房间正在战斗时选敌、移动和出招。
    mugen::sim::PlayerInput sampleCombat(const mugen::sim::World& world, mugen::Entity player);

    // 即使本帧不发键，也要观察各神器槽的连续就绪期是否中断。
    std::optional<mugen::sim::InputKey> chooseArtifact(const mugen::sim::World& world, mugen::Entity player,
                                                       bool allowAttack);

    bool m_active = false;
    // 只在可操作的空采样帧递减。
    int32_t m_manualFramesLeft = 0;
    // 阻塞帧已向模拟提交空电平，下一次采样须以此为准，即使期间关闭了自动。
    bool m_submittedNeutralWhileBlocked = false;
    // 同一房间内优先沿用上次采样的目标；重复进入同一地图也重新选敌。
    int32_t m_roomId = 0;
    uint64_t m_enteredFrame = 0;
    mugen::Entity m_target{};
    AutoFightTactics m_tactics;
    AutoFightSkills m_skills;
    // 各神器槽在“占用+可施放+允许自动+存在敌对目标”连续成立期间是否已自动发过键；
    // 条件断开、槽位行缺失、reset 或 stop 后清零。
    std::array<bool, kArtifactSlotCount> m_artifactEmitted{};
};

}  // namespace gameui
