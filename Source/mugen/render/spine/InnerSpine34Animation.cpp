#include "mugen/render/spine/InnerSpine34Animation.h"

#ifdef RUNTIME_IN_AXMOL
#    if MG_SPINE_USE_3_4

NS_MG_BEGIN

InnerSpine34Animation::InnerSpine34Animation(spSkeletonData* data)
{
    // 基类默认构造未设置这些状态；initialize 抛出前必须已能安全析构。
    _ownsSkeletonData   = false;
    _worldVertices      = nullptr;
    _blendFunc          = ax::BlendFunc::ALPHA_PREMULTIPLIED;
    _premultipliedAlpha = true;
    setSkeletonData(data, false);
}

void InnerSpine34Animation::onEnter()
{
    ax::Node::onEnter();
}

void InnerSpine34Animation::onExit()
{
    ax::Node::onExit();
}

NS_MG_END

#    endif
#endif
