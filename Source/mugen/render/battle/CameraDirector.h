#pragma once

#include "mugen/core/StdC.h"
#include "mugen/sim/World.h"
#include "mugen/sim/present/PresentationEvent.h"
#include "mugen/sim/view/WorldView.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/render/battle/MapPresenter.h"

NS_MG_BEGIN

class CameraDirector
{
public:
    explicit CameraDirector(MapPresenter& map) : m_map(map) {}

    void follow(sim::World& world, Entity entity);
    // 入口变化时先清震屏与旧焦点，再按当前视口和地图边界立即对准新位置。
    void resetForMap(sim::World& world, Entity entity);
    // 显式预加载时清除旧镜头的跟随身份与震屏。
    void clear();
    void consume(const sim::PresentationEvent& event);
    void update(float delta);

private:
    MapPresenter& m_map;
    // 用于识别跟随目标切换，而不是位置变化。
    Entity m_followEntity;
    // 首次跟随前没有已缓存目标。
    bool m_hasFollowEntity = false;
};

NS_MG_END

#endif
