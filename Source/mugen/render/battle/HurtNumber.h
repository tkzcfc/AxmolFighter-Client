#pragma once

#include "mugen/core/StdC.h"
#include "mugen/sim/World.h"
#include "mugen/sim/present/PresentationEvent.h"
#include "mugen/sim/view/WorldView.h"

#ifdef RUNTIME_IN_AXMOL

#    include <array>
#    include <optional>
#    include <random>
#    include <string_view>
#    include <vector>

NS_MG_BEGIN

// 伤害飘字：位图字体标签池，数字外观与动画时序见 .cpp。
class HurtNumber
{
public:
    // 开战前加载飘字字体；图集缺失时在资源边界直接失败。
    explicit HurtNumber(ax::Node& root);
    // 消费数值和文字提示事件，创建飘字。
    void consume(const sim::PresentationEvent& event, sim::World& world);
    // 按渲染帧推进全部飘字动画。
    void update(float delta);
    // 摘除全部飘字与池内标签。
    void clear();

private:
    // 飘字使用的位图字体种类，同时是标签池下标。
    enum class Face : int32_t
    {
        // 玩家方打出的普通伤害。
        kNormal = 0,
        // 敌方打到玩家方的伤害。
        kHero,
        // 暴击伤害。
        kCrit,
        // 独立提示或随数字出现的文字。
        kWord,
        kCount
    };
    // 一组飘字共用锚点和时钟，整组入场和回收。
    struct Item
    {
        // 主标签显示数字或独立提示。
        ax::Label* label = nullptr;
        // 主标签所属字体池。
        Face face = Face::kNormal;
        // 数字上方的配套文字，独立提示和普通数字无此标签。
        ax::Label* word = nullptr;
        // 飘字所属的目标和逻辑帧。
        Entity entity{};
        uint64_t frame = 0;
        // 当前步整组在飘字层所占的范围，供同帧后入场的飘字避让。
        ax::Rect bounds;
        // 首次重叠时确定避让方向，防止缩放改变组中心后上下跳动。
        std::optional<bool> shiftAbove;
        // 飘字锚点（世界坐标），动画在其上叠加上升位移。
        float x = 0.0f;
        float y = 0.0f;
        // 已执行的动画步数与当前步内累计毫秒。
        int step      = 0;
        float carryMs = 0.0f;
    };

    // 每组只取一次随机偏移，暴击的伴随字形使用相同的锚点。
    void spawn(const sim::PresentationEvent& event, Face face, std::string_view text, float x, float y);
    // 按当前步数统一布局和播放整组标签。
    void applyStep(Item& item) const;
    // 保留先到组的落点，重叠时将后到组整体移开。
    void separate(Item& item) const;
    // 取一个同字体的空闲标签，没有则新建。
    ax::Label* acquireLabel(Face face);
    // 将一个标签放回对应的字体池。
    void recycleLabel(Face face, ax::Label* label);
    // 回收整组，释放占用的标签名额。
    void recycle(const Item& item);
    // 随机偏移，范围 [-30, 30] 的整数。
    float randomOffset();

    // 世界坐标下的飘字层。
    ax::Node& m_root;
    // 按入场顺序存放的飘字组。
    std::vector<Item> m_active;
    // 上限按可见标签计数，配套文字额外占一个名额。
    size_t m_activeLabels = 0;
    // 每套字体独立复用标签。
    std::array<std::vector<ax::Label*>, static_cast<size_t>(Face::kCount)> m_pool;
    // 仅用于表现偏移，不消耗战斗随机数。
    std::minstd_rand m_random{0x7A11u};
};

NS_MG_END

#endif
