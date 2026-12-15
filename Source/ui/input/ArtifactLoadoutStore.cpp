#include "ui/input/ArtifactLoadoutStore.h"

#include "axmol.h"

#include <chrono>
#include <cstdio>
#include <filesystem>

namespace gameui
{
namespace fs = std::filesystem;

std::string artifactCachePath(int64_t characterId)
{
    std::string error;
    const auto key = artifactSlotsStorageKey(characterId, error);
    if (!key)
    {
        AXLOGE("ArtifactLoadoutStore: {}", error);
        return {};
    }
    // VFS 的 /user/ 是虚拟挂载点，原生文件操作必须使用真实目录。
    auto root = ax::FileUtils::getInstance()->getNativeWritableAbsolutePath();
    if (!fs::u8path(root).is_absolute())
    {
        AXLOGE("ArtifactLoadoutStore: invalid native writable directory");
        return {};
    }
    if (root.back() != '/' && root.back() != fs::path::preferred_separator)
        root += '/';
    return root + *key;
}

std::optional<std::vector<mugen::sim::ArtifactSlotSetup>> loadArtifactSlotsForCharacter(int64_t characterId)
{
    const auto path = artifactCachePath(characterId);
    if (path.empty())
        return std::nullopt;
    const auto native = fs::u8path(path);
    std::error_code ec;
    const auto status = fs::symlink_status(native, ec);
    if (status.type() == fs::file_type::not_found && (!ec || ec == std::errc::no_such_file_or_directory))
        return std::vector<mugen::sim::ArtifactSlotSetup>{};
    if (ec || !fs::is_regular_file(status))
    {
        AXLOGE("ArtifactLoadoutStore: cannot access cache file {} (error {})", path, ec.value());
        return std::nullopt;
    }

    // 两槽规范文本远小于缓冲区；必须读到 EOF，不能把损坏文件的前缀当成完整值。
#ifdef _WIN32
    auto* input = _wfopen(native.c_str(), L"rb");
#else
    auto* input = std::fopen(native.c_str(), "rb");
#endif
    if (!input)
    {
        AXLOGE("ArtifactLoadoutStore: cannot open cache file {}", path);
        return std::nullopt;
    }
    char text[128];
    const auto count = std::fread(text, 1, sizeof(text), input);
    const bool complete = std::feof(input) && !std::ferror(input);
    if (std::fclose(input) != 0 || !complete)
    {
        AXLOGE("ArtifactLoadoutStore: unreadable or oversized cache file {}", path);
        return std::nullopt;
    }
    std::string error;
    const auto slots = decodeArtifactSlotsText({text, count}, error);
    if (!slots)
        AXLOGE("ArtifactLoadoutStore: rejected stored artifact slots for {}: {}", characterId, error);
    return slots;
}

bool saveArtifactSlotsForCharacter(int64_t characterId, const std::vector<mugen::sim::ArtifactSlotSetup>& slots)
{
    const auto path = artifactCachePath(characterId);
    if (path.empty())
        return false;
    std::string error;
    const auto text = encodeArtifactSlots(slots, error);
    if (!text)
    {
        AXLOGE("ArtifactLoadoutStore: cannot save artifact slots: {}", error);
        return false;
    }
    const auto target = fs::u8path(path);
    auto temp = target;
    temp += ".tmp." + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
#ifdef _WIN32
    auto* output = _wfopen(temp.c_str(), L"wbx");
#else
    auto* output = std::fopen(temp.c_str(), "wbx");
#endif
    if (!output)
    {
        AXLOGE("ArtifactLoadoutStore: cannot create temporary file for {}", path);
        return false;
    }
    const bool written = std::fwrite(text->data(), 1, text->size(), output) == text->size() && !std::ferror(output);
    const bool closed = std::fclose(output) == 0;
    std::error_code ec;
    if (written && closed)
    {
        // 同目录 rename 直接替换；先删除旧文件会让替换失败丢失原值。
        fs::rename(temp, target, ec);
        if (!ec)
            return true;
        AXLOGE("ArtifactLoadoutStore: cannot replace {} (error {})", path, ec.value());
    }
    else
        AXLOGE("ArtifactLoadoutStore: cannot write or close temporary file for {}", path);
    fs::remove(temp, ec);
    if (ec)
        AXLOGE("ArtifactLoadoutStore: cannot remove temporary file for {} (error {})", path, ec.value());
    return false;
}
}  // namespace gameui
