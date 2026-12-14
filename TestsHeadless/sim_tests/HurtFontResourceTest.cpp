#include "doctest.h"

#include "../support/ContentVfs.h"
#include "vfs/Error.h"
#include "vfs/VirtualFileSystem.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace
{
struct Glyph
{
    int id     = 0;
    int x      = 0;
    int y      = 0;
    int width  = 0;
    int height = 0;
    int advance = 0;
    int page   = 0;
};

struct FontFace
{
    std::string atlasPath;
    int scaleW      = 0;
    int scaleH      = 0;
    int pages       = 0;
    int lineHeight  = 0;
    int glyphCount  = -1;
    std::vector<Glyph> glyphs;
};

std::optional<int> fieldInt(const std::string& line, std::string_view key)
{
    const std::string pat = std::string(key) + "=";
    const auto pos        = line.find(pat);
    if (pos == std::string::npos)
        return std::nullopt;
    int value = 0;
    if (std::sscanf(line.c_str() + pos + pat.size(), "%d", &value) != 1)
        return std::nullopt;
    return value;
}

std::optional<std::string> fieldQuoted(std::string_view line, std::string_view key)
{
    const std::string pat = std::string(key) + "=\"";
    const auto pos        = line.find(pat);
    if (pos == std::string_view::npos)
        return std::nullopt;
    const auto start = pos + pat.size();
    const auto end   = line.find('"', start);
    if (end == std::string_view::npos)
        return std::nullopt;
    return std::string(line.substr(start, end - start));
}

std::string atlasPath(std::string_view fntPath, std::string_view pageFile)
{
    const auto slash = fntPath.rfind('/');
    const std::string dir =
        slash == std::string_view::npos ? std::string{} : std::string(fntPath.substr(0, slash + 1));
    return dir + std::string(pageFile);
}

bool pngSize(const std::vector<uint8_t>& bytes, uint32_t& width, uint32_t& height, uint8_t& bitDepth,
             uint8_t& colorType)
{
    static constexpr uint8_t kSig[] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (bytes.size() < 26 || std::memcmp(bytes.data(), kSig, 8) != 0)
        return false;
    auto be32 = [&](size_t offset) -> uint32_t {
        return (uint32_t(bytes[offset]) << 24) | (uint32_t(bytes[offset + 1]) << 16) |
               (uint32_t(bytes[offset + 2]) << 8) | uint32_t(bytes[offset + 3]);
    };
    if (be32(8) < 13 || bytes[12] != 'I' || bytes[13] != 'H' || bytes[14] != 'D' || bytes[15] != 'R')
        return false;
    width     = be32(16);
    height    = be32(20);
    bitDepth  = bytes[24];
    colorType = bytes[25];
    return width > 0 && height > 0;
}

FontFace parseFace(const std::string& fntPath, const std::string& text)
{
    FontFace face;
    std::string_view rest = text;
    while (!rest.empty())
    {
        const auto nl = rest.find('\n');
        std::string line(rest.substr(0, nl == std::string_view::npos ? rest.size() : nl));
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.starts_with("common lineHeight"))
        {
            face.lineHeight = fieldInt(line, "lineHeight").value_or(0);
            face.scaleW     = fieldInt(line, "scaleW").value_or(0);
            face.scaleH     = fieldInt(line, "scaleH").value_or(0);
            face.pages      = fieldInt(line, "pages").value_or(0);
        }
        else if (line.starts_with("page id"))
        {
            REQUIRE(face.atlasPath.empty());
            REQUIRE(fieldInt(line, "id").value_or(-1) == 0);
            const auto pageFile = fieldQuoted(line, "file");
            REQUIRE(pageFile.has_value());
            REQUIRE_FALSE(pageFile->empty());
            face.atlasPath = atlasPath(fntPath, *pageFile);
        }
        else if (line.starts_with("chars "))
        {
            REQUIRE(face.glyphCount == -1);
            face.glyphCount = fieldInt(line, "count").value_or(-1);
            REQUIRE(face.glyphCount > 0);
        }
        else if (line.starts_with("char "))
        {
            Glyph glyph;
            glyph.id     = fieldInt(line, "id").value_or(-1);
            glyph.x      = fieldInt(line, "x").value_or(-1);
            glyph.y      = fieldInt(line, "y").value_or(-1);
            glyph.width  = fieldInt(line, "width").value_or(-1);
            glyph.height = fieldInt(line, "height").value_or(-1);
            glyph.advance = fieldInt(line, "xadvance").value_or(-1);
            glyph.page   = fieldInt(line, "page").value_or(-1);
            face.glyphs.push_back(glyph);
        }
        if (nl == std::string_view::npos)
            break;
        rest.remove_prefix(nl + 1);
    }
    return face;
}
}  // namespace

TEST_CASE("hurt BMFont faces have atlas pages and required glyphs")
{
    REQUIRE(mugen::test::ensureContentVfs());
    auto* fs = mugen::io::vfs();
    REQUIRE(fs != nullptr);

    struct Contract
    {
        std::string path;
        std::string glyphs;
    };
    // Paths and required glyphs must match HurtNumber.cpp / Content/mugen/font/README.md.
    // Atlas size is the current shared.png IHDR / common scaleW,scaleH.
    constexpr uint32_t kAtlasWidth  = 468;
    constexpr uint32_t kAtlasHeight = 317;
    const Contract kFaces[] = {
        {"/mugen/font/hurt_normal.fnt", "0123456789"},
        {"/mugen/font/hurt_hero.fnt", "0123456789"},
        {"/mugen/font/hurt_crit.fnt", "0123456789"},
        {"/mugen/font/hurt_extra.fnt", "0123456789"},
        {"/mugen/font/hurt_gold.fnt", "0123456789"},
        {"/mugen/font/hurt_word.fnt", "BCDEFIMNPRS"},
    };

    for (const auto& contract : kFaces)
    {
        CAPTURE(contract.path);
        REQUIRE(fs->isFile(contract.path));
        std::string text;
        REQUIRE(fs->readFile(contract.path, text) == vfs::Error::OK);
        REQUIRE_FALSE(text.empty());
        REQUIRE_FALSE(text.starts_with("BMF"));
        REQUIRE(text.starts_with("info face"));

        const FontFace face = parseFace(contract.path, text);
        REQUIRE(face.lineHeight > 0);
        REQUIRE(face.pages == 1);
        REQUIRE(face.scaleW > 0);
        REQUIRE(face.scaleH > 0);
        REQUIRE(face.atlasPath == "/mugen/font/shared.png");
        REQUIRE(face.glyphCount == static_cast<int>(contract.glyphs.size()));
        REQUIRE(face.glyphs.size() == contract.glyphs.size());
        REQUIRE(fs->isFile(face.atlasPath));

        std::vector<uint8_t> png;
        REQUIRE(fs->readFile(face.atlasPath, png) == vfs::Error::OK);
        uint32_t pngW = 0;
        uint32_t pngH = 0;
        uint8_t bitDepth = 0;
        uint8_t colorType = 0;
        REQUIRE(pngSize(png, pngW, pngH, bitDepth, colorType));
        CHECK(pngW == kAtlasWidth);
        CHECK(pngH == kAtlasHeight);
        CHECK(face.scaleW == static_cast<int>(kAtlasWidth));
        CHECK(face.scaleH == static_cast<int>(kAtlasHeight));
        CHECK(static_cast<int>(pngW) == face.scaleW);
        CHECK(static_cast<int>(pngH) == face.scaleH);
        CHECK(bitDepth == 8);
        CHECK((colorType == 2 || colorType == 6));

        std::unordered_set<int> present;
        for (const auto& glyph : face.glyphs)
        {
            CHECK(glyph.id >= 0);
            CHECK(glyph.page == 0);
            CHECK(glyph.x >= 0);
            CHECK(glyph.y >= 0);
            CHECK(glyph.width > 0);
            CHECK(glyph.height > 0);
            CHECK(glyph.advance > 0);
            CHECK(glyph.x + glyph.width <= face.scaleW);
            CHECK(glyph.y + glyph.height <= face.scaleH);
            CHECK(present.insert(glyph.id).second);
        }
        for (unsigned char ch : std::string_view(contract.glyphs))
        {
            CAPTURE(ch);
            REQUIRE(present.contains(static_cast<int>(ch)));
        }
    }
}
