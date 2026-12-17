#pragma once

#include "mugen/render/battle/WorldPresenter.h"
#include "ui/battle/LocalPresentationBatch.h"

#include <cstdlib>
#include <optional>

namespace gameui
{

inline PresentationAck mapPresentationAck(mugen::PresentationStatus status)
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
    MG_LOG_E("Invalid presentation status: {}", static_cast<int>(status));
    std::abort();
}

// 模式持有事件和 HUD 副本，只按 present 本次同步返回值发布和退役。
class BattlePresentation
{
public:
    BattlePresentation() { reset(); }

    BattleDelivery delivery() const { return m_delivery; }

    void reset()
    {
        m_delivery = {};
        m_delivery.scene = nextId();
        m_delivery.branch = 1;
        m_revealed.reset();
        m_retried = false;
    }

    // 即使回滚到同一入口、同一帧，旧候选的重试和揭盖回调也必须失效。
    void invalidate(mugen::WorldPresenter& presenter)
    {
        ++m_delivery.branch;
        m_delivery.candidate = 0;
        m_delivery.batch = 0;
        m_delivery.frame = 0;
        m_delivery.awaitingReveal = false;
        m_delivery.retryable = false;
        // 失败记录也是显式重建需要的凭据。等纠正后的入口确定再决定是否撤销。
        if (m_delivery.ack == PresentationAck::Failed)
            return;
        presenter.invalidatePending();
        m_delivery.ack = PresentationAck::Preparing;
    }

    bool retry(mugen::WorldPresenter& presenter, uint64_t candidate)
    {
        if (candidate != m_delivery.candidate || m_delivery.ack != PresentationAck::Failed ||
            !m_delivery.retryable || !presenter.canRebuildPresentation())
            return false;

        m_retried = true;
        m_delivery.retryable = false;
        if (!presenter.rebuildFailedPresentation())
        {
            m_delivery.mapFailure = presenter.mapPreparationFailed();
            return false;
        }
        m_delivery.candidate = nextId();
        m_delivery.batch = 0;
        m_delivery.ack = PresentationAck::Preparing;
        m_delivery.mapFailure = false;
        return true;
    }

    void reveal(uint64_t batch)
    {
        if (!m_delivery.awaitingReveal || batch != m_delivery.batch)
            return;
        m_revealed = m_delivery.map;
        m_delivery.awaitingReveal = false;
    }

    // 只冻结操作输入，首次准备和等待揭盖期间仍需推进并交付。
    bool frozen() const { return m_delivery.ack != PresentationAck::Presented || m_delivery.awaitingReveal; }

    PresentationAck present(mugen::WorldPresenter& presenter,
                            const std::vector<mugen::sim::PresentationEvent>& events,
                            mugen::sim::World& world, float alpha, float delta)
    {
        const auto map = mugen::sim::view::readMapPresentation(world);
        const auto frame = mugen::sim::view::worldFrame(world);
        if (frame < m_delivery.frame)
            invalidate(presenter);

        // 预测纠正可能只改写进入帧。目标资源和房间没变时沿用失败锁与重试额度。
        if (!m_delivery.candidate && map.mapKey == m_delivery.map.mapKey && map.roomId == m_delivery.map.roomId)
            m_delivery.map = map;
        if (map != m_delivery.map)
        {
            if (m_delivery.ack == PresentationAck::Failed)
                presenter.invalidatePending();
            m_delivery.candidate = 0;
            m_delivery.map = map;
            m_delivery.ack = PresentationAck::Preparing;
            m_delivery.retryable = false;
            m_delivery.mapFailure = false;
            m_retried = false;
        }
        if (!m_delivery.candidate)
            m_delivery.candidate = nextId();
        m_delivery.frame = frame;
        if (m_delivery.ack == PresentationAck::Failed)
        {
            m_delivery.retryable = !m_retried && presenter.canRebuildPresentation();
            return PresentationAck::Failed;
        }

        m_delivery.batch = nextId();
        m_delivery.ack = mapPresentationAck(presenter.presentEvents(events, world, alpha, delta));
        // 同入口纠正若跨过 Preparing / Failed，恢复后也要等遮挡实际撤下。
        if (m_delivery.ack != PresentationAck::Presented)
            m_revealed.reset();
        m_delivery.awaitingReveal = m_delivery.ack == PresentationAck::Presented && m_revealed != map;
        if (m_delivery.ack == PresentationAck::Failed)
        {
            m_delivery.mapFailure = presenter.mapPreparationFailed();
            m_delivery.retryable = !m_retried && presenter.canRebuildPresentation();
        }
        return m_delivery.ack;
    }

private:
    // UI 主线程统一分配，避免场景重建后仅携带单个编号的回调误命中新场。
    static uint64_t nextId()
    {
        static uint64_t id = 0;
        return ++id;
    }

    BattleDelivery m_delivery;
    std::optional<mugen::sim::MapPresentationView> m_revealed;
    bool m_retried = false;
};

}  // namespace gameui
