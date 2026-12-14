#pragma once

#ifdef RUNTIME_IN_AXMOL

#include "doctest/doctest.h"
#include "FairyGUI.h"
#include "io/VfsFileUtils.h"
#include "2d/FontAtlas.h"
#include "2d/FontAtlasCache.h"
#include "2d/FontFNT.h"
#include "2d/Label.h"
#include "mugen/core/io/FileUtils.h"
#include "mugen/render/LayerRuntimeLoader.h"
#include "mugen/render/battle/WorldPresenter.h"
#include "mugen/render/spine/SpineSkeletonCache.h"
#include "vfs/VirtualFileSystem.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace mugen::test
{

inline std::string_view stripSlash(std::string_view path)
{
    while (!path.empty() && path.front() == '/')
        path.remove_prefix(1);
    return path;
}

// 同时隔离逻辑 IO 与引擎 FileUtils。必须先装合成 UI/字体，再构造 WorldPresenter。
class IsolatedPresentationVfs
{
public:
    IsolatedPresentationVfs() : m_previous(mugen::io::vfs())
    {
        m_backend = std::make_shared<vfs::MemoryBackend>();
        m_mount   = m_fs.mount("/", m_backend);
        auto* files = dynamic_cast<VfsFileUtils*>(ax::FileUtils::getInstance());
        if (files)
        {
            m_engineFs = &files->vfs();
            m_engineMount = m_engineFs->mount("/", m_backend,
                {std::numeric_limits<int>::max(), vfs::MountFlags::Opaque});
        }
        if (ready())
            mugen::io::setVfs(&m_fs);
    }

    ~IsolatedPresentationVfs()
    {
        mugen::io::setVfs(m_previous);
        if (m_engineMount)
            m_engineFs->unmount(m_engineMount);
        if (m_mount)
            m_fs.unmount(m_mount);
    }

    bool ready() const { return m_mount != 0 && m_engineMount != 0; }

    void put(const std::string& path, std::string_view bytes)
    {
        REQUIRE(m_backend->addFile(stripSlash(path), bytes) == vfs::Error::OK);
    }

    void putBytes(const std::string& path, const std::vector<uint8_t>& bytes)
    {
        REQUIRE(m_backend->addFile(stripSlash(path), std::vector<uint8_t>(bytes)) == vfs::Error::OK);
    }

    vfs::MemoryBackend& backend() { return *m_backend; }

private:
    vfs::VirtualFileSystem* m_previous = nullptr;
    vfs::VirtualFileSystem m_fs;
    std::shared_ptr<vfs::MemoryBackend> m_backend;
    vfs::MountId m_mount = 0;
    vfs::VirtualFileSystem* m_engineFs = nullptr;
    vfs::MountId m_engineMount = 0;
};

// 先于缓存和挂载恢复完成真实身体/外观管线，包含拥有者已销毁的晚到通知。
class ScopedPresentationResources
{
public:
    void arm()
    {
        REQUIRE(SpineBody::pendingResourceRequests() == 0);
        m_armed = true;
    }

    void holdFont(ax::FontAtlas& atlas)
    {
        if (std::find(m_fonts.begin(), m_fonts.end(), &atlas) != m_fonts.end())
            return;
        m_fonts.push_back(&atlas);
        atlas.retain();
    }

    // 此处不依赖候选仍存活，也不把经过的时间当作完成证明。
    void quiesce() noexcept
    {
        if (!m_armed)
            return;
        try
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (SpineBody::pendingResourceRequests() != 0)
            {
                if (std::chrono::steady_clock::now() >= deadline)
                {
                    std::fputs("Q06Delivery: resource quiescence deadline exceeded\n", stderr);
                    std::terminate();
                }
                {
                    ax::AutoreleasePool callbacks("Q06Delivery.quiesce");
                    ax::Director::getInstance()->getScheduler()->update(0.0f);
                }
                std::this_thread::yield();
            }
        }
        catch (...)
        {
            std::fputs("Q06Delivery: resource quiescence threw during cleanup\n", stderr);
            std::terminate();
        }
    }

    ~ScopedPresentationResources() noexcept
    {
        if (!m_armed)
            return;
        quiesce();
        SpineSkeletonCache::getInstance()->purgeUnused();
        for (auto* atlas : m_fonts)
        {
            const auto references = atlas->getReferenceCount();
            atlas->release();  // 平衡本守卫的独立引用。
            // 所有 Label 和帧池已销毁；两份引用只剩本守卫和字体缓存。
            if (references == 2)
                ax::FontAtlasCache::releaseFontAtlas(atlas);
        }
        ax::FontFNT::purgeCachedData();
        auto* textures = ax::Director::getInstance()->getTextureCache();
        textures->removeTextureForKey("/mugen/font/q06_delivery.png");
        textures->removeTextureForKey("/mugen/spine/q06_delivery/body.png");
    }

private:
    bool m_armed = false;
    std::vector<ax::FontAtlas*> m_fonts;
};

// FairyGUI 的大端块格式，只写头顶条依赖的真实图集和两个图片项。
class PresentationBytes
{
public:
    void byte(uint8_t value) { m_bytes.push_back(value); }
    void shortInt(uint16_t value)
    {
        byte(static_cast<uint8_t>(value >> 8));
        byte(static_cast<uint8_t>(value));
    }
    void int32(uint32_t value)
    {
        shortInt(static_cast<uint16_t>(value >> 16));
        shortInt(static_cast<uint16_t>(value));
    }
    void string(std::string_view value)
    {
        shortInt(static_cast<uint16_t>(value.size()));
        m_bytes.insert(m_bytes.end(), value.begin(), value.end());
    }
    void append(const std::vector<uint8_t>& bytes) { m_bytes.insert(m_bytes.end(), bytes.begin(), bytes.end()); }
    const std::vector<uint8_t>& bytes() const { return m_bytes; }

private:
    std::vector<uint8_t> m_bytes;
};

inline std::vector<uint8_t> presentationPackage()
{
    constexpr uint16_t empty = 65533;
    const std::array<std::string_view, 6> strings{
        "atlas0", "atlas0.png", "d0tdi", "ui_hud_toudingxuetiao_di", "d1tfl", "ui_hud_toudingxuetiao"};
    std::array<PresentationBytes, 5> blocks;
    blocks[0].shortInt(0);  // 无包依赖。
    blocks[0].shortInt(0);  // 无分支。
    blocks[1].shortInt(3);
    const auto item = [&](fairygui::PackageItemType type, uint16_t id, uint16_t name,
                          uint16_t file, int width, int height) {
        PresentationBytes row;
        row.byte(static_cast<uint8_t>(type));
        row.shortInt(id);
        row.shortInt(name);
        row.shortInt(empty);
        row.shortInt(file);
        row.byte(1);
        row.int32(width);
        row.int32(height);
        if (type == fairygui::PackageItemType::IMAGE)
        {
            row.byte(0);  // 无九宫格。
            row.byte(0);  // 无平滑。
        }
        row.shortInt(empty);
        row.byte(0);
        row.byte(0);
        blocks[1].int32(static_cast<uint32_t>(row.bytes().size()));
        blocks[1].append(row.bytes());
    };
    item(fairygui::PackageItemType::ATLAS, 0, 0, 1, 448, 384);
    item(fairygui::PackageItemType::IMAGE, 2, 3, empty, 74, 8);
    item(fairygui::PackageItemType::IMAGE, 4, 5, empty, 70, 4);
    blocks[2].shortInt(2);
    const auto sprite = [&](uint16_t id, int y, int width, int height) {
        PresentationBytes row;
        row.shortInt(id);
        row.shortInt(0);
        row.int32(98);
        row.int32(y);
        row.int32(width);
        row.int32(height);
        row.byte(0);
        row.byte(0);
        blocks[2].shortInt(static_cast<uint16_t>(row.bytes().size()));
        blocks[2].append(row.bytes());
    };
    sprite(2, 213, 74, 8);
    sprite(4, 223, 70, 4);
    blocks[3].shortInt(0);
    blocks[4].int32(static_cast<uint32_t>(strings.size()));
    for (const auto value : strings)
        blocks[4].string(value);

    PresentationBytes result;
    result.int32(0x46475549);
    result.int32(2);
    result.byte(0);
    result.string("mipzrni9");
    result.string("Screen_Battle");
    for (int index = 0; index < 20; ++index)
        result.byte(0);
    result.byte(static_cast<uint8_t>(blocks.size()));
    result.byte(0);  // 32 位块偏移。
    uint32_t offset = 2 + 4 * static_cast<uint32_t>(blocks.size());
    for (const auto& block : blocks)
    {
        result.int32(offset);
        offset += static_cast<uint32_t>(block.bytes().size());
    }
    for (const auto& block : blocks)
        result.append(block.bytes());
    return result.bytes();
}

// 无外部文件或编码器：PNG + zlib stored blocks，交给真实 Image/Texture2D 解码。
inline std::vector<uint8_t> presentationPng(uint32_t width, uint32_t height)
{
    PresentationBytes png;
    for (const uint8_t value : {137, 80, 78, 71, 13, 10, 26, 10})
        png.byte(value);
    const auto chunk = [&](std::string_view type, const std::vector<uint8_t>& data) {
        png.int32(static_cast<uint32_t>(data.size()));
        uint32_t crc = 0xffffffffu;
        const auto append = [&](uint8_t value) {
            png.byte(value);
            crc ^= value;
            for (int bit = 0; bit < 8; ++bit)
                crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
        };
        for (const auto value : type)
            append(static_cast<uint8_t>(value));
        for (const auto value : data)
            append(value);
        png.int32(crc ^ 0xffffffffu);
    };
    PresentationBytes header;
    header.int32(width);
    header.int32(height);
    for (const uint8_t value : {8, 6, 0, 0, 0})
        header.byte(value);
    chunk("IHDR", header.bytes());
    std::vector<uint8_t> pixels((width * 4 + 1) * height, 255);
    for (uint32_t row = 0; row < height; ++row)
        pixels[row * (width * 4 + 1)] = 0;
    PresentationBytes compressed;
    compressed.byte(0x78);
    compressed.byte(0x01);
    for (size_t start = 0; start < pixels.size();)
    {
        const auto count = static_cast<uint16_t>(std::min<size_t>(65535, pixels.size() - start));
        compressed.byte(start + count == pixels.size() ? 1 : 0);
        for (const uint16_t value : {count, static_cast<uint16_t>(~count)})
        {
            compressed.byte(static_cast<uint8_t>(value));
            compressed.byte(static_cast<uint8_t>(value >> 8));
        }
        compressed.append(std::vector<uint8_t>(pixels.begin() + start, pixels.begin() + start + count));
        start += count;
    }
    uint32_t a = 1, b = 0;
    for (const auto value : pixels)
    {
        a = (a + value) % 65521u;
        b = (b + a) % 65521u;
    }
    compressed.int32((b << 16) | a);
    chunk("IDAT", compressed.bytes());
    chunk("IEND", {});
    return png.bytes();
}

inline bool ensurePresentationGraphics()
{
    auto* director = ax::Director::getInstance();
    if (director->getRenderView())
        return true;
    auto* view = ax::RenderViewImpl::createWithRect("WorldPresenterDelivery", ax::Rect(0, 0, 1136, 640));
    if (!view)
        return false;
    director->setRenderView(view);
    view->setDesignResolutionSize(1136, 640, ResolutionPolicy::SHOW_ALL);
    return true;
}

inline void installPresentationBody(IsolatedPresentationVfs& vfs)
{
    vfs.put("/mugen/spine/q06_delivery/body.json",
        R"({"skeleton":{"hash":"q06-delivery","spine":"3.4.02"},"bones":[{"name":"root"}],"slots":[{"name":"body","bone":"root","attachment":"body"}],"skins":{"default":{"body":{"body":{"width":1,"height":1}}}},"animations":{"idle":{"bones":{"root":{"translate":[{"time":0},{"time":1}]}}},"stand":{},"running":{},"special":{}}})");
}

inline void installPresentationFonts(IsolatedPresentationVfs& vfs)
{
    // 独立纹理键避免复用真实资源缓存。每个字形在共享图集中占一个像素。
    constexpr std::string_view digits = "0123456789";
    constexpr std::string_view words = "BCDEFIMNPRS";
    constexpr auto width = words.size();
    vfs.putBytes("/mugen/font/q06_delivery.png", presentationPng(width, 6));
    ax::AutoreleasePool probes("Q06Delivery.fonts");
    auto install = [&](const std::string& face, std::string_view glyphs, int row) {
        const auto path = "/mugen/font/" + face + ".fnt";
        CAPTURE(path);
        std::string font = "info face=\"" + face +
            "\" size=1 bold=0 italic=0 charset=\"\" unicode=1 stretchH=100 smooth=0 aa=1 padding=0,0,0,0 spacing=0,0\n"
            "common lineHeight=1 base=1 scaleW=" + std::to_string(width) + " scaleH=6 pages=1 packed=0\n"
            "page id=0 file=\"q06_delivery.png\"\nchars count=" + std::to_string(glyphs.size()) + "\n";
        for (size_t x = 0; x < glyphs.size(); ++x)
            font += "char id=" + std::to_string(glyphs[x]) + " x=" + std::to_string(x) + " y=" + std::to_string(row) +
                    " width=1 height=1 xoffset=0 yoffset=0 xadvance=1 page=0 chnl=15\n";
        vfs.put(path, font);

        auto* label = ax::Label::createWithBMFont(path, glyphs);
        REQUIRE(label);
        auto* atlas = label->getFontAtlas();
        REQUIRE(atlas);
        for (char ch : glyphs)
        {
            CAPTURE(ch);
            ax::FontLetterDefinition definition{};
            REQUIRE(atlas->getLetterDefinitionForChar(ch, definition));
            REQUIRE(definition.validDefinition);
        }
    };
    install("hurt_normal", digits, 0);
    install("hurt_hero", digits, 1);
    install("hurt_crit", digits, 2);
    install("hurt_extra", digits, 3);
    install("hurt_gold", digits, 4);
    install("hurt_word", words, 5);
}

inline void installPresentationResources(IsolatedPresentationVfs& vfs)
{
    REQUIRE(vfs.ready());
    // 已有同名包会掩盖合成依赖并污染进程包引用，必须明确失败。
    REQUIRE(fairygui::UIPackage::getByName("Screen_Battle") == nullptr);
    vfs.putBytes("/UI/Screen_Battle/Screen_Battle.fui", presentationPackage());
    vfs.putBytes("/UI/Screen_Battle/Screen_Battle_atlas0.png", presentationPng(448, 384));
    installPresentationFonts(vfs);
    installPresentationBody(vfs);
    vfs.put("/mugen/spine/q06_delivery/body.atlas",
        "body.png\nsize: 1,1\nformat: RGBA8888\nfilter: Nearest,Nearest\nrepeat: none\n"
        "body\n  rotate: false\n  xy: 0,0\n  size: 1,1\n  orig: 1,1\n  offset: 0,0\n  index: -1\n");
    vfs.putBytes("/mugen/spine/q06_delivery/body.png", presentationPng(1, 1));
}

template <class Predicate>
inline void finishPresentationLoads(Predicate ready)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!ready())
    {
        REQUIRE_MESSAGE(std::chrono::steady_clock::now() < deadline, "Synthetic presentation load deadline exceeded");
        {
            ax::AutoreleasePool callbacks("Q06Delivery.callbacks");
            ax::Director::getInstance()->getScheduler()->update(0.0f);
        }
        std::this_thread::yield();
    }
}

inline ax::Node* presentationBody(ax::Node& root)
{
    for (auto* child : root.getChildren())
    {
        if (dynamic_cast<Avatar*>(child))
            return child;
        if (auto* nested = presentationBody(*child))
            return nested;
    }
    return nullptr;
}

inline std::string layerJson(std::string_view name, int width, int height)
{
    std::string json = "{\"root\":{\"name\":\"";
    json += name;
    json += "\",\"size\":{\"width\":";
    json += std::to_string(width);
    json += ",\"height\":";
    json += std::to_string(height);
    json += "},\"children\":[{\"type\":\"Node\",\"name\":\"entity\"}]}}";
    return json;
}

inline ax::ParallaxNode* publishedMapNode(ax::Node& root)
{
    auto* world = root.getChildByName("world");
    if (!world)
        return nullptr;
    ax::ParallaxNode* map = nullptr;
    for (auto* child : world->getChildren())
    {
        auto* candidate = dynamic_cast<ax::ParallaxNode*>(child);
        if (candidate && LayerRuntimeLoader::findLayer(*candidate, "entity"))
        {
            if (map)
                return nullptr;
            map = candidate;
        }
    }
    return map;
}

}  // namespace mugen::test

#endif
