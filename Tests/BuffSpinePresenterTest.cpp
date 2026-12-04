#include "doctest/doctest.h"

#include "mugen/conf/ReflectedConfig.h"
#include "mugen/render/battle/BuffSpinePresenter.h"

#ifdef RUNTIME_IN_AXMOL

#    include "axmol.h"

#    include <string>

namespace
{

bool ensureGraphics()
{
    auto* director = ax::Director::getInstance();
    if (director->getRenderView())
        return true;

    auto* view = ax::RenderViewImpl::createWithRect("BuffSpinePresenter", ax::Rect(0, 0, 1136, 640));
    if (!view)
        return false;
    director->setRenderView(view);
    view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    return director->getRenderView() != nullptr;
}

bool ensureConfig()
{
    auto& config = mugen::conf::Config::instance();
    return config.loaded() || config.load("/mugen/config/config.bin");
}

mugen::sim::PresentationEvent buffEvent(uint32_t entity, uint64_t serial, int32_t stage)
{
    mugen::sim::PresentationEvent event;
    event.entity = mugen::Entity{entity};
    event.payload = mugen::sim::BuffSpine{serial, 7124, stage, 58};
    return event;
}

}  // namespace

TEST_SUITE("BuffSpinePresenter")
{
    TEST_CASE("keeps serial instances independent and follows authored animation stages")
    {
        REQUIRE(ensureGraphics());
        REQUIRE(ensureConfig());
        ax::AutoreleasePool pool;

        auto* root = ax::Node::create();
        REQUIRE(root);
        root->retain();
        auto* front = ax::Node::create();
        auto* back = ax::Node::create();
        REQUIRE(front);
        REQUIRE(back);
        root->addChild(back);
        root->addChild(front);

        mugen::BuffSpinePresenter presenter;
        auto first = buffEvent(0x10001, 11, 1);
        presenter.consume(first, 101, front, back);
        REQUIRE_EQ(front->getChildrenCount(), 1U);
        auto* firstNode = dynamic_cast<mugen::MgSkeletonAnimation*>(front->getChildren().at(0));
        REQUIRE(firstNode);
        REQUIRE(static_cast<bool>(firstNode->findAnimation("appear")));
        CHECK_EQ(std::string(firstNode->getCurrent().animationName()), "appear");

        const float appearDuration = firstNode->findAnimation("appear").duration();
        presenter.present(appearDuration + 0.02f);
        CHECK_EQ(std::string(firstNode->getCurrent().animationName()), "continue");

        presenter.consume(first, 101, front, back);
        CHECK_EQ(front->getChildrenCount(), 1U);
        auto second = buffEvent(0x10001, 12, 1);
        presenter.consume(second, 101, front, back);
        REQUIRE_EQ(front->getChildrenCount(), 2U);

        auto removed = buffEvent(0x10001, 12, 3);
        presenter.consume(removed, 101, front, back);
        CHECK_EQ(std::string(dynamic_cast<mugen::MgSkeletonAnimation*>(front->getChildren().at(1))
                                 ->getCurrent().animationName()),
                 "disappear");
        auto immediateRemoval = buffEvent(0x10001, 12, 0);
        presenter.consume(immediateRemoval, 101, front, back);
        CHECK_EQ(front->getChildrenCount(), 1U);

        mugen::sim::PresentationEvent despawn;
        despawn.entity = first.entity;
        despawn.payload = mugen::sim::EntityDespawned{};
        presenter.consume(despawn, 101, front, back);
        CHECK_EQ(front->getChildrenCount(), 0U);

        auto missingConfig = buffEvent(0x10002, 13, 1);
        std::get<mugen::sim::BuffSpine>(missingConfig.payload).buffId = -1;
        presenter.consume(missingConfig, 101, front, back);
        CHECK_EQ(front->getChildrenCount(), 0U);
        auto missingSpine = buffEvent(0x10002, 14, 1);
        std::get<mugen::sim::BuffSpine>(missingSpine.payload).spineId = -1;
        presenter.consume(missingSpine, 101, front, back);
        CHECK_EQ(front->getChildrenCount(), 0U);

        auto beforeClear = buffEvent(0x10003, 15, 1);
        presenter.consume(beforeClear, 101, front, back);
        REQUIRE_EQ(front->getChildrenCount(), 1U);
        presenter.clear();
        CHECK_EQ(front->getChildrenCount(), 0U);
        root->release();
    }
}

#endif
