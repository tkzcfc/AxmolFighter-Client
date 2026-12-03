#include "doctest/doctest.h"

#include "mugen/render/spine/InnerSpine34Animation.h"
#include "mugen/render/spine/MgSkeletonAnimation.h"
#include "mugen/render/spine/MgSpineBackend.h"

#if MG_SPINE_USE_3_4

#    include "axmol.h"
#    include "spine_3_4/BoundingBoxAttachment.h"
#    include "spine_3_4/extension.h"

#    include <memory>
#    include <type_traits>

using namespace mugen;

namespace
{

static_assert(!std::is_default_constructible_v<InnerSpine34Animation>);

// 使用真实 attachment 的析构回调观察数据释放，不替换运行时分配器或节点析构。
struct DisposalObserver
{
    spAttachmentLoader loader{};
    int attachmentDisposals = 0;
};

// 数据含一根骨骼、一个插槽和一个真实 attachment，不依赖磁盘资源或贴图。
class SkeletonDataFixture
{
public:
    SkeletonDataFixture() : m_data(spSkeletonData_create(), spSkeletonData_dispose)
    {
        _spAttachmentLoader_init(&m_observer.loader, nullptr, nullptr, nullptr,
                                 [](spAttachmentLoader* loader, spAttachment*) {
            ++reinterpret_cast<DisposalObserver*>(loader)->attachmentDisposals;
        });

        m_data->bonesCount  = 1;
        m_data->bones       = MALLOC(spBoneData*, 1);
        m_data->bones[0]    = spBoneData_create(0, "root", nullptr);
        m_data->slotsCount  = 1;
        m_data->slots       = MALLOC(spSlotData*, 1);
        m_data->slots[0]    = spSlotData_create(0, "slot", m_data->bones[0]);
        m_data->skinsCount  = 1;
        m_data->skins       = MALLOC(spSkin*, 1);
        m_data->skins[0]    = spSkin_create("default");
        m_data->defaultSkin = m_data->skins[0];

        auto* attachment = spBoundingBoxAttachment_create("lifetime");
        attachment->super.super.attachmentLoader = &m_observer.loader;
        spSkin_addAttachment(m_data->defaultSkin, 0, "lifetime", &attachment->super.super);
    }

    ~SkeletonDataFixture()
    {
        m_data.reset();
        _spAttachmentLoader_deinit(&m_observer.loader);
    }

    spSkeletonData* native() const { return m_data.get(); }
    int attachmentDisposals() const { return m_observer.attachmentDisposals; }
    void disposeData() { m_data.reset(); }

    // 移交给正式数据容器；observer 的生命周期仍覆盖所有测试内节点。
    MgSkeletonDataPtr takeOwnedData()
    {
        auto data = std::make_shared<MgSkeletonData>();
        data->bindNative(MgSpineRuntime::Spine34, m_data.release(), nullptr, nullptr);
        return data;
    }

private:
    // 回调只记录 attachment 的实际释放次数。
    DisposalObserver m_observer;
    // 尚未移交给 MgSkeletonData 的原生数据。
    std::unique_ptr<spSkeletonData, decltype(&spSkeletonData_dispose)> m_data;
};

// initialize 会创建正式 ProgramState，控制台测试入口也需真实 RenderView。
bool ensureGraphics()
{
    auto* director = ax::Director::getInstance();
    if (director->getRenderView())
        return true;

    auto* renderView = ax::RenderViewImpl::createWithRect("Spine34Lifecycle", ax::Rect(0, 0, 1136, 640));
    if (!renderView)
        return false;
    director->setRenderView(renderView);
    renderView->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    return director->getRenderView() != nullptr;
}

// 新建且尚未 autorelease 的节点通过引用计数释放。
void releaseNode(ax::Node* node)
{
    node->release();
}

using InnerOwner = std::unique_ptr<InnerSpine34Animation, decltype(&releaseNode)>;

}  // namespace

TEST_SUITE("Spine34Lifecycle")
{
    TEST_CASE("constructed inner releases before initialize and borrows data")
    {
        SkeletonDataFixture fixture;
        InnerOwner node(new InnerSpine34Animation(fixture.native()), releaseNode);
        REQUIRE(node->getSkeleton());
        CHECK(node->getSkeleton()->data == fixture.native());
        CHECK(node->getState() == nullptr);
        CHECK(node->isOpacityModifyRGB());
        CHECK_FALSE(ax::PoolManager::getInstance()->isObjectInPools(node.get()));

        node.reset();
        CHECK_EQ(fixture.attachmentDisposals(), 0);
        REQUIRE(spSkeletonData_findBone(fixture.native(), "root"));
        fixture.disposeData();
        CHECK_EQ(fixture.attachmentDisposals(), 1);
    }

    TEST_CASE("initialized inner releases and leaves external data reusable")
    {
        REQUIRE(ensureGraphics());
        SkeletonDataFixture fixture;
        for (int attempt = 0; attempt < 2; ++attempt)
        {
            InnerOwner node(new InnerSpine34Animation(fixture.native()), releaseNode);
            auto* skeleton = node->getSkeleton();
            node->initialize();
            CHECK(node->getSkeleton() == skeleton);
            REQUIRE(node->getState());
            CHECK(node->getState()->data->skeletonData == fixture.native());
            node->update(0.0f);
            node.reset();
            CHECK_EQ(fixture.attachmentDisposals(), 0);
        }
        fixture.disposeData();
        CHECK_EQ(fixture.attachmentDisposals(), 1);
    }

    TEST_CASE("backend factory initializes and autoreleases its inner")
    {
        REQUIRE(ensureGraphics());
        SkeletonDataFixture fixture;
        auto data = fixture.takeOwnedData();
        ax::AutoreleasePool pool;
        auto* node = MgSpineBackend::spine34().createInner(data.get());
        REQUIRE(node);
        CHECK(pool.contains(node));
        CHECK_EQ(node->getReferenceCount(), 1U);
        auto* inner = static_cast<InnerSpine34Animation*>(node);
        REQUIRE(inner->getState());
        CHECK(inner->getSkeleton()->data == data->nativeSkeletonData());

        pool.clear();
        CHECK_EQ(fixture.attachmentDisposals(), 0);
        data.reset();
        CHECK_EQ(fixture.attachmentDisposals(), 1);
    }

    TEST_CASE("wrapper factory rejects null data")
    {
        CHECK(MgSkeletonAnimation::createWithData(nullptr) == nullptr);
    }

    TEST_CASE("wrapper owns data across pool drain and releases children first")
    {
        REQUIRE(ensureGraphics());
        SkeletonDataFixture fixture;
        auto data = fixture.takeOwnedData();
        std::weak_ptr<MgSkeletonData> weakData = data;
        ax::AutoreleasePool pool;
        auto* node = MgSkeletonAnimation::createWithData(data);
        REQUIRE(node);
        ax::RefPtr<MgSkeletonAnimation> owner(node);
        REQUIRE(node->isValid());
        REQUIRE_EQ(node->getChildrenCount(), 1U);
        auto* inner = node->getChildren().at(0);
        CHECK_EQ(inner->getReferenceCount(), 1U);
        CHECK_FALSE(ax::PoolManager::getInstance()->isObjectInPools(inner));
        CHECK(pool.contains(node));

        data.reset();
        pool.clear();
        CHECK_FALSE(weakData.expired());
        CHECK_EQ(fixture.attachmentDisposals(), 0);
        node->update(0.0f);

        owner = nullptr;
        CHECK(weakData.expired());
        CHECK_EQ(fixture.attachmentDisposals(), 1);
        pool.clear();
        CHECK_EQ(fixture.attachmentDisposals(), 1);
    }

    TEST_CASE("autoreleased wrapper disposes its sole data ownership once")
    {
        REQUIRE(ensureGraphics());
        SkeletonDataFixture fixture;
        auto data = fixture.takeOwnedData();
        std::weak_ptr<MgSkeletonData> weakData = data;
        ax::AutoreleasePool pool;
        REQUIRE(MgSkeletonAnimation::createWithData(std::move(data)));
        CHECK_FALSE(weakData.expired());
        CHECK_EQ(fixture.attachmentDisposals(), 0);
        pool.clear();
        CHECK(weakData.expired());
        CHECK_EQ(fixture.attachmentDisposals(), 1);
    }
}

#endif
