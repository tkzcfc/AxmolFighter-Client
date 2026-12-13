#include "doctest.h"
#include "../support/ContentVfs.h"
#include "mugen/conf/LayerLoader.h"
#include "mugen/core/io/FileUtils.h"
#include "vfs/VirtualFileSystem.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

namespace
{
// 临时原生挂载与全局 VFS 指针在用例结束时一并还原。
class LogicalLayerFixture
{
public:
    LogicalLayerFixture() : m_previous(mugen::io::vfs())
    {
        m_directory = std::filesystem::temp_directory_path() /
                      ("mugen-logical-layer-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::error_code error;
        m_created = std::filesystem::create_directory(m_directory, error);
        if (m_created)
            m_mount = m_fs.mountNative("/", m_directory.string());
        if (m_mount)
            mugen::io::setVfs(&m_fs);
    }

    ~LogicalLayerFixture()
    {
        if (m_mount)
        {
            mugen::io::setVfs(m_previous);
            m_fs.unmount(m_mount);
        }
        std::error_code error;
        if (m_created)
            std::filesystem::remove_all(m_directory, error);
    }

    bool ready() const { return m_mount != 0; }

    mugen::LayerLoadResult load(const std::string& bytes)
    {
        std::ofstream file(m_directory / "fixture.layer", std::ios::binary | std::ios::trunc);
        file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        file.close();
        REQUIRE(file.good());
        return mugen::LayerLoader::load("/fixture.layer");
    }

private:
    vfs::VirtualFileSystem* m_previous;
    vfs::VirtualFileSystem m_fs;
    std::filesystem::path m_directory;
    vfs::MountId m_mount = 0;
    bool m_created = false;
};

void checkDefault(const mugen::LayerLoadResult& result)
{
    CHECK(result.size.x == 0);
    CHECK(result.size.y == 0);
    CHECK(result.soundId == 0);
    CHECK(result.moveRanges.empty());
}
}  // namespace

TEST_CASE("LayerDocument logical failures retain default results")
{
    REQUIRE(mugen::test::ensureContentVfs());
    LogicalLayerFixture fixture;
    REQUIRE(fixture.ready());
    const auto missing = mugen::LayerLoader::load("/missing.layer");
    checkDefault(missing);
    CHECK(missing.status == mugen::LayerLoadStatus::ReadFailure);
    for (const std::string bytes : {"", "{", "7", "[]", "{}", "{\"root\":null}",
                                    "{\"root\":7}", "{\"root\":[]}"})
    {
        CAPTURE(bytes);
        const auto result = fixture.load(bytes);
        checkDefault(result);
        const auto expected = bytes.empty() ? mugen::LayerLoadStatus::ReadFailure :
                              bytes == "{" ? mugen::LayerLoadStatus::ParseFailure : mugen::LayerLoadStatus::InvalidRoot;
        CHECK(result.status == expected);
    }
}

TEST_CASE("LayerDocument logical empty roots and missing sizes retain defaults")
{
    REQUIRE(mugen::test::ensureContentVfs());
    LogicalLayerFixture fixture;
    REQUIRE(fixture.ready());
    const auto empty = fixture.load(R"({"root":{}})");
    checkDefault(empty);
    CHECK(empty.status == mugen::LayerLoadStatus::Success);
    checkDefault(fixture.load(R"({"root":{"size":{}}})"));
    checkDefault(fixture.load(R"({"root":{"size":null}})"));
    const auto missingSize = fixture.load(R"({"root":{"children":[
        {"type":"Object","name":"meta","object":{"properties":[{"key":"soundId","value":19}]}}
    ]}})");
    CHECK(missingSize.size.x == 0);
    CHECK(missingSize.size.y == 0);
    CHECK(missingSize.soundId == 19);
    CHECK(missingSize.moveRanges.empty());
    const auto valid = fixture.load(R"({"root":{"size":{"width":80,"height":60}}})");
    CHECK(valid.status == mugen::LayerLoadStatus::Success);
    CHECK(valid.size.x == 80);
    CHECK(valid.size.y == 60);
    CHECK(valid.moveRanges.empty());
    CHECK(valid.soundId == 0);
}

TEST_CASE("LayerDocument logical rounding ranges and first metadata remain ordered")
{
    REQUIRE(mugen::test::ensureContentVfs());
    using namespace mugen;
    LogicalLayerFixture fixture;
    REQUIRE(fixture.ready());
    const auto result = fixture.load(R"({"root":{"size":{"width":10.5,"height":-2.5},"children":[
        null,{"type":"Node","name":"meta"},
        {"type":"Object","name":"other","object":{"properties":[
            {"key":"kind","value":"meta"},{"key":"soundId","value":-3.5}]}},
        {"type":"Object","name":"meta","object":{"properties":[{"key":"soundId","value":99}]}}
    ]},"plugins":{"shape":{"shapes":[
        {"name":"range-first","position":{"x":10.5,"y":-10.5},"size":{"width":5,"height":7}},
        {"name":"authored","size":{"width":3,"height":1},"properties":[{"key":"kind","value":"moveRange"}]},
        {"name":"range-empty","size":{"width":0,"height":4}},
        {"name":"unrelated","size":{"width":9,"height":9}}
    ]}}})");
    CHECK(result.size.x == 11);
    CHECK(result.status == LayerLoadStatus::Success);
    CHECK(result.size.y == -3);
    CHECK(result.soundId == -4);
    REQUIRE(result.moveRanges.size() == 2);
    CHECK(result.moveRanges[0].x == Fixed::ratio(17, 2));
    CHECK(result.moveRanges[0].y == Fixed::ratio(-29, 2));
    CHECK(result.moveRanges[0].width == Fixed::fromInt(5));
    CHECK(result.moveRanges[0].height == Fixed::fromInt(7));
    CHECK(result.moveRanges[1].x == Fixed::ratio(-3, 2));
    CHECK(result.moveRanges[1].y == Fixed::ratio(-1, 2));
    const auto firstWithoutSound = fixture.load(R"({"root":{"children":[
        {"type":"Object","name":"meta"},
        {"type":"Object","name":"meta","object":{"properties":[{"key":"soundId","value":99}]}}
    ]}})");
    CHECK(firstWithoutSound.soundId == 0);
}

TEST_CASE("LayerDocument logical parsing retains trailing and embedded NUL behavior")
{
    REQUIRE(mugen::test::ensureContentVfs());
    LogicalLayerFixture fixture;
    REQUIRE(fixture.ready());
    const std::string valid = R"({"root":{"size":{"width":17,"height":23}}})";
    const auto trailing = fixture.load(valid + " trailing");
    checkDefault(trailing);
    CHECK(trailing.status == mugen::LayerLoadStatus::ParseFailure);
    const auto whitespace = fixture.load(valid + " \n\t");
    CHECK(whitespace.size.x == 17);
    CHECK(whitespace.size.y == 23);
    const auto embeddedNul = fixture.load(valid + std::string(1, '\0') + " trailing");
    CHECK(embeddedNul.status == mugen::LayerLoadStatus::Success);
    CHECK(embeddedNul.size.x == 17);
    CHECK(embeddedNul.size.y == 23);
}
