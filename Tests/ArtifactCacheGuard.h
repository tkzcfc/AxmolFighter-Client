#pragma once

#include "doctest/doctest.h"
#include "ui/input/ArtifactLoadoutStore.h"

#include <cstdlib>
#include <filesystem>

namespace gameui::test
{
class ArtifactCacheGuard final
{
public:
    explicit ArtifactCacheGuard(int64_t characterId)
    {
        namespace fs = std::filesystem;
        const auto* root = std::getenv("AXMOL_TEST_WRITABLE_ROOT");
        REQUIRE(root);
        const auto base = fs::u8path(root);
        REQUIRE(base.is_absolute());
        REQUIRE(fs::is_directory(base));
        m_path = fs::u8path(artifactCachePath(characterId));
        REQUIRE(m_path.is_absolute());
        REQUIRE(fs::equivalent(m_path.parent_path(), base));
        const auto status = fs::symlink_status(m_path);
        if (fs::exists(status))
        {
            REQUIRE(fs::is_regular_file(status));
            m_backup = m_path;
            m_backup += ".test-original";
            REQUIRE_FALSE(fs::exists(fs::symlink_status(m_backup)));
            fs::rename(m_path, m_backup);
        }
    }

    ArtifactCacheGuard(const ArtifactCacheGuard&) = delete;
    ArtifactCacheGuard& operator=(const ArtifactCacheGuard&) = delete;

    ~ArtifactCacheGuard()
    {
        std::error_code error;
        std::filesystem::remove(m_path, error);
        if (!error && !m_backup.empty())
            std::filesystem::rename(m_backup, m_path, error);
        CHECK_FALSE(error);
    }

    // 目录占住本角色的文件名，原子替换也会失败，不影响同目录的其他角色。
    void blockWrite()
    {
        std::filesystem::remove(m_path);
        REQUIRE(std::filesystem::create_directory(m_path));
    }

    void unblockWrite() { REQUIRE(std::filesystem::remove(m_path)); }

private:
    std::filesystem::path m_path;
    std::filesystem::path m_backup;
};
}  // namespace gameui::test
