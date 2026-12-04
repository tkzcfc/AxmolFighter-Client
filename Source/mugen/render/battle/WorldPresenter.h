#pragma once

#include "mugen/core/StdC.h"
#include "mugen/sim/World.h"
#include "mugen/sim/present/PresentationEvent.h"
#include "mugen/sim/view/WorldView.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/render/battle/AvatarPresenter.h"
#    include "mugen/render/battle/CameraDirector.h"
#    include "mugen/render/battle/DebugDraw.h"
#    include "mugen/render/battle/DisplaySpinePresenter.h"
#    include "mugen/render/battle/HurtNumber.h"
#    include "mugen/render/battle/MapPresenter.h"
#    include "mugen/render/battle/RoleBubble.h"
#    include "mugen/render/battle/SoundPlayer.h"
#    include "mugen/render/battle/TownPresentation.h"

#    include <string>
#    include <vector>

NS_MG_BEGIN

class WorldPresenter
{
public:
    explicit WorldPresenter(ax::Node& root);
    ~WorldPresenter();

    void loadMap(const std::string& mapKey);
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
    void setFollowEntity(Entity entity);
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
    // Find local player Role (!isAi + playerSlot) and apply session fashion/weapon.
    bool refreshLocalPlayerAppearance(sim::World& world);

private:
    // 逐条消费表现事件；dedupeBySeq 为真时按全局单调 seq 去重（离线路径）。
    void consumeEvents(const std::vector<sim::PresentationEvent>& events, sim::World& world, bool dedupeBySeq);

    // 随镜头平移/缩放的世界容器，必须先于其余成员构造
    ax::Node& m_world;
    // 屏幕演出根节点，与世界容器同级，不受镜头变换影响。
    ax::Node& m_displaySpineRoot;
    // 飘字与调试框的顶层，挂在 m_world 下且 z 序高于地图
    ax::Node& m_overlay;
    DisplaySpinePresenter m_displaySpines;
    AvatarPresenter m_avatars;
    MapPresenter m_map;
    CameraDirector m_camera;
    SoundPlayer m_sound;
    HurtNumber m_hurtNumbers;
    RoleBubble m_roleBubbles;
    DebugDraw m_debugDraw;
    Entity m_followEntity{};
    uint64_t m_lastEventSequence = 0;
    // 至少完成一轮地图、角色与相机呈现。
    bool m_presented = false;
};

NS_MG_END

#endif
