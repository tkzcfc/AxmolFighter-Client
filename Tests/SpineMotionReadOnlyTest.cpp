#include "doctest/doctest.h"
#include "axmol.h"
#include "mugen/avatar/MotionPlayer.h"
#include "mugen/avatar/data/AvatarAssetCache.h"
#include "../TestsHeadless/support/ScopedAvatarAssetOverride.h"
#include "mugen/avatar/render/SpineBody.h"
#include "mugen/render/spine/SpineSkeletonCache.h"
#include "mugen/render/spine/InnerSpine34Animation.h"
#include "spine_3_4/Animation.h"

#include <cstring>
#include <memory>
#include <optional>

using namespace mugen;

#if _DEBUG && MG_SPINE_USE_3_4
namespace
{
constexpr const char* kPath = "/audit/spine-read-only.motion";

// 与播放重启测试使用同一真实骨架及 Metal 初始化方式；不修改该测试文件或磁盘素材。
bool ensureGraphics()
{
    auto* director = ax::Director::getInstance();
    if (director->getRenderView())
        return true;
    auto* view = ax::RenderViewImpl::createWithRect("SpineMotionReadOnly", ax::Rect(0, 0, 1136, 640));
    if (!view)
        return false;
    director->setRenderView(view);
    view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    return director->getRenderView() != nullptr;
}

AvatarDesc desc()
{
    AvatarDesc result;
    result.skeleton = "/mugen/spine/effect/tx_lilimu_pugong.skel";
    result.atlases = {"/mugen/spine/effect/tx_lilimu_pugong.atlas"};
    result.scale = 1.2f;
    return result;
}

// 临时把真实原生动画设为静态，析构恢复；所有 renderer 均在恢复前销毁。
class StaticAnimation
{
public:
    StaticAnimation()
    {
        auto d = desc();
        m_data = SpineSkeletonCache::getInstance()->getOrCreate(d.skeleton, d.atlases, d.scale);
        REQUIRE(m_data);
        REQUIRE(m_data->runtime() == MgSpineRuntime::Spine34);
        m_animation = spSkeletonData_findAnimation(static_cast<spSkeletonData*>(m_data->nativeSkeletonData()), "0");
        REQUIRE(m_animation);
        m_duration = m_animation->duration;
        m_animation->duration = 0.0f;
    }
    ~StaticAnimation() { m_animation->duration = m_duration; }
private:
    MgSkeletonDataPtr m_data;
    spAnimation* m_animation = nullptr;
    float m_duration = 0;
};

// 比较对象及片段的原始表示；额外保留时间轴数据的显式事实。
std::vector<unsigned char> rawMotion(const Motion& motion)
{
    std::vector<unsigned char> bytes(sizeof(Motion) + motion.clips.size() * sizeof(MotionClip));
    std::memcpy(bytes.data(), &motion, sizeof(Motion));
    std::memcpy(bytes.data() + sizeof(Motion), motion.clips.data(), motion.clips.size() * sizeof(MotionClip));
    return bytes;
}

// 独立存活的 timeline 绑定后发布到真实缓存，退出时移除临时动作。
class MotionFixture
{
public:
    explicit MotionFixture(bool events)
    {
        m_timeline.duration = 33;
        CombatTrack track;
        CombatKey key;
        key.hasBox = true;
        track.keys.push_back(key);
        m_timeline.tracks.push_back(track);
        if (events)
            m_timeline.events.push_back({12, "marker", "unchanged"});
        MotionMap map;
        map.defs.push_back({"audit", {{"terminal", MotionEntryType::kSpine, "0", "/audit.box"}}});
        REQUIRE(map.bindTimelines([this](const std::string&) { return &m_timeline; }));
        m_override.emplace(*AvatarAssetCache::getInstance(), kPath, std::move(map));
    }
    const Motion& motion() const { return *AvatarAssetCache::getInstance()->getMotionMap(kPath)->findMotion("audit"); }
private:
    CombatTimeline m_timeline;
    // 先恢复缓存，再销毁被临时动作借用的时间轴。
    std::optional<test::ScopedAvatarAssetOverride> m_override;
};

// 每次都新建逻辑播放器，检查完成边界、框及有序事件事实。
void checkLogic(const Motion& motion, bool events)
{
    int local = -1;
    motion.clipAt(33, &local);
    CHECK(local == 33);
    CHECK(motion.clips[0].durationMs == 33);
    CHECK(motion.durationMs() == 33);
    MotionPlayer player;
    REQUIRE(player.bind(kPath));
    REQUIRE(player.play("audit", "", false));
    std::vector<const CombatEvent*> emitted;
    player.step(32, &emitted);
    CHECK_FALSE(player.isFinished());
    REQUIRE(emitted.size() == (events ? 1U : 0U));
    if (events)
    {
        CHECK(emitted[0]->timeMs == 12);
        CHECK(emitted[0]->type == "marker");
        CHECK(emitted[0]->value == "unchanged");
    }
    player.step(1, &emitted);
    CHECK(player.isFinished());
    CHECK(emitted.empty());
    std::vector<const DamageBox*> attack, damage;
    player.boxesAt(attack, damage);
    CHECK(attack.empty());
    CHECK(damage.size() == 1);
}

void exercise(bool events)
{
    REQUIRE(ensureGraphics());
    StaticAnimation staticAnimation;
    MotionFixture fixture(events);
    const Motion& motion = fixture.motion();
    const auto before = rawMotion(motion);
    checkLogic(motion, events);
    ax::AutoreleasePool pool;
    auto* parent = ax::Node::create();
    for (int renderer = 0; renderer < 2; ++renderer)
    {
        SpineBody body(parent, desc(), AvatarLoadMode::kSyncShared);
        body.load([] {});
        REQUIRE(body.isReady());
        REQUIRE(body.node()->findAnimation("0").duration() == 0.0f);
        for (int repeat = 0; repeat < 3; ++repeat)
        {
            CHECK(body.validateMotion(motion) == 1);
            for (int sample : {0, 10, 32, 33, 66})
            {
                body.applyClip(0, motion.clips[0], sample);
                auto* inner = static_cast<InnerSpine34Animation*>(body.node()->getChildren().at(0));
                auto* track = spAnimationState_getCurrent(inner->getState(), 0);
                REQUIRE(track);
                CHECK(track->time == doctest::Approx(0.0f));
                CHECK(rawMotion(motion) == before);
                checkLogic(motion, events);
            }
        }
    }
    CHECK(rawMotion(motion) == before);
}
}

TEST_SUITE("SpineMotionReadOnly")
{
    TEST_CASE("Spine validation leaves shared motion sampling events and completion unchanged")
    {
        exercise(false); // 旧对齐可接受：末片段、无事件、只有零时刻关键帧。
        exercise(true);  // 事件控制：不声称旧代码能接受该对齐或丢事件。
    }
    TEST_CASE("Zero duration spine sampling adapts without changing stored clip duration") { exercise(false); }
    TEST_CASE("Spine mismatch reporting is independent for each renderer") { exercise(false); }
}
#else
TEST_CASE("SpineMotionReadOnly requires Debug and Spine34" * doctest::skip())
{
    FAIL("Run the targeted SpineMotionReadOnly suite with _DEBUG and MG_SPINE_USE_3_4 enabled");
}
#endif
