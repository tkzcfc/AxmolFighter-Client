#pragma once

#include "mugen/sim/World.h"
#include "mugen/sim/input/InputSampler.h"
#include "mugen/sim/present/PresentationEvent.h"
#include "mugen/sim/view/WorldView.h"
#include "ui/battle/BattleTouchInput.h"
#include "ui/input/InputFocus.h"

#include <cstdint>
#include <optional>
#include <variant>
#include <vector>

namespace gameui
{

// WorldPresenter::present / presentEvents 的批次确认。与 presentationReady 的资源就绪分离。
enum class PresentationAck : uint8_t
{
    Preparing,
    Presented,
    Failed,
};

// 当前交付的值快照。回调只携带候选或批次编号，不借用世界或事件队列。
struct BattleDelivery
{
    uint64_t scene = 0;
    uint64_t branch = 0;
    uint64_t candidate = 0;
    uint64_t batch = 0;
    uint64_t frame = 0;
    mugen::sim::MapPresentationView map{};
    PresentationAck ack = PresentationAck::Preparing;
    bool retryable = false;
    bool mapFailure = false;
    bool awaitingReveal = false;
};

// 调用方在引导完成和每次成功 tick 后保留有序副本；零 tick 不得重新收集世界队列。
class LocalPresentationBatch
{
public:
    // 仅在引导完成或每次成功 tick 后调用一次，保持原始帧号、顺序与载荷。
    void collect(const mugen::sim::World& world)
    {
        const auto& events = mugen::sim::view::worldEvents(world);
        m_events.insert(m_events.end(), events.begin(), events.end());
    }

    const std::vector<mugen::sim::PresentationEvent>& events() const { return m_events; }

    // 仅 Presented 清空整份有序副本。Preparing / Failed 保留，供零 tick 重试。
    void consumeIfPresented(PresentationAck ack)
    {
        if (ack == PresentationAck::Presented)
            clear();
    }

    // 初始化与退出边界清空；呈现路径必须走 consumeIfPresented。
    void clear() { m_events.clear(); }

private:
    // 按 tick 先后、帧内原始顺序排列的待交付批次。
    std::vector<mugen::sim::PresentationEvent> m_events;
};

// 已发布过的房间在 Preparing / Failed 期间冻结操作；Presented 后才解冻。
inline bool gameplayFrozenAfterPublish(bool hasPublished, PresentationAck ack) noexcept
{
    return hasPublished && ack != PresentationAck::Presented;
}

// HUD 世界、玩家与目标共用一次确认。入口、回绕和同帧快照替换都由发布代次区分。
class BattleHudPublication
{
public:
    // 只在冻结上升沿返回 true，重试期间不得重复取消触屏所有权。
    bool apply(PresentationAck ack, uint64_t revision, const mugen::sim::World& world, mugen::Entity player,
               const std::vector<mugen::sim::PresentationEvent>& events)
    {
        const bool wasFrozen = frozen();
        m_ack = ack;
        if (ack != PresentationAck::Presented)
            return !wasFrozen && frozen();

        using namespace mugen::sim;
        const auto eligible = [&](mugen::Entity entity) {
            const auto info = view::readEntityRoleInfo(world, entity);
            return info.valid && info.roleType != mugen::EntityRoleType::kHero;
        };
        if (revision != m_revision || (m_target.value != 0 && !eligible(m_target)))
            m_target = {};
        const auto frame = view::worldFrame(world);
        const auto enteredFrame = view::readMapPresentation(world).enteredFrame;
        for (const auto& event : events)
        {
            // 与 WorldPresenter 的交付批次一致：P12 切房，入口帧的 P11 仍属旧房，引导帧零例外。
            if (event.frame > frame || (enteredFrame > 0 && event.frame <= enteredFrame))
                continue;
            if (std::holds_alternative<HurtNumber>(event.payload) && eligible(event.entity))
                m_target = event.entity;
        }
        m_revision = revision;
        m_world = world.clone();
        m_player = player;
        return false;
    }

    PresentationAck lastAck() const { return m_ack; }
    bool published() const { return m_world.has_value(); }
    bool frozen() const { return gameplayFrozenAfterPublish(published(), m_ack); }
    const mugen::sim::World& world() const { return *m_world; }
    mugen::Entity player() const { return m_player; }
    mugen::Entity lastHurtTarget() const { return m_target; }

private:
    PresentationAck m_ack = PresentationAck::Preparing;
    uint64_t m_revision = 0;
    std::optional<mugen::sim::World> m_world;
    mugen::Entity m_player{};
    mugen::Entity m_target{};
};

// 缺席槽位会沿用旧电平。联网输入可能已安排到未来帧，不能从当前预测世界反推提交基线。
class BattleInputBoundary
{
public:
    void submitted(const mugen::sim::PlayerInput& input)
    {
        m_held = input.held;
        m_needsNeutral = input.direction != mugen::sim::InputDirection::Neutral;
        m_pending = false;
    }

    // 只在 resync 成功且 resetBaseline 刚清空边沿时调用。副本的差量可还原快照按住，
    // 真实采样器仍保留物理电平。方向有差异时也显式提交一次 Neutral。
    void resynced(mugen::sim::InputSampler& sampler, bool frozen)
    {
        auto probe = sampler;
        const auto delta = probe.sample(0);
        m_held = (delta.held & ~delta.pressed) | delta.released;
        m_needsNeutral = sampler.hasChange() || delta.direction != mugen::sim::InputDirection::Neutral;
        m_pending = false;
        if (frozen)
        {
            sampler.releaseAll();
            queueNeutral(sampler);
        }
    }

    void freeze(mugen::sim::InputSampler& sampler, BattleTouchInput& touch)
    {
        touch.cancel();
        if (InputFocus::sampler() == &sampler)
            InputFocus::releaseHeld();
        else
            sampler.releaseAll();
        queueNeutral(sampler);
    }

    // 零 tick 或网络尚未准入时保留到下一次提交，即使其间已解冻。
    std::optional<mugen::sim::PlayerInput> pendingNeutral(uint32_t slot) const
    {
        if (!m_pending)
            return std::nullopt;
        mugen::sim::PlayerInput input;
        input.slot = slot;
        input.released = m_held;
        return input;
    }

private:
    void queueNeutral(mugen::sim::InputSampler& sampler)
    {
        // releaseAll 保留未采样的按下和松开。丢弃两者，只为已提交的按住生成一次松开。
        sampler.resetBaseline(mugen::sim::InputDirection::Neutral, mugen::sim::InputKey::None);
        m_pending = m_needsNeutral || m_held != mugen::sim::InputKey::None;
    }

    mugen::sim::InputKeyMask m_held = mugen::sim::InputKey::None;
    bool m_needsNeutral = false;
    bool m_pending = false;
};

}  // namespace gameui
