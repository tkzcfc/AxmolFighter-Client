#pragma once

#include "ui/core/Screen.h"
#include "ui/battle/BattleBootParams.h"
#include "ui/dungeon/DungeonEntry.h"
#include "ui/dungeon/DungeonText.h"
#include "ui/party/PartyState.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace gameui
{

// 选关页打开参数：入口类别与返城来源都由 TownScreen 在推送时捕获，页面不自行推导。
struct DungeonSelectParams
{
    // 初始入口类别；页面切换类别后，目录查询与开战复核共用当前类别。
    DungeonEntryCategory category = DungeonEntryCategory::Stage;
    // 返城来源：随开战参数携带；缺省表示无来源（调试路径保持默认返城）。
    std::optional<TownReturnSource> returnSource;
};

// 副本选择界面：Screen_Dungeon 包的独立选关页。
// 列表数据只来自 resolveDungeonCatalog，开战复核只走 findRunnableEntry，页面不复算规则。
class DungeonSelectScreen : public Screen
{
public:
    typedef Screen Super;

    explicit DungeonSelectScreen(DungeonSelectParams params);

    std::vector<std::string> getPackages() const override;
    GComponent* onCreateContent() override;
    void onEnter() override;
    void onUpdate(float dt) override;
    void onExit() override;
    void onBack() override;
    bool allowsLoadingBack() const override { return true; }

private:
    // 主线按章节、特殊入口按目录提供的本地化玩法名称聚合。
    struct ChapterGroup
    {
        int32_t chapterId = 0;
        std::string label;
        std::vector<DungeonCopyEntry> copies;
    };

    void bindContent();
    void bindAction(GButton* button, std::function<void()> action);
    // 读取副本文本域字节并交给纯校验 Store；整体拒绝或任一条目缺名都进入不可用状态。
    void loadDungeonText();
    // 目录 → 章节分组，并校验文本完整性。
    void buildGroups();
    // 选中条目；仅查询。
    const DungeonCopyEntry* selectedEntry() const;

    void rebuildChapterList();
    void rebuildCategoryList();
    void refreshCategoryPresentation();
    void selectCategory(DungeonEntryCategory category);
    void rebuildCopyList();
    void selectChapter(size_t groupIndex);
    void selectCopy(const std::string& entryId);
    void refreshDetail();
    void refreshEmptyState();
    bool sameSession() const;
    void refreshPartyActions();
    // 开战提交：复核只走 findRunnableEntry；练习操作同样启动所选本地 PvE 副本。
    void launchSelected(bool practiceRequested);

private:
    DungeonSelectParams m_params;
    PartySessionIdentity m_identity;
    std::optional<std::uint64_t> m_rosterSequence;
    DungeonTextStore m_text;
    DungeonEntryStore m_entries;
    std::vector<ChapterGroup> m_groups;
    // 文本域是否完整可用：整文件拒绝或任一目录条目缺名都为假。
    bool m_textUsable = false;
    bool m_mainlineTextUsable = false;
    size_t m_selectedGroup = 0;
    std::string m_selectedEntryId;
    std::shared_ptr<const void> m_lifetime = std::make_shared<int>(0);

    GComponent* m_container       = nullptr;
    GList* m_categoryList         = nullptr;
    GTextField* m_categoryDescription = nullptr;
    GList* m_chapterList          = nullptr;
    GList* m_copyList             = nullptr;
    GComponent* m_detail          = nullptr;
    GTextField* m_emptyText       = nullptr;
    GTextField* m_chapterNameText = nullptr;
    GTextField* m_copyNameText    = nullptr;
    GTextField* m_recommendText   = nullptr;
    GTextField* m_entryReasonText = nullptr;
    GTextField* m_partyRosterText = nullptr;
    GTextField* m_partyStatusText = nullptr;
    GButton* m_btnStart           = nullptr;
    GButton* m_btnPractice        = nullptr;
};

}  // namespace gameui
