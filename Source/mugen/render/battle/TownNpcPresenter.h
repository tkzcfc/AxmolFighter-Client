#pragma once

#include "mugen/core/StdC.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/conf/tables/EntityTables.h"

#    include <optional>

namespace mugen::conf
{
class Config;
struct TownConfig;
}  // namespace mugen::conf

namespace mugen::sim
{
struct VisualEntityView;
}  // namespace mugen::sim

NS_MG_BEGIN

class AvatarPresenter;
class MgSkeletonAnimation;

// 显示批次与地图放置槽共同确定身份；弱令牌不延长显示节点寿命。
struct TownNpcHandle
{
    std::weak_ptr<const void> occurrence;  // 每次装配独立创建，清理后失效。
    int32_t placementSlot = 0;             // 作者放置槽，不是 NPC 配置 id。

    // 过期句柄也保留原批次身份，便于调用方比较选择。
    bool operator==(const TownNpcHandle& other) const
    {
        return placementSlot == other.placementSlot && !occurrence.owner_before(other.occurrence) &&
               !other.occurrence.owner_before(occurrence);
    }
};

// 只读显示目标的值拷贝；接近坐标保留原始地面位置，不随身体或标题偏移。
struct TownNpcTarget
{
    TownNpcHandle handle;     // 可向原 Presenter 重新查询的槽位身份。
    int32_t npcId = 0;        // NPC 配置身份，允许多个槽位使用同一配置。
    int32_t groundX = 0;      // 作者地面横坐标。
    int32_t groundZ = 0;      // 作者地面深度坐标。
    int32_t npcType = 0;      // 作者交互类型；System2 只参与接触入口，不接受点击。
    int32_t radius = 0;       // 作者纵深接触半径，不作为点击几何。
};

// 编译碰撞框投影与独立纵深门槛的只读结果，不引用精灵点击包围盒。
struct TownNpcContact
{
    TownNpcTarget target;          // 与查询对应的当前放置身份。
    bool depthOverlap = false;     // 严格小于双方作者半径之和。
    bool polygonOverlap = false;   // 当前编译受击框在 (x, height + z) 平面相交。
    bool touching = false;         // 两个条件同时满足的接触事实。
};

// 城镇静态人口只拥有显示节点，不占用模拟实体、同步预算或随机数。
class TownNpcPresenter
{
public:
    TownNpcPresenter() = default;
    ~TownNpcPresenter();
    TownNpcPresenter(const TownNpcPresenter&) = delete;
    TownNpcPresenter& operator=(const TownNpcPresenter&) = delete;

    // 地图加载后按打包的槽位和整数坐标装配；重复调用先释放旧人口。
    bool setup(int32_t townId, const conf::Config& config, AvatarPresenter& parents);
    bool setup(const conf::TownConfig& town, const conf::Config& config, AvatarPresenter& parents);
    // 仅推进显示动画和气泡寿命，不访问世界状态。
    void present(float renderDelta);
    // 必须早于共享 tier、地图与资源加载器的释放。
    void clear();
    // Axmol 世界触点只命中非 System2 的可见主身体；重叠按实际 tier、深度降序，再按槽位升序。
    std::optional<TownNpcTarget> pick(const ax::Vec2& worldPoint) const;
    // 查询只校验批次和槽位，不推进动画、不访问模拟，也不要求身体当前可见。
    std::optional<TownNpcTarget> query(const TownNpcHandle& handle) const;
    // 包含所有放置类型，按槽位升序返回独立值拷贝，供接触入口记录各自的进入沿。
    std::vector<TownNpcTarget> targets() const;
    // 缺少编译碰撞姿态或输入无效时返回空，不以精灵矩形或半径圆代替碰撞框。
    std::optional<TownNpcContact> queryContact(const TownNpcHandle& handle, const sim::VisualEntityView& hero) const;
    // 最多一个主身体保持 1.2 亮度；空句柄或无效选择恢复全部主身体为 1.0。
    bool setPressed(std::optional<TownNpcHandle> handle);
    // 颜色片段统一为白色，保留正文空白，并将作者换行符转为真实换行。
    static std::string normalizeSpeechText(std::string_view text);

private:
    // 一个地图槽位的身体、附加层、标题和非交互聊天。
    struct Display
    {
        TownNpcTarget target;                         // 独立于配置 id 的放置身份和原始接近坐标。
        conf::NpcConfig config;                       // 独立保存只读外观和动画参数。
        std::string colliderDirectory;                // 正式编译框目录，不在查询中解析原始资源。
        float colliderScale = 0.0f;                   // 编译框使用的作者骨架缩放，零表示不可查询。
        float poseTimeSeconds = 0.0f;                 // 仅镜像本次身体轨道时间，不驱动待机完成时钟。
        MgSkeletonAnimation* body = nullptr;          // 提供作者动画时长的主身体。
        MgSkeletonAnimation* extra = nullptr;         // 使用自身 tier 的附加身体。
        MgSkeletonAnimation* shadow = nullptr;        // 普通阴影层中的脚底效果。
        ax::Node* title = nullptr;                    // 未乘骨架资源缩放的头顶锚点。
        ax::Label* name = nullptr;                    // 保留原始空白的名字。
        ax::Label* speech = nullptr;                  // 无输入事件的环境聊天。
        std::vector<std::string> lines;               // 已解析的有效环境聊天。
        size_t nextLine = 0;                          // 每个显示实例独立轮播。
        int32_t standCompletions = 0;                 // 本轮基础待机的完成次数。
        float animationDuration = 0.0f;               // 作者动画时长，允许静态动画的零时长。
        float animationRemaining = 0.0f;             // 独立于 Spine 回调的本次完成倒计时。
        bool special = false;                         // 当前是否播放一次特殊待机。
        float speechRemaining = 0.0f;                 // 触发时重新计满三秒。
    };

    // 从独立文本导出物加载两个不同的键空间。
    void loadText();
    // 切换同名动画并重置作者时钟；零时间求姿态不产生逻辑完成。
    static bool play(Display& display, const std::string& animation, bool loop);
    // 在特殊待机开始时显示下一条有效环境聊天。
    static void showSpeech(Display& display);
    // 装配已通过边界校验的单个槽位。
    bool createDisplay(const conf::NpcConfig& npc, int32_t slot, int32_t x, int32_t z, AvatarPresenter& parents);

    std::shared_ptr<const void> m_occurrence;          // 批次身份仅由本实例拥有，不保留任何显示节点。
    std::vector<std::unique_ptr<Display>> m_displays;   // 按地图槽位顺序保存各自独立的显示时钟。
    std::map<int32_t, std::string> m_names;             // NPC id 到显示名，独立于文本内容 id。
    std::map<int32_t, std::string> m_speech;            // text_content id 到环境正文。
};

NS_MG_END

#endif
