#include "OverheadHpPresenter.h"

#ifdef RUNTIME_IN_AXMOL

#    include "FairyGUI.h"
#    include "ui/core/FGUIPackageManager.h"

#    include <cmath>
#    include <string_view>
#    include <utility>

NS_MG_BEGIN

namespace
{
// 独立持有的包路径；与 HUD 的持有互不依赖。
constexpr std::string_view kPackagePath = "UI/Screen_Battle";
// 预期包名。
constexpr std::string_view kPackageName = "Screen_Battle";
// 预期包 ID。
constexpr std::string_view kPackageId = "mipzrni9";
// 图集项名与导出的图集文件名。
constexpr std::string_view kAtlasItemName = "atlas0";
constexpr std::string_view kAtlasFileName = "Screen_Battle_atlas0.png";
// 图集内容尺寸。
constexpr int32_t kAtlasWidth = 448;
constexpr int32_t kAtlasHeight = 384;

// 比较像素矩形，容忍浮点表示误差。
bool sameRect(const ax::Rect& actual, const ax::Rect& expected)
{
    return std::fabs(actual.origin.x - expected.origin.x) < 0.5f &&
           std::fabs(actual.origin.y - expected.origin.y) < 0.5f &&
           std::fabs(actual.size.width - expected.size.width) < 0.5f &&
           std::fabs(actual.size.height - expected.size.height) < 0.5f;
}

// 取路径末段，用于核对图集导出文件名。
std::string_view fileName(std::string_view path)
{
    const auto slash = path.find_last_of('/');
    return slash == std::string_view::npos ? path : path.substr(slash + 1);
}
}  // namespace

OverheadHpPresenter::OverheadHpPresenter()
{
    gameui::FGUIPackageManager::getInstance().load({std::string(kPackagePath)});
    // load 是 void 且失败也会登记引用，因此无论校验结果都必须平衡释放。
    m_holdsPackage = true;
    m_ready        = validatePackage();
}

OverheadHpPresenter::~OverheadHpPresenter()
{
    // 先把血条及其借用的 SpriteFrame 从实体层摘除，再释放包引用。
    clear();
    if (m_holdsPackage)
    {
        gameui::FGUIPackageManager::getInstance().unload({std::string(kPackagePath)});
        m_holdsPackage = false;
    }
}

bool OverheadHpPresenter::validatePackage()
{
    auto* package = fairygui::UIPackage::getByName(std::string(kPackageName));
    if (!package)
    {
        MG_LOG_E("OverheadHpPresenter: FairyGUI package '{}' is unavailable from '{}'", kPackageName, kPackagePath);
        return false;
    }
    if (package->getId() != kPackageId)
    {
        MG_LOG_E("OverheadHpPresenter: package '{}' has id '{}', expected '{}'", kPackageName, package->getId(),
                 kPackageId);
        return false;
    }

    auto* atlas = package->getItem(std::string(kAtlasItemName));
    if (!atlas || atlas->type != fairygui::PackageItemType::ATLAS)
    {
        MG_LOG_E("OverheadHpPresenter: package '{}' is missing atlas item '{}' in '{}'", kPackageName,
                 kAtlasItemName, kPackagePath);
        return false;
    }
    package->getItemAsset(atlas);
    if (!atlas->texture || atlas->texture == fairygui::UIPackage::getEmptyTexture())
    {
        MG_LOG_E("OverheadHpPresenter: atlas '{}' in '{}' is a placeholder or failed to load", kAtlasFileName,
                 kPackagePath);
        return false;
    }
    if (atlas->width != kAtlasWidth || atlas->height != kAtlasHeight)
    {
        MG_LOG_E("OverheadHpPresenter: atlas '{}' has {}x{}, expected {}x{}", kAtlasFileName, atlas->width,
                 atlas->height, kAtlasWidth, kAtlasHeight);
        return false;
    }
    if (fileName(atlas->file) != kAtlasFileName)
    {
        MG_LOG_E("OverheadHpPresenter: atlas file '{}' does not match expected '{}'", atlas->file, kAtlasFileName);
        return false;
    }

    m_backgroundFrame = validateImageItem(*package, "d0tdi", "ui_hud_toudingxuetiao_di", 74, 8,
                                          ax::Rect(98, 213, 74, 8), atlas->texture);
    if (!m_backgroundFrame)
        return false;
    m_fillFrame = validateImageItem(*package, "d1tfl", "ui_hud_toudingxuetiao", 70, 4,
                                    ax::Rect(98, 223, 70, 4), atlas->texture);
    return m_fillFrame != nullptr;
}

ax::SpriteFrame* OverheadHpPresenter::validateImageItem(fairygui::UIPackage& package, const char* itemId,
                                                        const char* itemName, int32_t width, int32_t height,
                                                        const ax::Rect& expectedRect, ax::Texture2D* atlasTexture)
{
    auto* item = package.getItem(itemId);
    if (!item)
    {
        MG_LOG_E("OverheadHpPresenter: package '{}' is missing image item '{}' in '{}'", kPackageName, itemId,
                 kPackagePath);
        return nullptr;
    }
    if (item->type != fairygui::PackageItemType::IMAGE)
    {
        MG_LOG_E("OverheadHpPresenter: item '{}' in '{}' is not an image", itemId, kPackagePath);
        return nullptr;
    }
    package.getItemAsset(item);
    if (item->name != itemName)
    {
        MG_LOG_E("OverheadHpPresenter: image item '{}' has name '{}', expected '{}'", itemId, item->name, itemName);
        return nullptr;
    }
    if (item->width != width || item->height != height)
    {
        MG_LOG_E("OverheadHpPresenter: image item '{}' has {}x{}, expected {}x{}", itemId, item->width, item->height,
                 width, height);
        return nullptr;
    }
    auto* frame = item->spriteFrame;
    if (!frame)
    {
        MG_LOG_E("OverheadHpPresenter: image item '{}' in '{}' has no SpriteFrame", itemId, kPackagePath);
        return nullptr;
    }
    if (!frame->getTexture() || frame->getTexture() == fairygui::UIPackage::getEmptyTexture() ||
        frame->getTexture() != atlasTexture)
    {
        MG_LOG_E("OverheadHpPresenter: image item '{}' in '{}' uses a placeholder or foreign atlas texture", itemId,
                 kPackagePath);
        return nullptr;
    }
    if (!sameRect(frame->getRectInPixels(), expectedRect))
    {
        const auto& rect = frame->getRectInPixels();
        MG_LOG_E("OverheadHpPresenter: image item '{}' frame rect is ({}, {}, {}, {}), expected ({}, {}, {}, {})",
                 itemId, rect.origin.x, rect.origin.y, rect.size.width, rect.size.height, expectedRect.origin.x,
                 expectedRect.origin.y, expectedRect.size.width, expectedRect.size.height);
        return nullptr;
    }
    return frame;
}

void OverheadHpPresenter::present(std::span<const OverheadHpRow> rows, ax::Node& entityLayer)
{
    if (!m_ready)
        return;

    // 按完整代际 Entity 加 configId 保留匹配血条，其余全部重建。
    std::vector<Bar> next;
    next.reserve(rows.size());
    std::vector<bool> retained(m_bars.size(), false);
    for (const auto& row : rows)
    {
        size_t found = m_bars.size();
        for (size_t index = 0; index < m_bars.size(); ++index)
        {
            const auto& bar = m_bars[index];
            if (!retained[index] && bar.entity == row.entity && bar.configId == row.configId)
            {
                found = index;
                break;
            }
        }
        if (found != m_bars.size())
        {
            retained[found] = true;
            Bar bar         = m_bars[found];
            applyRow(bar, row);
            next.push_back(bar);
        }
        else
        {
            next.push_back(createBar(row, entityLayer));
        }
    }

    // 未在本次集合中出现的旧血条必须移除，避免残留。
    for (size_t index = 0; index < m_bars.size(); ++index)
        if (!retained[index])
            destroyBar(m_bars[index]);
    m_bars = std::move(next);
}

void OverheadHpPresenter::clear()
{
    for (auto& bar : m_bars)
        destroyBar(bar);
    m_bars.clear();
}

OverheadHpPresenter::Bar OverheadHpPresenter::createBar(const OverheadHpRow& row, ax::Node& entityLayer)
{
    Bar bar;
    bar.entity   = row.entity;
    bar.configId = row.configId;

    bar.background = ax::Sprite::createWithSpriteFrame(m_backgroundFrame);
    bar.background->setAnchorPoint(ax::Vec2(0.5f, 0.5f));
    bar.background->setPosition(row.anchor);
    entityLayer.addChild(bar.background);

    // 填充按两侧尺寸居中留出等量内缩；锚点保持在左缘，比例缩放时向右伸展。
    bar.fill = ax::Sprite::createWithSpriteFrame(m_fillFrame);
    bar.fill->setAnchorPoint(ax::Vec2(0.0f, 0.5f));
    const auto& backgroundSize = bar.background->getContentSize();
    const auto& fillSize       = bar.fill->getContentSize();
    bar.fill->setPosition(ax::Vec2((backgroundSize.width - fillSize.width) * 0.5f,
                                   backgroundSize.height * 0.5f));
    bar.fill->setScaleX(row.hpRatio);
    bar.background->addChild(bar.fill);
    return bar;
}

void OverheadHpPresenter::destroyBar(Bar& bar)
{
    if (bar.fill)
    {
        bar.fill->removeFromParent();
        bar.fill = nullptr;
    }
    if (bar.background)
    {
        bar.background->removeFromParent();
        bar.background = nullptr;
    }
}

void OverheadHpPresenter::applyRow(Bar& bar, const OverheadHpRow& row) const
{
    bar.entity   = row.entity;
    bar.configId = row.configId;
    bar.background->setPosition(row.anchor);
    bar.fill->setScaleX(row.hpRatio);
}

NS_MG_END

#endif  // RUNTIME_IN_AXMOL
