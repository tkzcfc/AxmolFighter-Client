#include "FGUIPackageManager.h"

#include "FairyGUI.h"
#include "GCache.h"

#include "mugen/render/spine/MgSpineUtils.h"

#include <cstdint>
#include <limits>
#include <string_view>
#include <utility>

using namespace fairygui;

namespace gameui
{
namespace
{
bool readHeaderString(ax::IFileStream& stream, int64_t& remaining, std::string& value)
{
    // ByteBuffer 默认使用大端无符号短整型表示字节数，构造字符串时遇到零字节会截断。
    uint8_t length[2];
    if (remaining < 2 || stream.read(length, 2) != 2)
        return false;
    remaining -= 2;
    const int count = (length[0] << 8) | length[1];
    if (count == 0 || count > remaining)
        return false;
    value.resize(count);
    remaining -= count;
    return stream.read(value.data(), count) == count && value.find('\0') == std::string::npos;
}

bool canRegisterPackage(const std::string& asset, const std::string& expectedName)
{
    auto stream = ax::FileUtils::getInstance()->openFileStream(asset + ".fui", ax::IFileStream::Mode::READ);
    if (!stream)
        return false;

    // 四字节标记、四字节版本、压缩标记。当前引擎读取标记后直接解析，没有解压步骤。
    constexpr int headerSize = 9;
    char header[headerSize];
    const auto size = stream->size();
    if (size < headerSize || size > std::numeric_limits<int>::max() || stream->read(header, headerSize) != headerSize ||
        std::string_view(header, 4) != "FGUI" || header[8] != 0)
        return false;

    int64_t remaining = size - headerSize;
    std::string id;
    std::string name;
    // 声明后是 20 字节保留区和索引表的段数、偏移宽度标记。
    constexpr int minTailSize = 20 + 2;
    if (!readHeaderString(*stream, remaining, id) || !readHeaderString(*stream, remaining, name) ||
        remaining < minTailSize)
        return false;

    // addPackage 会覆盖同名、同 ID 的全局索引，事后 removePackage 无法还原原包。
    // 引擎也把资源路径放在 ID 表，不能把路径命中当成本次取得的包。
    return name == expectedName && !UIPackage::getById(id) && !UIPackage::getById(asset);
}
}  // namespace

std::string FGUIPackageManager::getPackageName(const std::string& path)
{
    auto pos = path.rfind('/');
    return pos == std::string::npos ? path : path.substr(pos + 1);
}

std::string FGUIPackageManager::deriveSpineAtlas(const std::string& skeletonFile)
{
    auto pos = skeletonFile.find_last_of('.');
    return (pos == std::string::npos ? "" : skeletonFile.substr(0, pos)) + ".atlas";
}

FguiPackageItems FGUIPackageManager::collectPackageItems(fairygui::UIPackage* pkg)
{
    FguiPackageItems items;
    for (auto* item : pkg->getItems())
    {
        if (item->type == PackageItemType::ATLAS)
            items.atlasItems.push_back(item);
        else if (item->type == PackageItemType::SPINE)
            items.spineItems.push_back(item);
    }
    return items;
}

FGUIPackageManager& FGUIPackageManager::getInstance()
{
    static FGUIPackageManager instance;
    return instance;
}

bool FGUIPackageManager::acquire(const std::string& path)
{
    const auto name = getPackageName(path);
    const auto asset = path + "/" + name;
    auto* existing = UIPackage::getByName(name);
    if (auto it = m_refCounts.find(path); it != m_refCounts.end())
    {
        if (!existing || UIPackage::getById(asset) != existing)
            return false;
        ++it->second;
        return true;
    }

    if (name.empty() || existing || !canRegisterPackage(asset, name))
        return false;
    if (!UIPackage::addPackage(asset))
        return false;
    m_refCounts.emplace(path, 1);
    return true;
}

bool FGUIPackageManager::load(const std::vector<std::string>& paths)
{
    for (auto it = paths.begin(); it != paths.end(); ++it)
    {
        if (acquire(*it))
            continue;
        AXLOGE("FGUIPackageManager: failed to load package '{}'", *it);
        while (it != paths.begin())
            unload({*--it});
        return false;
    }
    return true;
}

void FGUIPackageManager::unload(const std::vector<std::string>& paths)
{
    for (const auto& path : paths)
    {
        auto it = m_refCounts.find(path);
        if (it == m_refCounts.end() || it->second <= 0)
            continue;
        --it->second;
        if (it->second == 0)
        {
            const std::string name = getPackageName(path);
            auto* pkg              = UIPackage::getByName(name);

            std::vector<std::string> texturePaths;
            std::vector<std::pair<std::string, std::string>> spines;
            if (pkg)
            {
                auto items = collectPackageItems(pkg);
                for (auto* item : items.atlasItems)
                    texturePaths.push_back(item->file);
                for (auto* item : items.spineItems)
                {
                    std::string atlas = deriveSpineAtlas(item->file);
                    spines.emplace_back(item->file, atlas);
                    for (auto& texturePath : mugen::collectTexturePaths({atlas}))
                        texturePaths.push_back(std::move(texturePath));
                }
            }

            UIPackage::removePackage(name);

            auto* gcache = GCache::getInstance();
            for (const auto& [skel, atlas] : spines)
                gcache->removeSkeletonData(skel, atlas);

            auto* textureCache = ax::Director::getInstance()->getTextureCache();
            for (const auto& texturePath : texturePaths)
                textureCache->removeTextureForKey(texturePath);

            m_refCounts.erase(it);
        }
    }
}

}  // namespace gameui
