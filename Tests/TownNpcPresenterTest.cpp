#include "doctest/doctest.h"
#include "mugen/sim/town/TownCommands.h"

#include "mugen/render/battle/TownNpcPresenter.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/avatar/data/AvatarAssetCache.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/core/serialize/BinaryArchive.h"
#    include "mugen/render/battle/AvatarPresenter.h"
#    include "mugen/render/battle/WorldPresenter.h"
#    include "mugen/render/spine/MgSkeletonAnimation.h"
#    include "rapidjson/document.h"

#    include <chrono>
#    include <thread>

namespace
{
using namespace mugen;

constexpr float kRenderFrame = 1.0f / 60.0f;

// 控制台入口同样使用真实图形设备和生产配置。
bool ensureResources()
{
    auto* director = ax::Director::getInstance();
    if (!director->getRenderView())
    {
        auto* view = ax::RenderViewImpl::createWithRect("TownNpcPresenter", ax::Rect(0, 0, 1136, 640));
        if (!view)
            return false;
        director->setRenderView(view);
        view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    }
    auto& config = conf::Config::instance();
    return config.loaded() || config.load("/mugen/config/config.bin");
}

// 只查找公开显示树，不访问 Presenter 的私有状态。
ax::Node* findNode(ax::Node& root, const std::string& name)
{
    for (auto* child : root.getChildren())
    {
        if (child->getName() == name)
            return child;
        if (auto* found = findNode(*child, name))
            return found;
    }
    return nullptr;
}

// 仅保存析构次数，不为被测节点延长寿命。
class ReleaseObserver final : public ax::Object
{
public:
    explicit ReleaseObserver(int& destroyed) : m_destroyed(destroyed) {}
    ~ReleaseObserver() override { ++m_destroyed; }

private:
    int& m_destroyed;  // 由用例作用域保证覆盖被观察节点的生命周期。
};

void observeRelease(ax::Node& node, int& destroyed)
{
    auto* observer = new ReleaseObserver(destroyed);
    node.setUserObject(observer);
    observer->release();
}

// 明确在共享地图父层之前清理渲染人口。
class NpcFixture
{
public:
    NpcFixture() { m_avatars.setEntityLayer(m_root); }
    ~NpcFixture()
    {
        m_npcs.clear();
        m_avatars.clear();
    }

    bool setup(int32_t townId) { return m_npcs.setup(townId, conf::Config::instance(), m_avatars); }
    bool setup(const conf::TownConfig& town, const conf::Config& config = conf::Config::instance())
    {
        return m_npcs.setup(town, config, m_avatars);
    }
    MgSkeletonAnimation* body(int32_t slot)
    {
        return dynamic_cast<MgSkeletonAnimation*>(findNode(m_root, fmt::format("town_npc_{}", slot)));
    }
    ax::Node* node(const std::string& name) { return findNode(m_root, name); }
    ax::Node& root() { return m_root; }
    AvatarPresenter& avatars() { return m_avatars; }
    TownNpcPresenter& npcs() { return m_npcs; }

private:
    ax::Node m_root;                // 身体与影子的共同地图父节点。
    AvatarPresenter m_avatars;      // 正式共享 tier 的拥有者。
    TownNpcPresenter m_npcs;        // 不拥有模拟世界。
};

// 从真实城镇配置裁出一个槽位，保留原坐标与槽位身份。
conf::TownConfig singleNpc(int32_t townId, int32_t npcId)
{
    const auto& source = conf::Config::instance().get<conf::TownConfig>(townId);
    const auto found = std::find(source.npcIds.begin(), source.npcIds.end(), npcId);
    REQUIRE(found != source.npcIds.end());
    const size_t index = static_cast<size_t>(found - source.npcIds.begin());
    conf::TownConfig town;
    town.id = source.id;
    town.npcIds = {npcId};
    town.npcSlots = {source.npcSlots[index]};
    town.npcPosX = {source.npcPosX[index]};
    town.npcPosZ = {source.npcPosZ[index]};
    return town;
}

// 构造独立测试归档，不改写进程共享配置或生产文件。
bool withNpcOverride(conf::Config& config, int32_t npcId, const std::function<void(conf::NpcConfig&)>& edit)
{
    conf::ConfigArchive archive;
#    define MG_COPY_NPC_TABLE(kind, Type, Key) archive.kind = conf::Config::instance().table<conf::Type>();
    MG_CONFIG_TABLES(MG_COPY_NPC_TABLE)
#    undef MG_COPY_NPC_TABLE
    const auto found = std::find_if(archive.npc.begin(), archive.npc.end(),
                                     [npcId](const auto& row) { return row.id == npcId; });
    if (found == archive.npc.end())
        return false;
    edit(*found);
    ByteBuffer buffer;
    for (const auto value : conf::kConfigMagic)
        buffer.writeByte(value);
    buffer.writeUint32(conf::kConfigVersion);
    buffer.writeUint64(conf::configSchemaHash());
    BinaryWriter writer(buffer);
    if (!writer.write(archive))
        return false;
    writer.finish();
    return config.loadBytes(std::vector<uint8_t>(buffer.data(), buffer.data() + buffer.len()));
}

// 整圈步长也必须按作者时钟完成；零时长只在真实更新中完成，不给资源补造最短时长。
void finishStandCycle(NpcFixture& fixture, MgSkeletonAnimation& body, int32_t loops)
{
    const auto stand = body.findAnimation("stand");
    REQUIRE(static_cast<bool>(stand));
    const float duration = stand.duration();
    REQUIRE_GE(duration, 0.0f);
    for (int32_t loop = 0; loop < loops; ++loop)
    {
        fixture.npcs().present(0.0f);
        CHECK_EQ(std::string(body.getCurrent().animationName()), "stand");
        fixture.npcs().present(duration > 0.0f ? duration : kRenderFrame);
        if (loop + 1 < loops)
            CHECK_EQ(std::string(body.getCurrent().animationName()), "stand");
    }
}

// 直接核对独立导出物，名字与环境正文不可混用键空间。
rapidjson::Document textCatalog()
{
    const std::string text = ax::FileUtils::getInstance()->getStringFromFile("/UI/npc_text.json");
    REQUIRE_FALSE(text.empty());
    rapidjson::Document document;
    document.Parse(text.data(), text.size());
    REQUIRE_FALSE(document.HasParseError());
    REQUIRE(document.IsObject());
    REQUIRE(document.HasMember("names"));
    REQUIRE(document.HasMember("speech"));
    return document;
}
}  // namespace

TEST_SUITE("TownNpcPresenter")
{
    TEST_CASE("packed towns keep exact slot placements including negative X and rounded coordinates")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        NpcFixture fixture;
        const auto& config = conf::Config::instance();
        const auto& first = config.get<conf::TownConfig>(41);
        CHECK(first.npcIds == std::vector<int32_t>{4, 7, 109});
        CHECK(first.npcPosX == std::vector<int32_t>{524, 1177, -163});
        CHECK(first.npcPosZ == std::vector<int32_t>{236, 220, 148});
        const auto& second = config.get<conf::TownConfig>(42);
        CHECK(second.npcIds == std::vector<int32_t>{337, 330, 15, 17, 327});
        CHECK(second.npcPosX == std::vector<int32_t>{1373, 1906, 4732, 3545, 969});
        CHECK(second.npcPosZ == std::vector<int32_t>{345, 346, 353, 345, 354});
        for (const auto townId : {41, 42})
        {
            const auto& town = config.get<conf::TownConfig>(townId);
            REQUIRE(fixture.setup(townId));
            for (size_t index = 0; index < town.npcIds.size(); ++index)
            {
                const auto& npc = config.get<conf::NpcConfig>(town.npcIds[index]);
                auto* body = fixture.body(town.npcSlots[index]);
                REQUIRE(body);
                CHECK_EQ(body->getPositionX(), doctest::Approx(town.npcPosX[index]));
                CHECK_EQ(body->getPositionY(), doctest::Approx(town.npcPosZ[index]));
                CHECK_EQ(body->getLocalZOrder(), -town.npcPosZ[index]);
                CHECK(body->getParent() == &fixture.avatars().sharedTierLayer(npc.tier));
                CHECK_EQ(body->getScale(), doctest::Approx(1.0f));
            }
            size_t count = 0;
            for (auto* layer : fixture.root().getChildren())
                for (auto* node : layer->getChildren())
                    for (int32_t slot : town.npcSlots)
                        if (node->getName() == fmt::format("town_npc_{}", slot))
                            ++count;
            CHECK_EQ(count, townId == 41 ? 3U : 5U);
        }
    }

    TEST_CASE("stand completions trigger one authored action with extra on its configured tier")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        NpcFixture fixture;
        const auto town = singleNpc(42, 15);
        const int32_t slot = town.npcSlots.front();
        const auto& row = conf::Config::instance().get<conf::NpcConfig>(15);
        REQUIRE(fixture.setup(town));
        auto* body = fixture.body(slot);
        auto* extra = dynamic_cast<MgSkeletonAnimation*>(fixture.node(fmt::format("town_npc_extra_{}", slot)));
        auto* shadow = dynamic_cast<MgSkeletonAnimation*>(fixture.node(fmt::format("town_npc_shadow_{}", slot)));
        REQUIRE(body);
        REQUIRE(extra);
        REQUIRE(shadow);
        CHECK_EQ(row.resSpineIdExt, 11007);
        CHECK(extra->getParent() == &fixture.avatars().sharedTierLayer(row.tierExt));
        CHECK(extra->getParent() != body->getParent());
        CHECK(extra->getPosition() == body->getPosition());
        CHECK_EQ(extra->getScale(), doctest::Approx(1.0f));
        CHECK(shadow->getParent() == &fixture.avatars().ordinaryShadowLayer());
        CHECK_EQ(shadow->getScale(), doctest::Approx(row.shadow));
        CHECK_EQ(std::string(shadow->getCurrent().animationName()), "npc");
        finishStandCycle(fixture, *body, row.actionTimes);
        CHECK_EQ(std::string(body->getCurrent().animationName()), row.actionName);
        CHECK_EQ(std::string(extra->getCurrent().animationName()), row.actionName);
        fixture.npcs().present(body->findAnimation(row.actionName).duration() + 0.001f);
        CHECK_EQ(std::string(body->getCurrent().animationName()), "stand");
        CHECK_EQ(std::string(extra->getCurrent().animationName()), "stand");
        finishStandCycle(fixture, *body, row.actionTimes);
        CHECK_EQ(std::string(body->getCurrent().animationName()), row.actionName);

        // 长帧只处理一次完成，下一次真实更新才继续，不一次吞掉全部基础待机。
        REQUIRE(fixture.setup(town));
        body = fixture.body(slot);
        REQUIRE(body);
        fixture.npcs().present(body->findAnimation("stand").duration() * 8.0f);
        CHECK_EQ(std::string(body->getCurrent().animationName()), "stand");
        fixture.npcs().present(kRenderFrame);
        CHECK_EQ(std::string(body->getCurrent().animationName()), row.actionName);

        // 来自实际骨架时间轴的契约，静态占位资源同样参与完整的待机循环。
        struct AuthoredAnimation
        {
            int32_t townId;       // 使用此 NPC 的城镇。
            int32_t npcId;        // NPC 表身份。
            float standSeconds;   // 主身体 stand 的原始时长。
            float actionSeconds;  // 主身体 action 的原始时长。
        };
        const std::array<AuthoredAnimation, 8> authored{{
            {41, 4, 100.0f / 30.0f, 52.0f / 30.0f},
            {41, 7, 3.0f, 55.0f / 30.0f},
            {41, 109, 0.0f, 0.0f},
            {42, 337, 100.0f / 30.0f, 50.0f / 30.0f},
            {42, 330, 100.0f / 30.0f, 50.0f / 30.0f},
            {42, 15, 80.0f / 30.0f, 2.5f},
            {42, 17, 100.0f / 30.0f, 50.0f / 30.0f},
            {42, 327, 130.0f / 30.0f, 130.0f / 30.0f},
        }};
        for (const auto& expected : authored)
        {
            INFO("NPC ", expected.npcId);
            const auto placement = singleNpc(expected.townId, expected.npcId);
            const auto& npc = conf::Config::instance().get<conf::NpcConfig>(expected.npcId);
            REQUIRE(fixture.setup(placement));
            auto* selected = fixture.body(placement.npcSlots.front());
            REQUIRE(selected);
            CHECK_EQ(selected->findAnimation("stand").duration(), doctest::Approx(expected.standSeconds));
            CHECK_EQ(selected->findAnimation(npc.actionName).duration(), doctest::Approx(expected.actionSeconds));
            finishStandCycle(fixture, *selected, npc.actionTimes);
            CHECK_EQ(std::string(selected->getCurrent().animationName()), npc.actionName);
            fixture.npcs().present(0.0f);
            // 进入静态 action 的零时间求姿态不能重入完成，必须保留至下一次实际更新。
            CHECK_EQ(std::string(selected->getCurrent().animationName()), npc.actionName);
            if (expected.actionSeconds > 0.0f)
            {
                fixture.npcs().present(expected.actionSeconds * 0.5f);
                CHECK_EQ(std::string(selected->getCurrent().animationName()), npc.actionName);
                fixture.npcs().present(expected.actionSeconds * 0.5f);
            }
            else
                fixture.npcs().present(kRenderFrame);
            CHECK_EQ(std::string(selected->getCurrent().animationName()), "stand");
        }
    }

    TEST_CASE("names preserve source whitespace and zero speech never creates fabricated text")
    {
        REQUIRE(ensureResources());
        auto catalog = textCatalog();
        ax::AutoreleasePool pool;
        NpcFixture fixture;
        REQUIRE(fixture.setup(42));
        const auto& town = conf::Config::instance().get<conf::TownConfig>(42);
        for (size_t index = 0; index < town.npcIds.size(); ++index)
        {
            const int32_t id = town.npcIds[index];
            const auto& row = conf::Config::instance().get<conf::NpcConfig>(id);
            auto* title = fixture.node(fmt::format("town_npc_title_{}", town.npcSlots[index]));
            REQUIRE(title);
            const std::string key = std::to_string(id);
            REQUIRE(catalog["names"].HasMember(key.c_str()));
            const std::string expected = catalog["names"][key.c_str()].GetString();
            auto* name = dynamic_cast<ax::Label*>(title->getChildByName("name"));
            if (expected.empty() || expected == "0" || row.nameId <= 0)
                CHECK(name == nullptr);
            else
            {
                REQUIRE(name);
                CHECK_EQ(std::string(name->getString()), expected);
            }
            if (!row.sayText.empty() && row.sayText.front() == 0)
                CHECK(title->getChildByName("speech") == nullptr);
        }
        const auto noSpeech = singleNpc(41, 109);
        REQUIRE(fixture.setup(noSpeech));
        auto* body = fixture.body(noSpeech.npcSlots.front());
        REQUIRE(body);
        finishStandCycle(fixture, *body, conf::Config::instance().get<conf::NpcConfig>(109).actionTimes);
        CHECK_EQ(body->findAnimation("stand").duration(), 0.0f);
        CHECK_EQ(body->findAnimation("action").duration(), 0.0f);
        CHECK_EQ(std::string(body->getCurrent().animationName()), "action");
        fixture.npcs().present(0.0f);
        CHECK_EQ(std::string(body->getCurrent().animationName()), "action");
        fixture.npcs().present(kRenderFrame);
        CHECK_EQ(std::string(body->getCurrent().animationName()), "stand");
        auto* title = fixture.node(fmt::format("town_npc_title_{}", noSpeech.npcSlots.front()));
        REQUIRE(title);
        auto* whitespaceName = dynamic_cast<ax::Label*>(title->getChildByName("name"));
        REQUIRE(whitespaceName);
        CHECK_EQ(std::string(whitespaceName->getString()), "　　　　");
        CHECK_EQ(std::string(whitespaceName->getString()), std::string(catalog["names"]["109"].GetString()));
        CHECK(title->getChildByName("speech") == nullptr);
    }

    TEST_CASE("missing speech entries and sentinel names have no text fallback")
    {
        REQUIRE(ensureResources());
        conf::Config config;
        REQUIRE(withNpcOverride(config, 4, [](auto& row) {
            row.nameId = 0;
            row.sayText = {2147483647};
        }));
        ax::AutoreleasePool pool;
        NpcFixture fixture;
        const auto town = singleNpc(41, 4);
        REQUIRE(fixture.setup(town, config));
        auto* title = fixture.node(fmt::format("town_npc_title_{}", town.npcSlots.front()));
        REQUIRE(title);
        CHECK(title->getChildByName("name") == nullptr);
        CHECK(title->getChildByName("speech") == nullptr);
    }

    TEST_CASE("speech uses content ids and restarts its three second lifetime on each trigger")
    {
        REQUIRE(ensureResources());
        auto catalog = textCatalog();
        conf::Config config;
        REQUIRE(withNpcOverride(config, 4, [](auto& row) {
            row.vertexPos = {5, 205};
            row.vertexPosChat = {20, -30, 2};
            row.spineRelativePosition = {7, 9, 11};
        }));
        ax::AutoreleasePool pool;
        NpcFixture fixture;
        const auto town = singleNpc(41, 4);
        const auto& row = config.get<conf::NpcConfig>(4);
        REQUIRE(fixture.setup(town, config));
        auto* body = fixture.body(town.npcSlots.front());
        auto* title = fixture.node(fmt::format("town_npc_title_{}", town.npcSlots.front()));
        REQUIRE(body);
        REQUIRE(title);
        auto* speech = dynamic_cast<ax::Label*>(title->getChildByName("speech"));
        REQUIRE(speech);
        CHECK_FALSE(speech->isVisible());
        CHECK_EQ(body->getPositionX(), doctest::Approx(town.npcPosX.front() + 7));
        CHECK_EQ(body->getPositionY(), doctest::Approx(town.npcPosZ.front() + 11 + 9));
        CHECK_EQ(body->getLocalZOrder(), -(town.npcPosZ.front() + 11));
        CHECK(title->getPosition() == body->getPosition() + ax::Vec2(5, 205));
        CHECK(speech->getAnchorPoint() == ax::Vec2(1, 0));
        CHECK(speech->getPosition() == ax::Vec2(-36, -18));
        CHECK_EQ(speech->getLineSpacing(), doctest::Approx(3.0f));
        finishStandCycle(fixture, *body, row.actionTimes);
        REQUIRE(speech->isVisible());
        const std::string firstId = std::to_string(row.sayText.front());
        CHECK_EQ(std::string(speech->getString()),
                 TownNpcPresenter::normalizeSpeechText(catalog["speech"][firstId.c_str()].GetString()));
        // 正常完成单次动作后，气泡仍维持自己的三秒时钟，不随回到 stand 关闭。
        const float actionSeconds = body->findAnimation(row.actionName).duration();
        REQUIRE_GT(actionSeconds, 0.0f);
        REQUIRE_LT(actionSeconds, 2.9f);
        fixture.npcs().present(actionSeconds);
        CHECK_EQ(std::string(body->getCurrent().animationName()), "stand");
        CHECK(speech->isVisible());
        fixture.npcs().present(2.9f - actionSeconds);
        CHECK(speech->isVisible());
        fixture.npcs().present(0.11f);
        CHECK_FALSE(speech->isVisible());
        finishStandCycle(fixture, *body, row.actionTimes);
        REQUIRE(speech->isVisible());
        const std::string nextId = std::to_string(row.sayText[1]);
        CHECK_EQ(std::string(speech->getString()),
                 TownNpcPresenter::normalizeSpeechText(catalog["speech"][nextId.c_str()].GetString()));
        // 用实际静态骨架配有效源对白，验证气泡尚未消失时再次触发会重新计满三秒。
        conf::Config staticConfig;
        REQUIRE(withNpcOverride(staticConfig, 109, [&](auto& npc) { npc.sayText = row.sayText; }));
        const auto staticTown = singleNpc(41, 109);
        const auto& staticNpc = staticConfig.get<conf::NpcConfig>(109);
        REQUIRE(fixture.setup(staticTown, staticConfig));
        body = fixture.body(staticTown.npcSlots.front());
        title = fixture.node(fmt::format("town_npc_title_{}", staticTown.npcSlots.front()));
        REQUIRE(body);
        REQUIRE(title);
        speech = dynamic_cast<ax::Label*>(title->getChildByName("speech"));
        REQUIRE(speech);
        finishStandCycle(fixture, *body, staticNpc.actionTimes);
        REQUIRE(speech->isVisible());
        CHECK_EQ(std::string(speech->getString()),
                 TownNpcPresenter::normalizeSpeechText(catalog["speech"][firstId.c_str()].GetString()));
        fixture.npcs().present(1.0f);
        CHECK_EQ(std::string(body->getCurrent().animationName()), "stand");
        fixture.npcs().present(0.4f);
        fixture.npcs().present(0.4f);
        fixture.npcs().present(0.4f);
        REQUIRE(speech->isVisible());
        CHECK_EQ(std::string(body->getCurrent().animationName()), staticNpc.actionName);
        CHECK_EQ(std::string(speech->getString()),
                 TownNpcPresenter::normalizeSpeechText(catalog["speech"][nextId.c_str()].GetString()));
        fixture.npcs().present(2.9f);
        CHECK(speech->isVisible());
        fixture.npcs().present(0.11f);
        CHECK_FALSE(speech->isVisible());
    }

    TEST_CASE("source color fragments normalize without leaking tags or trimming whitespace")
    {
        CHECK_EQ(TownNpcPresenter::normalizeSpeechText("{255,255,255} 前文@{255,220,78}重点@{255,255,255}$后文 "),
                 " 前文重点\n后文 ");
        CHECK_EQ(TownNpcPresenter::normalizeSpeechText("@{255,0,0,font.TTF}红字@正文"), "红字正文");
        CHECK_EQ(TownNpcPresenter::normalizeSpeechText("保留{普通括号}"), "保留{普通括号}");
        CHECK_EQ(TownNpcPresenter::normalizeSpeechText("  \t "), "  \t ");
    }

    TEST_CASE("same tier player and NPC share actual depth ordering without changing sim hash")
    {
        REQUIRE(ensureResources());
        auto* assets = AvatarAssetCache::getInstance();
        REQUIRE((assets->isLoaded() || assets->load("/mugen/config/avatar.bin")));
        ax::AutoreleasePool pool;
        NpcFixture fixture;
        sim::World world;
        sim::WorldSetup setup;
        setup.mode = sim::WorldMode::Town;
        setup.roomId = 41;
        REQUIRE(world.init(setup));
        const Entity entity = sim::town::spawnTownPuppet(world, 101, {Fixed::fromInt(524), {}, Fixed::fromInt(230)}, 1);
        fixture.avatars().setTownRemotePresentation(entity, {TownRemoteDetail::Full, true});
        const auto hash = world.hash();
        const auto town = singleNpc(41, 4);
        REQUIRE(fixture.setup(town));
        fixture.avatars().present(world, 1.0f, 0.0f);
        auto* npc = fixture.body(town.npcSlots.front());
        REQUIRE(npc);
        Avatar* player = nullptr;
        for (auto* child : npc->getParent()->getChildren())
            if (auto* avatar = dynamic_cast<Avatar*>(child))
                player = avatar;
        REQUIRE(player);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!player->isReady() && std::chrono::steady_clock::now() < deadline)
        {
            ax::Director::getInstance()->getScheduler()->update(1.0f / 60.0f);
            fixture.avatars().present(world, 1.0f, 0.0f);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        REQUIRE(player->isReady());
        npc->getParent()->sortAllChildren();
        CHECK_GT(player->getLocalZOrder(), npc->getLocalZOrder());
        CHECK_GT(npc->getParent()->getChildren().getIndex(player), npc->getParent()->getChildren().getIndex(npc));
        CHECK_EQ(world.hash(), hash);
        sim::town::setTownEntityPosition(world, entity, {Fixed::fromInt(524), {}, Fixed::fromInt(242)});
        sim::FrameInput frame;
        frame.frame = sim::view::worldFrame(world) + 1;
        world.tick(frame);
        const auto movedHash = world.hash();
        fixture.avatars().present(world, 1.0f, 0.0f);
        fixture.npcs().present(20.0f);
        npc->getParent()->sortAllChildren();
        CHECK_LT(player->getLocalZOrder(), npc->getLocalZOrder());
        CHECK_LT(npc->getParent()->getChildren().getIndex(player), npc->getParent()->getChildren().getIndex(npc));
        CHECK_EQ(world.hash(), movedHash);
        fixture.npcs().clear();
        CHECK_EQ(world.hash(), movedHash);
        CHECK_NE(hash, movedHash);
    }

    TEST_CASE("repeat setup and clear release bodies extra shadows titles and text after pool drain")
    {
        REQUIRE(ensureResources());
        int destroyed = 0;
        ax::AutoreleasePool framePool;
        NpcFixture fixture;
        const auto town = singleNpc(42, 15);
        const auto slot = town.npcSlots.front();
        for (int attempt = 0; attempt < 3; ++attempt)
        {
            REQUIRE(fixture.setup(town));
            std::vector<ax::Node*> observed;
            for (const char* prefix : {"town_npc_", "town_npc_extra_", "town_npc_shadow_", "town_npc_title_"})
            {
                auto* node = fixture.node(fmt::format("{}{}", prefix, slot));
                REQUIRE(node);
                observed.push_back(node);
                observeRelease(*node, destroyed);
            }
            auto* title = observed.back();
            for (auto* label : title->getChildren())
            {
                observed.push_back(label);
                observeRelease(*label, destroyed);
            }
            framePool.clear();
            for (auto* node : observed)
                CHECK_EQ(node->getReferenceCount(), 1U);
            const int before = destroyed;
            // 活跃人口的重复 setup 必须先移除上一批，而不是叠加相同槽位。
            REQUIRE(fixture.setup(town));
            CHECK_EQ(destroyed - before, static_cast<int>(observed.size()));
            framePool.clear();
            fixture.npcs().clear();
            fixture.npcs().clear();
            fixture.npcs().present(1.0f);
            framePool.clear();
            CHECK(fixture.body(slot) == nullptr);
            CHECK(fixture.node(fmt::format("town_npc_title_{}", slot)) == nullptr);
        }
    }

    TEST_CASE("invalid placement and repeated map reset leave no stale NPC displays")
    {
        REQUIRE(ensureResources());
        ax::AutoreleasePool pool;
        NpcFixture fixture;
        REQUIRE(fixture.setup(41));
        auto invalid = conf::Config::instance().get<conf::TownConfig>(41);
        invalid.npcPosX.pop_back();
        CHECK_FALSE(fixture.setup(invalid));
        CHECK(fixture.body(invalid.npcSlots.front()) == nullptr);
        invalid = conf::Config::instance().get<conf::TownConfig>(41);
        invalid.npcSlots[1] = invalid.npcSlots.front();
        CHECK_FALSE(fixture.setup(invalid));

        ax::Node root;
        WorldPresenter presenter(root);
        const auto& town = conf::Config::instance().get<conf::TownConfig>(41);
        for (int attempt = 0; attempt < 2; ++attempt)
        {
            presenter.loadMap(town.mapKey);
            REQUIRE(presenter.setupTownNpcs(41));
            REQUIRE(findNode(root, fmt::format("town_npc_{}", town.npcSlots.front())));
            pool.clear();
            presenter.clearTownNpcs();
            CHECK(findNode(root, fmt::format("town_npc_{}", town.npcSlots.front())) == nullptr);
        }
    }
}

#endif
