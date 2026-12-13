#pragma once

#include "mugen/core/StdC.h"
#include "mugen/sim/World.h"
#include "mugen/sim/present/PresentationEvent.h"
#include "mugen/sim/view/WorldView.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/render/battle/AvatarPresenter.h"
#    include "mugen/render/battle/BossWarningPresenter.h"
#    include "mugen/render/battle/CameraDirector.h"
#    include "mugen/render/battle/DebugDraw.h"
#    include "mugen/render/battle/DisplaySpinePresenter.h"
#    include "mugen/render/battle/HurtNumber.h"
#    include "mugen/render/battle/InkScreenPresenter.h"
#    include "mugen/render/battle/MapPresenter.h"
#    include "mugen/render/battle/OverheadHpPresenter.h"
#    include "mugen/render/battle/RoleBubble.h"
#    include "mugen/render/battle/SoundPlayer.h"
#    include "mugen/render/battle/TownPresentation.h"
#    include "mugen/render/battle/TownNpcPresenter.h"

#    include <cstdint>
#    include <string>
#    include <optional>
#    include <vector>

NS_MG_BEGIN

class WorldPresenter
{
public:
    explicit WorldPresenter(ax::Node& root);
    ~WorldPresenter();

    void loadMap(const std::string& mapKey);
    // 地图加载成功后装配独立于同步人口预算的静态 NPC。
    bool setupTownNpcs(int32_t townId);
    // 换图或屏幕失败清理时先于共享层拆除 NPC。
    void clearTownNpcs();
    // Axmol 世界触点拾取渲染人口；不消费 UI 事件，也不写入世界状态。
    std::optional<TownNpcTarget> pickTownNpc(const ax::Vec2& worldPoint) const;
    // 接近期间重查原批次和槽位；换图、清理或重复装配使旧句柄失效。
    std::optional<TownNpcTarget> queryTownNpc(const TownNpcHandle& handle) const;
    // 包含 System2 的全部放置事实，供调用方维护各自的接触进入沿。
    std::vector<TownNpcTarget> townNpcTargets() const;
    // 使用编译受击框和严格纵深半径门槛查询接触，不修改世界或显示时钟。
    std::optional<TownNpcContact> queryTownNpcContact(const TownNpcHandle& handle, const sim::VisualEntityView& hero) const;
    // 仅一个主身体显示按下亮度；空句柄恢复亮度，失效句柄也会清除旧按下外观。
    bool setTownNpcPressed(std::optional<TownNpcHandle> handle);
    // 以当前地图 entity 层的实际逆变换将世界触点转为地图平面 (x, z)。
    std::optional<ax::Vec2> worldToMapPoint(const ax::Vec2& worldPoint) const;
    // 地图和装配确定后预建战斗特效节点。
    void prewarmEffects(const sim::WorldSetup& setup);
    void present(sim::World& world, float interpolationAlpha, float renderDelta);
    // 首轮呈现结束且地图、主角与普通 Role 均可显示，城镇远端按预算异步浮现。
    bool presentationReady() const;
    // 消费回滚会话去重后的表现事件列表（联机路径），不做 seq 单调去重。
    void presentEvents(const std::vector<sim::PresentationEvent>& events,
                       sim::World& world,
                       float interpolationAlpha,
                       float renderDelta);
    // 文本呈现代次只属于渲染；接收方据此清除上一入口的活动文本。
    std::uint64_t textEpoch() const noexcept { return m_textEpoch; }
    // 转交已接受的文本事件，未接收期间保留顺序；转交后队列为空。
    std::vector<sim::PresentationEvent> takeTextBatch();
    // 换入口、重同步或退出时清除待交付文本，并通知接收方丢弃旧文本。
    void resetTextPresentation();
    // 网络成功重同步时清除传送门拒绝的渲染覆盖。
    void resetPortalDeniedPresentation();
    void setFollowEntity(Entity entity);
    // 观察者只转交 Avatar 的既有投影，镜头、Ink 与跟随装备仍使用原跟随句柄。
    void setViewerContext(sim::view::ViewerContext viewer);
    // 回滚纠正：见 AvatarPresenter::applyCorrection。联机模式在每次回滚后对位置被改写的角色调用。
    void applyCorrection(Entity entity, const VisualPos& shift) { m_avatars.applyCorrection(entity, shift); }
    void setPet(int32_t petId);
    void setEntityPet(Entity entity, int32_t petId);
    void clearEntityPet(Entity entity);
    // 仅显式登记的城镇远端实体受此预算控制。
    void setTownRemotePresentation(Entity entity, TownRemotePresentation presentation);
    // 实体移除时清除城镇预算与休眠身份。
    void clearTownRemotePresentation(Entity entity);
    // 相机变换后可见的世界平面范围；角色投影坐标为 (x, y + z)。
    ax::Rect visibleWorldRect() const;
    // 登记实际生成的城镇传送门与当前交互对象。
    void setTownHotspots(const std::vector<Entity>& entities);
    void setTownImportantEntity(Entity entity);
    void addMapNode(ax::Node& node) { m_map.addNode(node); }
    DebugDraw& debugDraw() { return m_debugDraw; }

    // Update an existing Avatar's fashion (kAsyncExclusive only).
    bool setEntityAppearance(Entity entity, const FashionAppearance& appearance);
    // 仅覆盖已知角色身份的后续残影，nullopt 恢复其配置颜色。
    bool setEntityGhostColor(Entity entity, std::optional<ax::Color3B> color);
    // Find local player Role (!isAi + playerSlot) and apply session fashion/weapon.
    bool refreshLocalPlayerAppearance(sim::World& world);

private:
    // 事件来源决定序号游标的所有权，与调用方的战斗模式无关。
    enum class EventPolicy
    {
        LiveWorldSequence,  // 即时读取世界队列，并维护 Presenter 的单调游标。
        DeliveredBatch,     // 调用方交付有序批次，不再按序号去重。
    };
    // 共享同步与呈现顺序；交付事件仅在本次同步调用期间借用，不保存引用。
    void presentBatch(sim::World& world, float interpolationAlpha, float renderDelta, EventPolicy policy,
                      const std::vector<sim::PresentationEvent>& deliveredEvents = {});
    // 两条表现入口先核对完整房间入口身份，空事件批次也不能跳过快照恢复。
    void synchronizeMap(sim::World& world);
    // 先拆 NPC 回调，再清理各拥有者的房间节点，世界叠加层与调试节点保持存活。
    void releaseRoomVisuals(bool preserveContinuousIntent);
    // 仅城镇模式按当前 setup 的明确城镇标识重新装配静态人口。
    void reconcileTownNpcs(const sim::World& world);
    // 逐条消费表现事件；只有世界队列使用 Presenter 的全局单调序号游标。
    void consumeEvents(const std::vector<sim::PresentationEvent>& events, sim::World& world, EventPolicy policy);

    // 随镜头平移/缩放的世界容器，必须先于其余成员构造
    ax::Node& m_world;
    // 屏幕演出根节点，与世界容器同级，不受镜头变换影响。
    ax::Node& m_displaySpineRoot;
    // 飘字与调试框的顶层，挂在 m_world 下且 z 序高于地图
    ax::Node& m_overlay;
    DisplaySpinePresenter m_displaySpines;
    // 与通用演出共享屏幕根，独立拥有墨汁屏的手动时钟和节点生命周期。
    InkScreenPresenter m_inkScreen;
    // 独立的权威进度首领覆盖演出，不消费通用 DisplaySpine 事件。
    BossWarningPresenter m_bossWarning;
    AvatarPresenter m_avatars;
    TownNpcPresenter m_townNpcs;
    MapPresenter m_map;
    // 独立持有 Screen_Battle 包并平衡其同步占用的头顶生命条拥有者，先于地图层销毁。
    OverheadHpPresenter m_overheadHp;
    CameraDirector m_camera;
    SoundPlayer m_sound;
    HurtNumber m_hurtNumbers;
    RoleBubble m_roleBubbles;
    DebugDraw m_debugDraw;
    Entity m_followEntity{};
    uint64_t m_lastEventSequence = 0;
    // 仅保存已通过既有入口过滤的三类文本事件，等待 HUD 接收。
    std::vector<sim::PresentationEvent> m_textBatch;
    // 与模拟、事件序号及地图资源身份独立的文本呈现代次。
    std::uint64_t m_textEpoch = 0;
    // 最近采用的权威入口；地图加载键仍只由 MapPresenter 拥有。
    std::optional<sim::MapPresentationView> m_mapPresentation;
    // 识别同入口内的回退，以便离线路径重新接受有效的较小事件序号。
    std::optional<uint64_t> m_lastWorldFrame;
    // 已成功装配的城镇；初次采用预加载地图时保留其节点和回调进度。
    int32_t m_townNpcTownId = 0;
    // 至少完成一轮地图、角色与相机呈现。
    bool m_presented = false;
};

NS_MG_END

#endif
