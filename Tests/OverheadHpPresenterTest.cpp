#include "doctest/doctest.h"

#include <concepts>
#include <cstdint>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#if defined(__has_include)
#    if __has_include("mugen/render/battle/OverheadHpPresenter.h")
#        define MG_HAS_OVERHEAD_HP_PRESENTER 1
#        include "mugen/render/battle/AvatarPresenter.h"
#        include "mugen/render/battle/OverheadHpPresenter.h"
#    endif
#endif

#ifndef MG_HAS_OVERHEAD_HP_PRESENTER
#    define MG_HAS_OVERHEAD_HP_PRESENTER 0
#endif

#if MG_HAS_OVERHEAD_HP_PRESENTER && defined(RUNTIME_IN_AXMOL)
#    include "FairyGUI.h"
#    include "utils/ByteBuffer.h"
#    include "mugen/core/io/FileUtils.h"
#    include "ui/core/FGUIPackageManager.h"
#    include "vfs/VirtualFileSystem.h"

#    include <algorithm>
#    include <array>
#    include <cmath>
#    include <memory>
#    include <limits>
#    include <optional>
#    include <string_view>

#    define MG_OVERHEAD_HP_RUNTIME 1
#else
#    define MG_OVERHEAD_HP_RUNTIME 0
#endif

namespace
{
struct MissingPresenter
{
};
struct MissingRow
{
};
struct MissingLayer
{
};

#if MG_HAS_OVERHEAD_HP_PRESENTER
using CandidatePresenter = mugen::OverheadHpPresenter;
using CandidateRow = mugen::OverheadHpRow;
#else
using CandidatePresenter = MissingPresenter;
using CandidateRow = MissingRow;
#endif

#if MG_OVERHEAD_HP_RUNTIME
using CandidateLayer = ax::Node;
bool ensureGraphics();
#else
using CandidateLayer = MissingLayer;
#endif

// The candidate type remains dependent even when its public header is absent.
template <class Presenter, class Row, class Layer>
concept PublicConsumerApi = requires(Presenter& presenter, std::span<const Row> rows, Layer& layer) {
    Presenter{};
    requires std::is_destructible_v<Presenter>;
    { presenter.ready() } noexcept -> std::same_as<bool>;
    { presenter.present(rows, layer) } -> std::same_as<void>;
    { presenter.clear() } -> std::same_as<void>;
};

constexpr bool kCombinedCapability = MG_HAS_OVERHEAD_HP_PRESENTER &&
                                      PublicConsumerApi<CandidatePresenter, CandidateRow, CandidateLayer>;

void requireCombinedCapability()
{
    REQUIRE_MESSAGE(kCombinedCapability,
                    "Missing real OverheadHpPresenter public constructor/readiness/present/clear capability");
#if MG_OVERHEAD_HP_RUNTIME
    REQUIRE_MESSAGE(ensureGraphics(), "Could not initialize the render view for OverheadHpPresenter tests");
#endif
}

#if MG_OVERHEAD_HP_RUNTIME
using mugen::Entity;
using mugen::OverheadHpRow;
using mugen::OverheadHpPresenter;

bool ensureGraphics()
{
    auto* director = ax::Director::getInstance();
    if (director->getRenderView())
        return true;
    auto* view = ax::RenderViewImpl::createWithRect("OverheadHpPresenter", ax::Rect(0, 0, 1136, 640));
    if (!view)
        return false;
    director->setRenderView(view);
    view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    return true;
}

constexpr std::string_view kPackagePath = "UI/Screen_Battle";
constexpr std::string_view kPackageName = "Screen_Battle";
constexpr std::string_view kPackageId = "mipzrni9";
constexpr std::string_view kDescriptorPath = "UI/Screen_Battle/Screen_Battle.fui";
constexpr std::string_view kAtlasFile = "Screen_Battle_atlas0.png";
constexpr std::string_view kAtlasPath = "UI/Screen_Battle/Screen_Battle_atlas0.png";

std::vector<uint8_t> contentFile(std::string_view path)
{
    std::vector<uint8_t> bytes;
    REQUIRE(mugen::io::vfs()->readFile(path, bytes) == vfs::Error::OK);
    REQUIRE_FALSE(bytes.empty());
    return bytes;
}

void drainRenderer()
{
    ax::Director::getInstance()->getRenderer()->render();
}

class ScreenBattleHold final
{
public:
    ScreenBattleHold()
    {
        if (!gameui::FGUIPackageManager::getInstance().load({std::string(kPackagePath)}))
            FAIL("Overhead HP tests require UI/Screen_Battle");
    }
    ~ScreenBattleHold() { gameui::FGUIPackageManager::getInstance().unload({std::string(kPackagePath)}); }

    fairygui::UIPackage* package() const { return fairygui::UIPackage::getByName(std::string(kPackageName)); }
};

void checkImageItem(fairygui::UIPackage& package, const char* id, const char* name, int width, int height,
                    const ax::Rect& expectedRect)
{
    auto* atlas = package.getItem("atlas0");
    REQUIRE(atlas);
    REQUIRE_EQ(atlas->type, fairygui::PackageItemType::ATLAS);
    package.getItemAsset(atlas);
    CHECK_EQ(atlas->file.substr(atlas->file.find_last_of('/') + 1), kAtlasFile);
    CHECK_EQ(atlas->width, 448);
    CHECK_EQ(atlas->height, 384);
    REQUIRE(atlas->texture);
    CHECK_NE(atlas->texture, fairygui::UIPackage::getEmptyTexture());

    auto* item = package.getItem(id);
    REQUIRE(item);
    REQUIRE_EQ(item->type, fairygui::PackageItemType::IMAGE);
    package.getItemAsset(item);
    CHECK_EQ(item->name, name);
    CHECK_EQ(item->width, width);
    CHECK_EQ(item->height, height);
    REQUIRE(item->spriteFrame);
    CHECK_NE(item->spriteFrame->getTexture(), fairygui::UIPackage::getEmptyTexture());
    CHECK_EQ(item->spriteFrame->getTexture(), atlas->texture);
    CHECK_EQ(item->spriteFrame->getRectInPixels().origin.x, doctest::Approx(expectedRect.origin.x));
    CHECK_EQ(item->spriteFrame->getRectInPixels().origin.y, doctest::Approx(expectedRect.origin.y));
    CHECK_EQ(item->spriteFrame->getRectInPixels().size.width, doctest::Approx(expectedRect.size.width));
    CHECK_EQ(item->spriteFrame->getRectInPixels().size.height, doctest::Approx(expectedRect.size.height));
}

enum class DescriptorMutation
{
    MissingBackgroundItem,
    WrongBackgroundFrame
};

std::vector<uint8_t> mutatedDescriptor(DescriptorMutation mutation)
{
    auto bytes = contentFile(kDescriptorPath);
    REQUIRE(bytes.size() <= static_cast<size_t>(std::numeric_limits<int>::max()));
    auto* raw = reinterpret_cast<char*>(bytes.data());
    fairygui::ByteBuffer buffer(raw, 0, static_cast<int>(bytes.size()), false);
    REQUIRE_EQ(buffer.readInt(), 0x46475549);
    REQUIRE_EQ(buffer.readInt(), 7);
    buffer.readBool();
    buffer.readString();
    buffer.readString();
    REQUIRE(buffer.getBytesAvailable() >= 20);
    buffer.skip(20);
    const int indexTablePos = buffer.getPos();

    REQUIRE(buffer.seek(indexTablePos, 4));
    const int stringCount = buffer.readInt();
    REQUIRE(stringCount > 0);
    REQUIRE(stringCount < 4096);
    std::vector<std::string> strings;
    strings.reserve(static_cast<size_t>(stringCount));
    int backgroundStringOffset = -1;
    for (int index = 0; index < stringCount; ++index)
    {
        REQUIRE(buffer.getBytesAvailable() >= 2);
        const int length = buffer.readUshort();
        REQUIRE(length >= 0);
        REQUIRE(buffer.getBytesAvailable() >= length);
        const int payloadOffset = buffer.getPos();
        auto value = buffer.readString(length);
        if (value == "d0tdi")
        {
            REQUIRE_EQ(length, 5);
            backgroundStringOffset = payloadOffset;
        }
        strings.push_back(std::move(value));
    }
    REQUIRE(backgroundStringOffset >= 0);

    if (mutation == DescriptorMutation::MissingBackgroundItem)
    {
        constexpr std::string_view replacement = "d0tdx";
        std::copy(replacement.begin(), replacement.end(), bytes.begin() + backgroundStringOffset);
        return bytes;
    }

    buffer.setStringTable(&strings);
    REQUIRE(buffer.seek(indexTablePos, 2));
    const int spriteCount = buffer.readUshort();
    REQUIRE(spriteCount > 0);
    REQUIRE(spriteCount < 1024);
    bool changed = false;
    for (int index = 0; index < spriteCount; ++index)
    {
        REQUIRE(buffer.getBytesAvailable() >= 2);
        const int nextPosition = buffer.readUshort() + buffer.getPos();
        REQUIRE(nextPosition > buffer.getPos());
        REQUIRE(nextPosition <= buffer.getLength());
        const auto& spriteId = buffer.readS();
        buffer.readS();
        REQUIRE(buffer.getBytesAvailable() >= 17);
        const int rectOffset = buffer.getPos();
        const int x = buffer.readInt();
        const int y = buffer.readInt();
        const int width = buffer.readInt();
        const int height = buffer.readInt();
        if (spriteId == "d0tdi")
        {
            CHECK_EQ(x, 98);
            CHECK_EQ(y, 213);
            CHECK_EQ(width, 74);
            CHECK_EQ(height, 8);
            const std::array<int32_t, 4> wrongRect{98, 223, 70, 4};
            for (size_t component = 0; component < wrongRect.size(); ++component)
            {
                const auto value = static_cast<uint32_t>(wrongRect[component]);
                const size_t offset = static_cast<size_t>(rectOffset) + component * 4;
                REQUIRE(offset + 4 <= bytes.size());
                bytes[offset] = static_cast<uint8_t>(value >> 24);
                bytes[offset + 1] = static_cast<uint8_t>(value >> 16);
                bytes[offset + 2] = static_cast<uint8_t>(value >> 8);
                bytes[offset + 3] = static_cast<uint8_t>(value);
            }
            changed = true;
        }
        buffer.setPos(nextPosition);
    }
    REQUIRE(changed);
    return bytes;
}

void checkScreenBattlePackage(fairygui::UIPackage* package)
{
    REQUIRE(package);
    CHECK_EQ(package->getName(), kPackageName);
    CHECK_EQ(package->getId(), kPackageId);
    checkImageItem(*package, "d0tdi", "ui_hud_toudingxuetiao_di", 74, 8, ax::Rect(98, 213, 74, 8));
    checkImageItem(*package, "d1tfl", "ui_hud_toudingxuetiao", 70, 4, ax::Rect(98, 223, 70, 4));
}

Entity entity(uint32_t value)
{
    return Entity{value};
}

OverheadHpRow row(uint32_t value, int32_t configId, ax::Vec2 anchor, float hpRatio)
{
    return OverheadHpRow{entity(value), configId, anchor, hpRatio};
}

size_t nodeCount(const ax::Node& root)
{
    size_t count = 0;
    for (auto* child : root.getChildren())
        count += 1U + nodeCount(*child);
    return count;
}

std::vector<ax::Sprite*> spritesIn(ax::Node& root)
{
    std::vector<ax::Sprite*> sprites;
    if (auto* sprite = dynamic_cast<ax::Sprite*>(&root))
        sprites.push_back(sprite);
    for (auto* child : root.getChildren())
    {
        auto nested = spritesIn(*child);
        sprites.insert(sprites.end(), nested.begin(), nested.end());
    }
    return sprites;
}

bool frameMatches(const ax::Sprite& sprite, const ax::Rect& rect)
{
    auto* frame = sprite.getSpriteFrame();
    if (!frame || !sprite.getTexture())
        return false;
    const auto actual = frame->getRectInPixels();
    return actual.origin.x == doctest::Approx(rect.origin.x) && actual.origin.y == doctest::Approx(rect.origin.y) &&
           actual.size.width == doctest::Approx(rect.size.width) &&
           actual.size.height == doctest::Approx(rect.size.height) && frame->getTexture() == sprite.getTexture();
}

ax::Sprite* spriteForFrame(ax::Node& root, const ax::Rect& rect)
{
    for (auto* sprite : spritesIn(root))
        if (frameMatches(*sprite, rect))
            return sprite;
    return nullptr;
}

std::vector<ax::Node*> bars(ax::Node& layer)
{
    std::vector<ax::Node*> result;
    for (auto* child : layer.getChildren())
        result.push_back(child);
    return result;
}

std::vector<OverheadHpRow> rows(std::initializer_list<OverheadHpRow> values)
{
    return {values};
}

void present(OverheadHpPresenter& presenter, ax::Node& layer, const std::vector<OverheadHpRow>& rowsToPresent)
{
    presenter.present(std::span<const OverheadHpRow>(rowsToPresent.data(), rowsToPresent.size()), layer);
}

class RejectingMemoryBackend final : public vfs::MemoryBackend
{
public:
    explicit RejectingMemoryBackend(std::string rejected) : m_rejected(std::move(rejected)) {}

    std::unique_ptr<vfs::IFileStream> open(std::string_view path, vfs::IFileStream::Mode mode,
                                           vfs::Error* error) override
    {
        const auto normalized = [](std::string_view value) {
            while (!value.empty() && value.front() == '/')
                value.remove_prefix(1);
            return value;
        };
        if (normalized(path) == normalized(m_rejected))
        {
            if (error)
                *error = vfs::Error::IO_ERROR;
            return nullptr;
        }
        return vfs::MemoryBackend::open(path, mode, error);
    }

private:
    std::string m_rejected;
};

class ScopedRejectedRead final
{
public:
    ScopedRejectedRead(std::string relativePath, std::vector<uint8_t> reportedContents)
        : m_rejectedPath(std::move(relativePath))
    {
        auto backend = std::make_shared<RejectingMemoryBackend>(m_rejectedPath);
        REQUIRE(backend->addFile(m_rejectedPath, std::move(reportedContents)) == vfs::Error::OK);
        m_mount = mugen::io::vfs()->mount("/", std::move(backend), vfs::MountOptions{100, 0});
        REQUIRE_NE(m_mount, 0U);
    }

    ~ScopedRejectedRead() { mugen::io::vfs()->unmount(m_mount); }

private:
    std::string m_rejectedPath;
    vfs::MountId m_mount = 0;
};

class ScopedDescriptorOverlay final
{
public:
    explicit ScopedDescriptorOverlay(std::vector<uint8_t> descriptor)
    {
        auto backend = std::make_shared<vfs::MemoryBackend>();
        REQUIRE(backend->addFile(kDescriptorPath, std::move(descriptor)) == vfs::Error::OK);
        m_mount = mugen::io::vfs()->mount("/", std::move(backend), vfs::MountOptions{100, 0});
        REQUIRE_NE(m_mount, 0U);
    }

    ~ScopedDescriptorOverlay() { mugen::io::vfs()->unmount(m_mount); }

private:
    vfs::MountId m_mount = 0;
};

void requireNoBars(const OverheadHpPresenter& presenter, const ax::Node& layer)
{
    CHECK_FALSE(presenter.ready());
    CHECK_EQ(nodeCount(layer), 0U);
}
#endif
}  // namespace

TEST_SUITE("OverheadHpPresenter")
{
TEST_CASE("combined public consumer capability")
{
    requireCombinedCapability();
}

TEST_CASE("real package identity and item atlas validation")
{
    requireCombinedCapability();
#if MG_OVERHEAD_HP_RUNTIME
    ScreenBattleHold hold;
    checkScreenBattlePackage(hold.package());
#endif
}

TEST_CASE("owner initializes without HUD and retains one hold")
{
    requireCombinedCapability();
#if MG_OVERHEAD_HP_RUNTIME
    ax::Node layer;
    {
        OverheadHpPresenter presenter;
        REQUIRE(presenter.ready());
        CHECK(fairygui::UIPackage::getByName(std::string(kPackageName)));
        {
            ScreenBattleHold hudHold;
            REQUIRE(fairygui::UIPackage::getByName(std::string(kPackageName)));
        }
        CHECK(fairygui::UIPackage::getByName(std::string(kPackageName)));
        presenter.clear();
    }
    drainRenderer();
    CHECK_FALSE(fairygui::UIPackage::getByName(std::string(kPackageName)));
#endif
}

TEST_CASE("missing descriptor reports unavailable and explicit reconstruction recovers")
{
    requireCombinedCapability();
#if MG_OVERHEAD_HP_RUNTIME
    const auto descriptor = contentFile(kDescriptorPath);
    ax::Node layer;
    {
        ScopedRejectedRead rejected(std::string(kDescriptorPath), descriptor);
        {
            OverheadHpPresenter unavailable;
            requireNoBars(unavailable, layer);
        }
        drainRenderer();
        CHECK_FALSE(fairygui::UIPackage::getByName(std::string(kPackageName)));
    }
    {
        OverheadHpPresenter recovered;
        CHECK(recovered.ready());
        recovered.clear();
    }
    drainRenderer();
#endif
}

TEST_CASE("missing atlas rejects placeholder and recovers")
{
    requireCombinedCapability();
#if MG_OVERHEAD_HP_RUNTIME
    const auto atlas = contentFile(kAtlasPath);
    ax::Node layer;
    {
        ScopedRejectedRead rejected(std::string(kAtlasPath), atlas);
        {
            OverheadHpPresenter unavailable;
            requireNoBars(unavailable, layer);
        }
        drainRenderer();
        CHECK_FALSE(fairygui::UIPackage::getByName(std::string(kPackageName)));
    }
    {
        OverheadHpPresenter recovered;
        CHECK(recovered.ready());
        recovered.clear();
    }
    drainRenderer();
#endif
}

TEST_CASE("missing item rejects exported lookup")
{
    requireCombinedCapability();
#if MG_OVERHEAD_HP_RUNTIME
    REQUIRE_FALSE(fairygui::UIPackage::getByName(std::string(kPackageName)));
    const auto malformed = mutatedDescriptor(DescriptorMutation::MissingBackgroundItem);
    ax::Node layer;
    {
        ScopedDescriptorOverlay overlay(malformed);
        {
            OverheadHpPresenter presenter;
            REQUIRE_FALSE(presenter.ready());
            CHECK_EQ(nodeCount(layer), 0U);
            auto* package = fairygui::UIPackage::getByName(std::string(kPackageName));
            REQUIRE(package);
            CHECK_FALSE(package->getItem("d0tdi"));
            CHECK(package->getItem("d1tfl"));
        }
        drainRenderer();
        CHECK_FALSE(fairygui::UIPackage::getByName(std::string(kPackageName)));
    }
    {
        OverheadHpPresenter recovered;
        CHECK(recovered.ready());
        recovered.clear();
    }
    drainRenderer();
#endif
}

TEST_CASE("wrong frame rejects mismatched atlas association")
{
    requireCombinedCapability();
#if MG_OVERHEAD_HP_RUNTIME
    REQUIRE_FALSE(fairygui::UIPackage::getByName(std::string(kPackageName)));
    const auto malformed = mutatedDescriptor(DescriptorMutation::WrongBackgroundFrame);
    ax::Node layer;
    {
        ScopedDescriptorOverlay overlay(malformed);
        {
            OverheadHpPresenter presenter;
            REQUIRE_FALSE(presenter.ready());
            CHECK_EQ(nodeCount(layer), 0U);
            auto* package = fairygui::UIPackage::getByName(std::string(kPackageName));
            REQUIRE(package);
            auto* background = package->getItem("d0tdi");
            REQUIRE(background);
            package->getItemAsset(background);
            REQUIRE(background->spriteFrame);
            CHECK_EQ(background->width, 74);
            CHECK_EQ(background->height, 8);
            const auto frameRect = background->spriteFrame->getRectInPixels();
            CHECK_EQ(frameRect.origin.x, doctest::Approx(98));
            CHECK_EQ(frameRect.origin.y, doctest::Approx(223));
            CHECK_EQ(frameRect.size.width, doctest::Approx(70));
            CHECK_EQ(frameRect.size.height, doctest::Approx(4));
        }
        drainRenderer();
        CHECK_FALSE(fairygui::UIPackage::getByName(std::string(kPackageName)));
    }
    {
        OverheadHpPresenter recovered;
        CHECK(recovered.ready());
        recovered.clear();
    }
    drainRenderer();
#endif
}

TEST_CASE("independent package holds release in both orders")
{
    requireCombinedCapability();
#if MG_OVERHEAD_HP_RUNTIME
    {
        std::optional<OverheadHpPresenter> owner(std::in_place);
        REQUIRE(owner->ready());
        {
            ScreenBattleHold hudHold;
            owner.reset();
            CHECK(fairygui::UIPackage::getByName(std::string(kPackageName)));
        }
        CHECK_FALSE(fairygui::UIPackage::getByName(std::string(kPackageName)));
    }
    {
        ScreenBattleHold hudHold;
        std::optional<OverheadHpPresenter> owner(std::in_place);
        REQUIRE(owner->ready());
        owner.reset();
        CHECK(fairygui::UIPackage::getByName(std::string(kPackageName)));
    }
    drainRenderer();
    CHECK_FALSE(fairygui::UIPackage::getByName(std::string(kPackageName)));
#endif
}

TEST_CASE("complete row set creates anchored bars and left-to-right fill")
{
    requireCombinedCapability();
#if MG_OVERHEAD_HP_RUNTIME
    ax::Node layer;
    OverheadHpPresenter presenter;
    REQUIRE(presenter.ready());
    const auto submitted = rows({row(1U, 101, {-12.0f, 34.0f}, 0.0f), row(2U, 102, {56.0f, 78.0f}, 0.5f),
                                 row(3U, 103, {90.0f, 12.0f}, 1.0f)});
    present(presenter, layer, submitted);
    REQUIRE_EQ(bars(layer).size(), submitted.size());
    for (size_t index = 0; index < submitted.size(); ++index)
    {
        auto* bar = bars(layer)[index];
        REQUIRE(bar);
        CHECK_EQ(bar->getPosition(), submitted[index].anchor);
        auto* background = spriteForFrame(*bar, ax::Rect(98, 213, 74, 8));
        auto* fill = spriteForFrame(*bar, ax::Rect(98, 223, 70, 4));
        REQUIRE(background);
        REQUIRE(fill);
        CHECK_EQ(background->getAnchorPoint(), ax::Vec2(0.5f, 0.5f));
        CHECK_EQ(fill->getAnchorPoint().x, doctest::Approx(0.0f));
        CHECK_EQ(fill->getScaleX(), doctest::Approx(submitted[index].hpRatio));
        // Observe the real transformed fill corners in entity-layer space.
        const auto fillBottomLeft = layer.convertToNodeSpace(fill->convertToWorldSpace(ax::Vec2(0.0f, 0.0f)));
        const auto fillTopRight   = layer.convertToNodeSpace(fill->convertToWorldSpace(ax::Vec2(70.0f, 4.0f)));
        const float left          = submitted[index].anchor.x - 35.0f;
        const float right         = left + 70.0f * submitted[index].hpRatio;
        const float bottom        = submitted[index].anchor.y - 2.0f;
        const float top           = submitted[index].anchor.y + 2.0f;
        CHECK_EQ(fillBottomLeft.x, doctest::Approx(left));
        CHECK_EQ(fillTopRight.x, doctest::Approx(right));
        CHECK_EQ(fillBottomLeft.y, doctest::Approx(bottom));
        CHECK_EQ(fillTopRight.y, doctest::Approx(top));
    }
    presenter.clear();
    CHECK(bars(layer).empty());
#endif
}

TEST_CASE("unseen rows are removed on replacement pass")
{
    requireCombinedCapability();
#if MG_OVERHEAD_HP_RUNTIME
    ax::Node layer;
    OverheadHpPresenter presenter;
    REQUIRE(presenter.ready());
    const auto first = rows({row(11U, 101, {1.0f, 2.0f}, 1.0f), row(12U, 102, {3.0f, 4.0f}, 1.0f)});
    present(presenter, layer, first);
    REQUIRE_EQ(bars(layer).size(), 2U);
    auto* retained = bars(layer)[0];
    auto* unseen = bars(layer)[1];
    const auto second = rows({first[0]});
    present(presenter, layer, second);
    REQUIRE_EQ(bars(layer).size(), 1U);
    CHECK_EQ(bars(layer)[0], retained);
    const auto remaining = bars(layer);
    CHECK(std::find(remaining.begin(), remaining.end(), unseen) == remaining.end());
#endif
}

TEST_CASE("full Entity generation replacement does not inherit a bar")
{
    requireCombinedCapability();
#if MG_OVERHEAD_HP_RUNTIME
    ax::Node layer;
    OverheadHpPresenter presenter;
    REQUIRE(presenter.ready());
    const auto oldRows = rows({row((1U << mugen::Entity::kIndexBits) | 7U, 101, {10.0f, 10.0f}, 1.0f)});
    present(presenter, layer, oldRows);
    REQUIRE_EQ(bars(layer).size(), 1U);
    auto* oldBar = bars(layer)[0];
    auto replacement = rows({row((2U << mugen::Entity::kIndexBits) | 7U, 101, {20.0f, 20.0f}, 0.5f)});
    present(presenter, layer, replacement);
    REQUIRE_EQ(bars(layer).size(), 1U);
    auto* replacementBar = bars(layer)[0];
    CHECK_NE(replacementBar, oldBar);
    CHECK_EQ(replacementBar->getPosition(), replacement[0].anchor);
    present(presenter, layer, replacement);
    CHECK_EQ(bars(layer)[0], replacementBar);
#endif
}

TEST_CASE("config replacement rebuilds the matching bar")
{
    requireCombinedCapability();
#if MG_OVERHEAD_HP_RUNTIME
    ax::Node layer;
    OverheadHpPresenter presenter;
    REQUIRE(presenter.ready());
    const auto first = rows({row(33U, 101, {1.0f, 1.0f}, 1.0f)});
    present(presenter, layer, first);
    REQUIRE_EQ(bars(layer).size(), 1U);
    auto* firstBar = bars(layer)[0];
    const auto replacement = rows({row(33U, 102, {2.0f, 2.0f}, 1.0f)});
    present(presenter, layer, replacement);
    REQUIRE_EQ(bars(layer).size(), 1U);
    CHECK_NE(bars(layer)[0], firstBar);
    CHECK_EQ(bars(layer)[0]->getPosition(), replacement[0].anchor);
#endif
}

TEST_CASE("empty and zero-tick presentations are deterministic")
{
    requireCombinedCapability();
#if MG_OVERHEAD_HP_RUNTIME
    ax::Node layer;
    OverheadHpPresenter presenter;
    REQUIRE(presenter.ready());
    const auto first = rows({row(44U, 101, {1.0f, 1.0f}, 0.5f)});
    present(presenter, layer, first);
    present(presenter, layer, {});
    CHECK(bars(layer).empty());
    present(presenter, layer, first);
    CHECK_EQ(bars(layer).size(), 1U);
#endif
}

TEST_CASE("clear retains package readiness but removes nodes")
{
    requireCombinedCapability();
#if MG_OVERHEAD_HP_RUNTIME
    ax::Node layer;
    OverheadHpPresenter presenter;
    REQUIRE(presenter.ready());
    const auto submitted = rows({row(55U, 101, {5.0f, 6.0f}, 1.0f)});
    present(presenter, layer, submitted);
    presenter.clear();
    CHECK(presenter.ready());
    CHECK(bars(layer).empty());
    present(presenter, layer, submitted);
    CHECK_EQ(bars(layer).size(), 1U);
#endif
}

TEST_CASE("package unavailable World path stays unready and empty")
{
    requireCombinedCapability();
#if MG_OVERHEAD_HP_RUNTIME
    ScopedRejectedRead rejected(std::string(kDescriptorPath), contentFile(kDescriptorPath));
    ax::Node layer;
    OverheadHpPresenter presenter;
    requireNoBars(presenter, layer);
#endif
}

TEST_CASE("presentEvents consumes rows after accepted exact retirement")
{
    requireCombinedCapability();
#if MG_OVERHEAD_HP_RUNTIME
    ax::Node layer;
    OverheadHpPresenter presenter;
    REQUIRE(presenter.ready());
    const auto submitted = rows({row(66U, 101, {6.0f, 6.0f}, 1.0f)});
    present(presenter, layer, submitted);
    CHECK_EQ(nodeCount(layer), 2U);
    presenter.clear();
    CHECK_EQ(nodeCount(layer), 0U);
#endif
}

TEST_CASE("future and wrong-generation events preserve replacement")
{
    requireCombinedCapability();
#if MG_OVERHEAD_HP_RUNTIME
    ax::Node layer;
    OverheadHpPresenter presenter;
    REQUIRE(presenter.ready());
    const auto replacement = rows({row((2U << mugen::Entity::kIndexBits) | 77U, 101, {7.0f, 7.0f}, 1.0f)});
    present(presenter, layer, replacement);
    const auto wrong = rows({row((1U << mugen::Entity::kIndexBits) | 77U, 101, {7.0f, 7.0f}, 0.0f)});
    present(presenter, layer, wrong);
    CHECK_EQ(nodeCount(layer), 2U);
#endif
}

TEST_CASE("both World entry paths and room teardown release safely")
{
    requireCombinedCapability();
#if MG_OVERHEAD_HP_RUNTIME
    ax::Node layer;
    {
        OverheadHpPresenter presenter;
        REQUIRE(presenter.ready());
        const auto submitted = rows({row(88U, 101, {8.0f, 8.0f}, 0.5f)});
        present(presenter, layer, submitted);
        presenter.clear();
        CHECK_EQ(nodeCount(layer), 0U);
    }
    CHECK(fairygui::UIPackage::getByName(std::string(kPackageName)) == nullptr);
#endif
}
}
