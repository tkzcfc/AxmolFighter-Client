#pragma once

#include "mugen/sim/input/InputTypes.h"
#include "mugen/sim/view/HudView.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace gameui
{

// 装配栏一格的界面绑定条目：关联表下标、逻辑键与只读视图数据。
struct HotbarSlotEntry
{
    // 在 hotbar_slot 表中的下标（0 起）。
    size_t hotbarIndex = 0;
    // 对应的逻辑按键。
    mugen::sim::InputKey key = mugen::sim::InputKey::None;
    // 装配栏只读摘要。
    mugen::sim::view::HotbarRow row;
};

// 装配栏一页的条目集合，页码来自配置 hotbar_slot.page。
struct HotbarPage
{
    // 配置页码。
    int32_t pageNumber = 0;
    // 本页包含的栏位列表。
    std::vector<HotbarSlotEntry> entries;
};

// 装配栏翻页状态与按住键追踪（纯界面状态，不进入 sim）。
class HotbarPager
{
public:
    // 按 HudView::hotbarRows 的配置页码分组重建页表，重置当前页与按住状态。
    void reset(const std::vector<mugen::sim::view::HotbarRow>& rows)
    {
        m_pages.clear();
        m_currentPage = 0;
        m_heldKeys    = mugen::sim::InputKey::None;

        for (size_t i = 0; i < rows.size(); ++i)
        {
            const auto& row     = rows[i];
            HotbarPage* target  = findPage(row.page);
            if (!target)
            {
                m_pages.push_back(HotbarPage{row.page, {}});
                target = &m_pages.back();
            }
            target->entries.push_back(HotbarSlotEntry{i, mugen::sim::hotbarKey(i), row});
        }
    }

    size_t pageCount() const { return m_pages.size(); }

    size_t currentPageIndex() const { return m_currentPage; }

    // 当前页的配置页码；空表返回 0。
    int32_t currentPageNumber() const
    {
        if (m_pages.empty())
            return 0;
        return m_pages[m_currentPage].pageNumber;
    }

    // 当前页的栏位列表；空表返回空列表。
    const std::vector<HotbarSlotEntry>& currentEntries() const
    {
        static const std::vector<HotbarSlotEntry> kEmpty;
        if (m_pages.empty())
            return kEmpty;
        return m_pages[m_currentPage].entries;
    }

    // 查询指定装配栏键当前是否处于按住状态。
    bool isHeld(mugen::sim::InputKey key) const
    {
        return (m_heldKeys & key) != mugen::sim::InputKey::None;
    }

    // 更新指定装配栏键的按住状态；状态发生变化时返回 true。
    bool setHeld(mugen::sim::InputKey key, bool down)
    {
        if (key == mugen::sim::InputKey::None)
            return false;
        const bool wasHeld = isHeld(key);
        if (down == wasHeld)
            return false;
        if (down)
            m_heldKeys = m_heldKeys | key;
        else
            m_heldKeys = m_heldKeys & ~key;
        return true;
    }

    // 切换到下一页；返回切页前仍按住、需要发送松开的逻辑键列表。
    std::vector<mugen::sim::InputKey> switchToNextPage()
    {
        if (m_pages.size() <= 1)
            return {};
        std::vector<mugen::sim::InputKey> toRelease = releaseAllHeld();
        m_currentPage                               = (m_currentPage + 1) % m_pages.size();
        return toRelease;
    }

    // 释放所有仍按住的装配栏键，返回需要发送松开的逻辑键列表。
    std::vector<mugen::sim::InputKey> releaseAllHeld()
    {
        std::vector<mugen::sim::InputKey> toRelease;
        for (size_t i = 0; i < mugen::sim::kHotbarKeyCount; ++i)
        {
            const auto key = mugen::sim::hotbarKey(i);
            if (isHeld(key))
                toRelease.push_back(key);
        }
        m_heldKeys = mugen::sim::InputKey::None;
        return toRelease;
    }

private:
    HotbarPage* findPage(int32_t pageNumber)
    {
        for (auto& page : m_pages)
            if (page.pageNumber == pageNumber)
                return &page;
        return nullptr;
    }

    std::vector<HotbarPage> m_pages;
    size_t m_currentPage              = 0;
    mugen::sim::InputKey m_heldKeys   = mugen::sim::InputKey::None;
};

}  // namespace gameui
