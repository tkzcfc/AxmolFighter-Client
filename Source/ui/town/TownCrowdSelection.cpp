#include "ui/town/TownCrowdSelection.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace gameui
{
namespace
{
constexpr uint64_t kReevaluationMs = 200;
constexpr uint64_t kResidenceMs    = 2500;
// 包围盒以脚底为原点，覆盖武器和头顶；出镜缓冲大于入镜缓冲，避免边缘闪烁。
constexpr float kRoleHalfWidth = 96.0f;
constexpr float kRoleHeight    = 240.0f;
constexpr float kRoleFootDepth = 24.0f;
constexpr float kEnterMargin   = 48.0f;
constexpr float kExitMargin    = 128.0f;
// 驻留期间只接受同时满足相对和绝对距离改善的替换。
constexpr float kSignificantRatio    = 0.65f;
constexpr float kSignificantDistance = 80.0f;

using AdmissionTimes = std::map<int64_t, uint64_t>;

struct RankedCandidate
{
    int64_t playerId;
    float distance;
    bool important;
    bool moving;
    bool insideViewport;
};

bool intersectsViewport(TownCrowdPoint position, const TownCrowdViewport& viewport, bool wasInside)
{
    if (viewport.right <= viewport.left || viewport.top <= viewport.bottom)
        return false;
    const float margin = wasInside ? kExitMargin : kEnterMargin;
    return position.x + kRoleHalfWidth >= viewport.left - margin &&
           position.x - kRoleHalfWidth <= viewport.right + margin &&
           position.y + kRoleHeight >= viewport.bottom - margin &&
           position.y - kRoleFootDepth <= viewport.top + margin;
}

bool ranksBefore(const RankedCandidate* lhs, const RankedCandidate* rhs)
{
    if (lhs->important != rhs->important)
        return lhs->important;
    if (lhs->distance != rhs->distance)
        return lhs->distance < rhs->distance;
    return lhs->playerId < rhs->playerId;
}

// 正常动画优先保障重要对象，其次保障已显示的移动玩家。
bool animationRanksBefore(const RankedCandidate* lhs, const RankedCandidate* rhs)
{
    if (lhs->important != rhs->important)
        return lhs->important;
    if (!lhs->important && lhs->moving != rhs->moving)
        return lhs->moving;
    return ranksBefore(lhs, rhs);
}

// 同一选择过程用于三种预算，重要对象可在普通重评间隔内顶替。
AdmissionTimes selectSlots(const std::vector<const RankedCandidate*>& candidates,
                          const AdmissionTimes& previous,
                          size_t budget,
                          uint64_t nowMs,
                          bool reevaluate,
                          bool prioritizeMoving)
{
    std::vector<const RankedCandidate*> selected;
    selected.reserve(budget);
    for (const auto* candidate : candidates)
    {
        if (selected.size() == budget)
            break;
        if (candidate->important)
            selected.push_back(candidate);
    }
    for (const auto* candidate : candidates)
    {
        if (selected.size() == budget)
            break;
        if (!candidate->important && previous.contains(candidate->playerId))
            selected.push_back(candidate);
    }

    if (reevaluate)
    {
        for (const auto* candidate : candidates)
        {
            if (std::find(selected.begin(), selected.end(), candidate) != selected.end())
                continue;
            if (selected.size() < budget)
            {
                selected.push_back(candidate);
                continue;
            }

            auto victim = selected.end();
            for (auto it = selected.begin(); it != selected.end(); ++it)
            {
                if ((*it)->important)
                    continue;
                // 跨移动优先级的提升不等待驻留；同级仍需距离改善和驻留迟滞。
                const bool movementImproves = prioritizeMoving && candidate->moving && !(*it)->moving;
                const bool samePriority = !prioritizeMoving || candidate->moving == (*it)->moving;
                if (!movementImproves && (!samePriority || candidate->distance >= (*it)->distance))
                    continue;
                const auto admission = previous.find((*it)->playerId);
                const uint64_t since = admission == previous.end() ? nowMs : admission->second;
                const bool residenceExpired = nowMs >= since && nowMs - since >= kResidenceMs;
                const bool significantlyCloser =
                    candidate->distance <= (*it)->distance * kSignificantRatio &&
                    (*it)->distance - candidate->distance >= kSignificantDistance;
                if ((movementImproves || residenceExpired || significantlyCloser) &&
                    (victim == selected.end() || (prioritizeMoving ? animationRanksBefore(*victim, *it)
                                                                  : ranksBefore(*victim, *it))))
                    victim = it;
            }
            if (victim != selected.end())
                *victim = candidate;
        }
    }

    AdmissionTimes result;
    for (const auto* candidate : selected)
    {
        const auto admission = previous.find(candidate->playerId);
        result.emplace(candidate->playerId, admission == previous.end() ? nowMs : admission->second);
    }
    return result;
}

void rememberAdmissions(AdmissionTimes& history,
                       const AdmissionTimes& selected,
                       const std::vector<RankedCandidate>& candidates)
{
    for (const auto& candidate : candidates)
    {
        if (!candidate.insideViewport)
            continue;
        const auto admission = selected.find(candidate.playerId);
        if (admission == selected.end())
            history.erase(candidate.playerId);
        else
            history.insert_or_assign(candidate.playerId, admission->second);
    }
}
}  // namespace

TownCrowdBudgets townCrowdBudgets(TownCrowdQuality quality)
{
    switch (quality)
    {
    case TownCrowdQuality::Low:
        return {6, 2, 0};
    case TownCrowdQuality::Default:
        return {12, 4, 2};
    case TownCrowdQuality::High:
        return {20, 8, 4};
    }
    std::abort();
}

void TownCrowdSelection::setQuality(TownCrowdQuality quality)
{
    if (m_quality != quality)
    {
        m_quality        = quality;
        m_qualityChanged = true;
    }
}

std::vector<TownCrowdPresentation> TownCrowdSelection::update(
    uint64_t nowMs,
    const TownCrowdViewport& viewport,
    TownCrowdPoint focus,
    const std::vector<TownCrowdCandidate>& candidates)
{
    const bool reevaluate = m_qualityChanged || !m_lastEvaluationMs ||
                            (nowMs >= *m_lastEvaluationMs && nowMs - *m_lastEvaluationMs >= kReevaluationMs);
    if (reevaluate)
    {
        m_lastEvaluationMs = nowMs;
        m_qualityChanged  = false;
    }

    std::map<int64_t, bool> insideViewport;
    std::vector<RankedCandidate> ranked;
    ranked.reserve(candidates.size());
    for (const auto& candidate : candidates)
    {
        const auto previous = m_insideViewport.find(candidate.playerId);
        const bool inside = intersectsViewport(candidate.position, viewport,
                                               previous != m_insideViewport.end() && previous->second);
        insideViewport.emplace(candidate.playerId, inside);
        ranked.push_back({candidate.playerId,
                          std::hypot(candidate.position.x - focus.x, candidate.position.y - focus.y),
                          candidate.important, candidate.moving, inside});
    }
    // 输入名单是全量快照；离场清理不受 200ms 重评周期影响。
    for (const auto& entry : m_insideViewport)
    {
        const auto playerId = entry.first;
        if (!insideViewport.contains(playerId))
        {
            m_visibleSince.erase(playerId);
            m_fullAnimationSince.erase(playerId);
            m_decorationsSince.erase(playerId);
        }
    }
    m_insideViewport = std::move(insideViewport);

    std::vector<const RankedCandidate*> eligible;
    eligible.reserve(ranked.size());
    for (const auto& candidate : ranked)
    {
        if (candidate.insideViewport)
            eligible.push_back(&candidate);
    }
    std::sort(eligible.begin(), eligible.end(), ranksBefore);

    const auto budgets = townCrowdBudgets(m_quality);
    const auto visible = selectSlots(eligible, m_visibleSince, budgets.visible, nowMs, reevaluate, false);
    std::erase_if(eligible, [&visible](const auto* candidate) { return !visible.contains(candidate->playerId); });
    if (reevaluate)
        std::sort(eligible.begin(), eligible.end(), animationRanksBefore);
    const auto full = selectSlots(eligible, m_fullAnimationSince, budgets.fullAnimation, nowMs, reevaluate, true);
    std::erase_if(eligible, [&full](const auto* candidate) { return !full.contains(candidate->playerId); });
    std::sort(eligible.begin(), eligible.end(), ranksBefore);
    const auto decorations = selectSlots(eligible, m_decorationsSince, budgets.decorations, nowMs, reevaluate, false);
    rememberAdmissions(m_visibleSince, visible, ranked);
    rememberAdmissions(m_fullAnimationSince, full, ranked);
    rememberAdmissions(m_decorationsSince, decorations, ranked);

    std::vector<TownCrowdPresentation> result;
    result.reserve(ranked.size());
    for (const auto& candidate : ranked)
        result.push_back({candidate.playerId, visible.contains(candidate.playerId), full.contains(candidate.playerId),
                          decorations.contains(candidate.playerId)});
    return result;
}

void TownCrowdSelection::forget(int64_t playerId)
{
    m_insideViewport.erase(playerId);
    m_visibleSince.erase(playerId);
    m_fullAnimationSince.erase(playerId);
    m_decorationsSince.erase(playerId);
}

void TownCrowdSelection::clear()
{
    m_insideViewport.clear();
    m_visibleSince.clear();
    m_fullAnimationSince.clear();
    m_decorationsSince.clear();
    m_lastEvaluationMs.reset();
}

}  // namespace gameui
