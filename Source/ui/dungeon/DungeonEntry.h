#pragma once

#include "mugen/conf/ReflectedConfig.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gameui
{
// 功能门类别码解码出的副本入口类别；解码只有 dungeonCategoryFromFunctionCode 一个入口。
enum class DungeonEntryCategory : uint8_t
{
    Stage,      // 主线关卡入口（源功能码 14）。
    Explore,    // 探索目录。
    Challenge,  // 挑战目录。
    Nest,       // 巢穴入口（源功能码 19）。
    Activity,   // 活动目录。
};

// 源功能类别码 → 显式目录类别；未知码拒绝，禁止强转。
std::optional<DungeonEntryCategory> dungeonCategoryFromFunctionCode(int32_t functionCode);

// 条目的正式启动、房间练习或不可用类型。
enum class DungeonEntryKind : uint8_t
{
    Copy,          // 完整主线副本。
    PracticeRoom,  // 静态房间的本地关卡练习，不含专属玩法、进度和奖励。
    Unavailable,   // 缺少专属玩法规则或初始房间。
};

// 统一查询计算的可用状态，页面不重复计算规则。
enum class DungeonEntryStatus : uint8_t
{
    Ready,            // 满足启动条件。
    LevelLocked,      // 角色等级不足。
    Disabled,         // 源功能关闭。
    Unsupported,      // 尚未实现专属玩法。
    MissingResource,  // 关卡或房间链路无效。
};

// 目录条目：入口列表展示与开战复核共用的副本事实。
struct DungeonCopyEntry
{
    // 引用该副本的可见章节 id。
    int32_t chapterId = 0;
    // 副本 id。
    int32_t copyId = 0;
    // 推荐战力；主线取 copy 表，练习没有标量推荐时为 0。
    int32_t recommendFighting = 0;
    // 稳定选择身份，与配置资源 id 分离。
    std::string entryId;
    // 已解析的源名称及明确的练习标记。
    std::string name;
    // 已解析的源分组名称；由目录提供，页面不从资源编号合成标题。
    std::string groupName;
    // 仅供开发诊断的源表字段引用；玩家界面禁止展示，分组使用 groupName。
    std::string source;
    // 目录分类。
    DungeonEntryCategory category = DungeonEntryCategory::Stage;
    // 正式副本、房间练习或不可用类型。
    DungeonEntryKind kind = DungeonEntryKind::Unavailable;
    // 本次查询计算的可用状态。
    DungeonEntryStatus status = DungeonEntryStatus::Unsupported;
    // 源功能 id；0 表示清单没有绑定专属功能。
    int32_t systemId = 0;
    // 开放等级；0 表示源功能关闭，绝不解释为不限等级。
    int32_t openLevel = 0;
    // 显式关卡身份；直接房间练习时为 0。
    int32_t stageId = 0;
    // 经关卡解析或源表直接指定的房间身份。
    int32_t roomId = 0;
    // 不可用原因或本地练习的能力范围说明，可直接展示。
    std::string reason;
};

// 只读 UI 目录；整体校验失败后清空，不进行 IO。
class DungeonEntryStore
{
public:
    // 校验完整 JSON 后发布；失败清空旧数据并提供英文诊断。
    bool load(std::string_view path, std::string_view json, std::string& error);
    bool loaded() const noexcept { return m_loaded; }
    const std::vector<DungeonCopyEntry>& entries() const noexcept { return m_entries; }

private:
    // 完整目录是否通过加载校验。
    bool m_loaded = false;
    // 已校验的只读目录事实，查询状态由统一规则计算。
    std::vector<DungeonCopyEntry> m_entries;
};

// 一个入口类别的目录，包含可启动、等级锁定及不可用条目。
struct DungeonCatalog
{
    // 主线保持章节/mainCopys 顺序，特殊目录保持清单及源表行序。
    std::vector<DungeonCopyEntry> entries;
};

// 冻结的页面合同：entryId 是选择身份，groupName/name 是展示文本，openLevel 是最低等级。
// openLevel==0 表示源关闭；Unavailable 的 reason 是正式玩法不可用原因。
// 练习资格由 kind==PracticeRoom 且 status==Ready 表示，copyId 恒为 0。
// 唯一目录查询入口：纯查询、无副作用，不读 chapter.copys。
DungeonCatalog resolveDungeonCatalog(const mugen::conf::Config& config,
                                     const DungeonEntryStore& store,
                                     DungeonEntryCategory category,
                                     int32_t playerLevel);

// 唯一开战复核入口：身份、等级、关闭状态或资源链路不满足时返回空。
std::optional<DungeonCopyEntry> findRunnableEntry(const mugen::conf::Config& config,
                                                  const DungeonEntryStore& store,
                                                  DungeonEntryCategory category,
                                                  std::string_view entryId,
                                                  int32_t playerLevel);
}  // namespace gameui
