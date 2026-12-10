#pragma once

#include "mugen/core/StdC.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/render/battle/AvatarPresenter.h"

#    include <cstdint>
#    include <span>
#    include <vector>

namespace fairygui
{
class UIPackage;
}

NS_MG_BEGIN

// 头顶生命条消费端：独立持有 Screen_Battle 包，并按同一帧借用的行重建血条。
class OverheadHpPresenter final
{
public:
    // 构造时同步尝试一次包加载并校验导出项；校验失败后不再重试。
    OverheadHpPresenter();
    // 先释放血条，再平衡释放构造时登记的包引用。
    ~OverheadHpPresenter();

    OverheadHpPresenter(const OverheadHpPresenter&) = delete;
    OverheadHpPresenter& operator=(const OverheadHpPresenter&) = delete;
    OverheadHpPresenter(OverheadHpPresenter&&) = delete;
    OverheadHpPresenter& operator=(OverheadHpPresenter&&) = delete;

    // 包与导出图片项均通过校验时为 true。
    bool ready() const noexcept { return m_ready; }

    // 用完整行集合重建/更新血条；空集合移除全部，未出现的旧血条也会被移除。
    void present(std::span<const OverheadHpRow> rows, ax::Node& entityLayer);

    // 移除全部血条，保留成功的包持有与就绪状态。
    void clear();

private:
    // 单个血条：背景 Sprite 直接挂在实体层，填充 Sprite 作为其子节点向左对齐。
    struct Bar
    {
        // 行身份：完整代际实体。
        Entity entity{};
        // 行身份：角色配置身份。
        int32_t configId = 0;
        // 背景节点，同时用作填充的父节点。
        ax::Sprite* background = nullptr;
        // 左到右填充节点，按生命比例横向缩放。
        ax::Sprite* fill = nullptr;
    };

    // 校验已加载包的包名/ID、图集与两个导出图片项；失败时输出英文诊断。
    bool validatePackage();
    // 校验单个导出图片项，返回可用的 SpriteFrame；项或图集不匹配时返回空。
    ax::SpriteFrame* validateImageItem(fairygui::UIPackage& package, const char* itemId, const char* itemName,
                                       int32_t width, int32_t height, const ax::Rect& expectedRect,
                                       ax::Texture2D* atlasTexture);
    // 创建并挂载一个血条。
    Bar createBar(const OverheadHpRow& row, ax::Node& entityLayer);
    // 从父层摘除一个血条并清空其节点指针。
    void destroyBar(Bar& bar);
    // 按最新行更新锚点位置与填充比例，不改变节点身份。
    void applyRow(Bar& bar, const OverheadHpRow& row) const;

    // 构造时是否已登记包引用；析构必须平衡释放。
    bool m_holdsPackage = false;
    // 包与导出项均通过校验。
    bool m_ready = false;
    // 背景 SpriteFrame；由包内项持有，包引用存活期间有效。
    ax::SpriteFrame* m_backgroundFrame = nullptr;
    // 填充 SpriteFrame；由包内项持有，包引用存活期间有效。
    ax::SpriteFrame* m_fillFrame = nullptr;
    // 当前血条，按最近一次 present 的创建顺序排列。
    std::vector<Bar> m_bars;
};

NS_MG_END

#endif  // RUNTIME_IN_AXMOL
