#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace gameui
{

// 远端玩家的三档表现预算，本地玩家不参与名单。
enum class TownCrowdQuality : uint8_t
{
    Low,
    Default,
    High,
};

// 显示、正常动画和装饰分别计数；装饰只分配给正常动画玩家。
struct TownCrowdBudgets
{
    size_t visible;
    size_t fullAnimation;
    size_t decorations;
};

TownCrowdBudgets townCrowdBudgets(TownCrowdQuality quality);

// 相机反算后的世界平面范围，纵轴对应角色的 y + z。
struct TownCrowdViewport
{
    float left;
    float bottom;
    float right;
    float top;
};

struct TownCrowdPoint
{
    float x;
    float y;
};

// 调用者仅提供当前场景内的远端玩家，playerId 必须唯一。
struct TownCrowdCandidate
{
    int64_t playerId;
    TownCrowdPoint position;
    bool important = false;
    // 仅影响正常动画名额，不改变显示名单和装饰的排序。
    bool moving = false;
};

struct TownCrowdPresentation
{
    int64_t playerId;
    bool visible       = false;
    bool fullAnimation = false;
    bool decorations   = false;
};

// 仅保存表现名单的驻留和镜头迟滞，不读写模拟或系统时钟。
class TownCrowdSelection
{
public:
    void setQuality(TownCrowdQuality quality);
    TownCrowdQuality quality() const { return m_quality; }

    // nowMs 为调用者提供的单调毫秒时间；每帧过滤屏外，普通名单每 200ms 重评。
    std::vector<TownCrowdPresentation> update(uint64_t nowMs,
                                            const TownCrowdViewport& viewport,
                                            TownCrowdPoint focus,
                                            const std::vector<TownCrowdCandidate>& candidates);
    // 离场立即清理名单记忆，避免同 id 重返时继承旧驻留。
    void forget(int64_t playerId);
    void clear();
    size_t trackedPlayerCount() const { return m_insideViewport.size(); }

private:
    // 屏外保留分配时间，回到镜头后仍受各预算上限约束。
    using AdmissionTimes = std::map<int64_t, uint64_t>;

    TownCrowdQuality m_quality = TownCrowdQuality::Default;
    bool m_qualityChanged     = false;
    std::optional<uint64_t> m_lastEvaluationMs;
    std::map<int64_t, bool> m_insideViewport;
    AdmissionTimes m_visibleSince;
    AdmissionTimes m_fullAnimationSince;
    AdmissionTimes m_decorationsSince;
};

}  // namespace gameui
