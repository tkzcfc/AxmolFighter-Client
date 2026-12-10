#include "ui/battle/BattleTextPresentation.h"

#include "FairyGUI.h"
#include "display/FUISprite.h"
#include "mugen/sim/present/PresentationEvent.h"
#include "ui/battle/ContentTextStore.h"
#include "ui/battle/FightTipTextStore.h"
#include "ui/battle/SceneNameTextStore.h"

#include <array>
#include <cmath>
#include <deque>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include <ft2build.h>
#include FT_FREETYPE_H

namespace gameui
{
namespace
{
using namespace fairygui;

constexpr auto kFightPath = "/UI/fight_tips.json";
constexpr auto kScenePath = "/UI/scene_names.json";
constexpr auto kContentPath = "/UI/content_text.json";

// 编辑器的 TTF 资源引用发布为字体别名，由应用绑定到既有字体文件。
struct FontBinding
{
    const char* face;
    const char* path;
};

constexpr FontBinding kNormalFont{"font-normal", "fonts/font-normal.ttf"};
constexpr FontBinding kTitleFont{"font-title", "fonts/font-title.ttf"};
constexpr double kTipFade = 0.2;

// 显示支持与存储层的任意有符号类型码分开。
enum class TipKind
{
    Small,
    Large,
};

enum class TipPhase
{
    FadeIn,
    Hold,
    FadeOut,
};

// 完整副本让排队期间不持有存储查询返回的借用指针。
struct TipEntry
{
    std::int32_t id;
    FightTipTextRecord record;
};

struct TextEntry
{
    std::int32_t id;
    std::string text;
};

// 后继请求保留来源通道，使后继解析先于该通道的 FIFO 恢复。
struct Successor
{
    TipKind source;
    std::int32_t id;
};

class TipLane final
{
public:
    explicit TipLane(TipKind kind) : m_kind(kind) {}

    // 返回是否开始了新显示；更低数字的优先级更高。
    bool offer(TipEntry entry)
    {
        const bool replaces = m_active &&
            (m_kind == TipKind::Small ? entry.record.priority <= m_active->record.priority
                                     : entry.record.priority < m_active->record.priority);
        if (!m_active || replaces)
        {
            if (replaces && m_kind == TipKind::Large)
                m_pending.clear();
            start(std::move(entry));
            return true;
        }
        m_pending.push_back(std::move(entry));
        return false;
    }

    // 单次至多完成当前一条；剩余 delta 不推进后继或 FIFO。
    std::optional<TipEntry> advance(double delta)
    {
        if (!m_active)
            return std::nullopt;
        for (int phase = 0; phase < 3; ++phase)
        {
            if (delta < m_remaining)
            {
                m_remaining -= delta;
                return std::nullopt;
            }
            delta -= m_remaining;
            switch (m_phase)
            {
            case TipPhase::FadeIn:
                m_phase = TipPhase::Hold;
                m_remaining = m_active->record.time;
                break;
            case TipPhase::Hold:
                m_phase = TipPhase::FadeOut;
                m_remaining = kTipFade;
                break;
            case TipPhase::FadeOut:
            {
                auto completed = std::move(m_active);
                m_active.reset();
                return completed;
            }
            }
        }
        return std::nullopt;
    }

    const std::optional<TipEntry>& active() const { return m_active; }
    bool awaitingSuccessor() const { return m_awaitingSuccessor; }
    void awaitSuccessor(bool value) { m_awaitingSuccessor = value; }

    std::optional<TipEntry> takePending()
    {
        if (m_active || m_awaitingSuccessor || m_pending.empty())
            return std::nullopt;
        auto entry = std::move(m_pending.front());
        m_pending.pop_front();
        return entry;
    }

    float alpha() const
    {
        if (!m_active)
            return 0.0f;
        switch (m_phase)
        {
        case TipPhase::FadeIn:
            return static_cast<float>(1.0 - m_remaining / kTipFade);
        case TipPhase::Hold:
            return 1.0f;
        case TipPhase::FadeOut:
            return static_cast<float>(m_remaining / kTipFade);
        }
        return 0.0f;
    }

    void discardActive() { m_active.reset(); }
    void clear()
    {
        m_active.reset();
        m_pending.clear();
        m_awaitingSuccessor = false;
        m_phase = TipPhase::FadeIn;
        m_remaining = kTipFade;
    }

private:
    void start(TipEntry entry)
    {
        m_active = std::move(entry);
        m_phase = TipPhase::FadeIn;
        m_remaining = kTipFade;
    }

    TipKind m_kind;
    std::optional<TipEntry> m_active;
    std::deque<TipEntry> m_pending;
    TipPhase m_phase = TipPhase::FadeIn;
    double m_remaining = kTipFade;
    bool m_awaitingSuccessor = false;
};

template <typename Store>
void loadDomain(Store& store, const char* path, const char* domain)
{
    const auto bytes = ax::FileUtils::getInstance()->getStringFromFile(path);
    std::string error;
    if (bytes.empty())
        AXLOGE("BattleTextPresentation: {} unavailable; cannot read '{}'", domain, path);
    else if (!store.load(bytes, error))
        AXLOGE("BattleTextPresentation: {} unavailable from '{}': {}", domain, path, error);
}

template <typename T>
T* bindNode(GComponent& root, const char* name)
{
    auto* node = dynamic_cast<T*>(root.getChild(name));
    if (!node)
        AXLOGE("BattleTextPresentation: Screen_Battle/BattleTextPresentation node '{}' is missing or has wrong type",
               name);
    return node;
}

bool realTexture(ax::Texture2D* texture)
{
    return texture && texture != UIPackage::getEmptyTexture() && texture->getBackendTexture() &&
           texture->getPixelsWide() > 0 && texture->getPixelsHigh() > 0;
}

// 仅换行有布局语义；拒绝控制码和会被底层标签替换为空格的不换行空格。
bool displayableBytes(std::string_view bytes, std::u32string& codepoints)
{
    if (!ax::StringUtils::UTF8ToUTF32(bytes, codepoints))
        return false;
    for (const auto value : codepoints)
        if (value != U'\n' && (value < 0x20 || (value >= 0x7f && value <= 0x9f) || value == 0xa0))
            return false;
    return true;
}

// 直接检查同一个字体文件的字符映射，避免把引擎回退或缺字方框当成原字形。
class FontCharacterMap final
{
public:
    explicit FontCharacterMap(const char* path) : m_data(ax::FileUtils::getInstance()->getDataFromFile(path))
    {
        if (!m_data.isNull() && m_data.getSize() <= std::numeric_limits<FT_Long>::max())
            FT_New_Memory_Face(ax::FontFreeType::getFTLibrary(), m_data.getBytes(),
                               static_cast<FT_Long>(m_data.getSize()), 0, &m_face);
    }

    ~FontCharacterMap()
    {
        if (m_face)
            FT_Done_Face(m_face);
    }

    FontCharacterMap(const FontCharacterMap&) = delete;
    FontCharacterMap& operator=(const FontCharacterMap&) = delete;

    bool available() const
    {
        return m_face && m_face->charmap && m_face->charmap->encoding == FT_ENCODING_UNICODE;
    }
    bool contains(char32_t value) const
    {
        return FT_Get_Char_Index(m_face, static_cast<FT_ULong>(value)) != 0;
    }

private:
    ax::Data m_data;
    FT_Face m_face = nullptr;
};

bool prepareText(GTextField& field, const std::string& bytes, const FontBinding& font,
                 const char* path, std::int32_t id)
{
    std::u32string codepoints;
    if (!displayableBytes(bytes, codepoints))
    {
        AXLOGE("BattleTextPresentation: '{}' id {} unavailable; unsupported text bytes", path, id);
        return false;
    }
    bool isTTF = false;
    const auto& resolved = UIConfig::getRealFontName(font.face, &isTTF);
    if (field.getTextFormat()->face != font.face || !isTTF || resolved != font.path ||
        field.getTextFormat()->hasEffect(TextFormat::OUTLINE))
    {
        AXLOGE("BattleTextPresentation: '{}' id {} unavailable; expected face '{}' mapped to '{}' without outline; got '{}' mapped to '{}'",
               path, id, font.face, font.path, field.getTextFormat()->face, resolved);
        return false;
    }
    auto* label = dynamic_cast<ax::Label*>(field.displayObject());
    auto* atlas = label ? label->getFontAtlas() : nullptr;
    auto* loadedFont = atlas ? dynamic_cast<const ax::FontFreeType*>(atlas->getFont()) : nullptr;
    if (!label || label->getLabelType() != ax::Label::LabelType::TTF || !loadedFont ||
        label->getTTFConfig().fontFilePath != font.path || loadedFont->getFontName() != font.path)
    {
        AXLOGE("BattleTextPresentation: '{}' id {} unavailable; face '{}' has no matching TTF atlas for '{}'",
               path, id, font.face, font.path);
        return false;
    }
    FontCharacterMap characters(font.path);
    if (!characters.available())
    {
        AXLOGE("BattleTextPresentation: '{}' id {} unavailable; cannot read Unicode character map from '{}'",
               path, id, font.path);
        return false;
    }
    for (const auto value : codepoints)
    {
        if (value != U'\n' && !characters.contains(value))
        {
            AXLOGE("BattleTextPresentation: '{}' id {} unavailable; font '{}' lacks authored glyph U+{:04X}",
                   path, id, font.path, static_cast<std::uint32_t>(value));
            return false;
        }
    }
    // 动态 TTF 图集在首次使用字符时才建立定义；false 也可能表示已经全部存在。
    atlas->prepareLetterDefinitions(codepoints);
    if (atlas->getTextures().empty())
    {
        AXLOGE("BattleTextPresentation: '{}' id {} unavailable; font '{}' has no glyph texture", path, id, font.path);
        return false;
    }
    for (const auto& [slot, texture] : atlas->getTextures())
    {
        if (!realTexture(texture))
        {
            AXLOGE("BattleTextPresentation: '{}' id {} unavailable; font '{}' texture {} is missing or a placeholder",
                   path, id, font.path, slot);
            return false;
        }
    }
    for (const auto value : codepoints)
    {
        if (value == U'\n')
            continue;
        ax::FontLetterDefinition definition{};
        if (!atlas->getLetterDefinitionForChar(value, definition) ||
            atlas->getTextures().find(definition.textureID) == atlas->getTextures().end())
        {
            AXLOGE("BattleTextPresentation: '{}' id {} unavailable; font '{}' lacks glyph U+{:04X}",
                   path, id, font.path, static_cast<std::uint32_t>(value));
            return false;
        }
    }
    return true;
}

// 包图片与外部纹理都验证实际载入结果；调用者仍将原始字符串传给 loader。
ax::Texture2D* prepareImage(const std::string& url, std::int32_t id)
{
    if (url.empty() || url.find_first_of(std::string("\0\r\n\t", 4)) != std::string::npos)
    {
        AXLOGE("BattleTextPresentation: '{}' id {} unavailable; unsupported image URL bytes", kFightPath, id);
        return nullptr;
    }
    ax::Texture2D* texture = nullptr;
    if (url.starts_with("ui://"))
    {
        auto* item = UIPackage::getItemByURL(url);
        if (item && item->type == PackageItemType::IMAGE)
        {
            item = item->getBranch()->getHighResolution();
            item->load();
            if (item->spriteFrame && item->spriteFrame->getRect().size.width > 0 &&
                item->spriteFrame->getRect().size.height > 0)
                texture = item->spriteFrame->getTexture();
        }
    }
    else if (ax::FileUtils::getInstance()->isFileExist(url))
        texture = ax::Director::getInstance()->getTextureCache()->addImage(url);
    if (!realTexture(texture))
    {
        AXLOGE("BattleTextPresentation: '{}' id {} unavailable; image '{}' is missing, unsupported or a placeholder",
               kFightPath, id, url);
        return nullptr;
    }
    return texture;
}

bool intersects(const ax::Rect& left, const ax::Rect& right)
{
    return left.getMinX() < right.getMaxX() && left.getMaxX() > right.getMinX() &&
           left.getMinY() < right.getMaxY() && left.getMaxY() > right.getMinY();
}

}  // namespace

class BattleTextPresentation::Impl final
{
public:
    explicit Impl(GComponent& root) : m_root(root)
    {
        loadDomain(m_fightTips, kFightPath, "FightTip");
        loadDomain(m_sceneNames, kScenePath, "SceneTitle");
        loadDomain(m_contentTexts, kContentPath, "PortalDenied");
        m_smallText = bindNode<GBasicTextField>(root, "smallTipText");
        m_largeImage = bindNode<GLoader>(root, "largeTipImage");
        m_largeText = bindNode<GBasicTextField>(root, "largeTipText");
        m_largeGroup = bindNode<GGroup>(root, "largeTipGroup");
        m_sceneText = bindNode<GBasicTextField>(root, "sceneTitleText");
        m_denialText = bindNode<GBasicTextField>(root, "portalDeniedText");
        m_nodesReady = m_smallText && m_largeImage && m_largeText && m_largeGroup && m_sceneText && m_denialText;
        if (!m_nodesReady)
            return;
        m_root.setTouchable(false);
        m_root.setOpaque(false);
        m_root.setVisible(true);
        for (auto* child : m_root.getChildren())
            child->setTouchable(false);
        for (auto* field : {m_smallText, m_largeText, m_sceneText, m_denialText})
        {
            field->setUBBEnabled(false);
            field->setTemplateVars(nullptr);
        }
        m_largeGroup->setAutoSizeDisabled(true);
        clear();
    }

    ~Impl() { clear(); }

    void accept(std::span<const mugen::sim::PresentationEvent> events, mugen::Entity localPlayer)
    {
        if (!m_nodesReady)
            return;
        for (const auto& event : events)
        {
            if (const auto* tip = std::get_if<mugen::sim::FightTip>(&event.payload))
            {
                if (auto entry = copyTip(tip->fightTipsId))
                    offerTip(std::move(*entry));
            }
            else if (const auto* title = std::get_if<mugen::sim::SceneTitle>(&event.payload))
                showTitle(title->nameTextId);
            else if (const auto* denial = std::get_if<mugen::sim::PortalDenied>(&event.payload))
            {
                if (localPlayer.value != 0 && event.entity == localPlayer)
                    showDenial(denial->contentTextId);
            }
        }
    }

    void update(double delta)
    {
        if (!std::isfinite(delta) || delta < 0.0)
        {
            AXLOGE("BattleTextPresentation: update requires finite nonnegative seconds; got {}", delta);
            return;
        }
        if (!m_nodesReady)
            return;

        // 每次仅解析一个已完成条目的后继，且新开始的条目本次不吃旧 delta。
        bool startedSmall = false;
        bool startedLarge = false;
        if (!m_successors.empty())
        {
            const auto successor = m_successors.front();
            m_successors.pop_front();
            lane(successor.source).awaitSuccessor(false);
            if (auto entry = copyTip(successor.id))
            {
                const auto kind = entry->record.type == 1 ? TipKind::Small : TipKind::Large;
                const bool started = offerTip(std::move(*entry));
                (kind == TipKind::Small ? startedSmall : startedLarge) = started;
            }
        }
        if (auto entry = m_small.takePending())
            startedSmall = offerTip(std::move(*entry));
        if (auto entry = m_large.takePending())
            startedLarge = offerTip(std::move(*entry));

        updateLane(TipKind::Small, startedSmall ? 0.0 : delta);
        updateLane(TipKind::Large, startedLarge ? 0.0 : delta);
        updateTitle(delta);
        updateDenial(delta);
    }

    void clear()
    {
        m_small.clear();
        m_large.clear();
        m_successors.clear();
        m_title.reset();
        m_denial.reset();
        m_titleElapsed = 0.0;
        m_denialRemaining = 0.0;
        if (!m_nodesReady)
            return;
        resetScenePosition();
        for (auto* field : {m_smallText, m_sceneText, m_denialText})
        {
            field->setVisible(false);
            field->setAlpha(0.0f);
            field->setText("");
        }
        hideLarge();
    }

private:
    TipLane& lane(TipKind kind) { return kind == TipKind::Small ? m_small : m_large; }

    std::optional<TipEntry> copyTip(std::int32_t id) const
    {
        const auto* record = m_fightTips.find(id);
        if (!record)
        {
            AXLOGE("BattleTextPresentation: FightTip '{}' id {} unavailable; {}", kFightPath, id,
                   m_fightTips.loaded() ? "entry is missing" : "domain is unavailable");
            return std::nullopt;
        }
        return TipEntry{id, *record};
    }

    // 使用根组件的矩形变换；GGroup 本身没有可供转换的显示节点。
    bool layoutAvailable(GObject& slot, const char* path, std::int32_t id, bool sceneMotion = false)
    {
        auto* hud = m_root.getParent();
        const float x = slot.getXMin() - (sceneMotion ? m_sceneOffset : 0.0f);
        const float y = slot.getYMin();
        const float width = slot.getWidth() + (sceneMotion ? 20.0f : 0.0f);
        const float height = slot.getHeight();
        if (!hud || !std::isfinite(m_root.getWidth()) || !std::isfinite(m_root.getHeight()) ||
            !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(width) || !std::isfinite(height) ||
            x < 0.0f || y < 0.0f || width <= 0.0f || height <= 0.0f ||
            x + width > m_root.getWidth() || y + height > m_root.getHeight())
        {
            AXLOGE("BattleTextPresentation: '{}' id {} layout unavailable for '{}'", path, id, slot.name);
            return false;
        }
        const auto bounds = m_root.transformRect(ax::Rect(x, y, width, height), hud);
        constexpr std::array controls = {"playerStatus", "pauseButton", "skillPad", "joystick",
                                         "comboCount", "comboGrade", "comboExperience"};
        for (const auto* name : controls)
        {
            auto* control = hud->getChild(name);
            if (!control ||
                intersects(bounds, control->transformRect(ax::Rect(ax::Vec2::ZERO, control->getSize()), hud)))
            {
                AXLOGE("BattleTextPresentation: '{}' id {} layout unavailable; '{}' conflicts with or lacks control '{}'",
                       path, id, slot.name, name);
                return false;
            }
        }
        return true;
    }

    bool prepareTip(const TipEntry& entry)
    {
        const auto& record = entry.record;
        if ((record.type != 1 && record.type != 2) || !std::isfinite(record.time) || record.time < 0.0)
        {
            AXLOGE("BattleTextPresentation: '{}' id {} unavailable; unsupported type {} or hold {}",
                   kFightPath, entry.id, record.type, record.time);
            return false;
        }
        const bool isSmall = record.type == 1;
        if (isSmall && !std::holds_alternative<std::int32_t>(record.image))
        {
            AXLOGE("BattleTextPresentation: '{}' id {} unavailable; small tips do not support an image",
                   kFightPath, entry.id);
            return false;
        }
        auto& text = isSmall ? *m_smallText : *m_largeText;
        auto& slot = isSmall ? static_cast<GObject&>(*m_smallText) : static_cast<GObject&>(*m_largeGroup);
        if (!layoutAvailable(slot, kFightPath, entry.id) ||
            !prepareText(text, record.text, isSmall ? kNormalFont : kTitleFont, kFightPath, entry.id))
            return false;
        if (const auto* image = std::get_if<std::string>(&record.image))
            return prepareImage(*image, entry.id) != nullptr;
        return true;
    }

    bool offerTip(TipEntry entry)
    {
        if (!prepareTip(entry))
            return false;
        const auto kind = entry.record.type == 1 ? TipKind::Small : TipKind::Large;
        auto& target = lane(kind);
        if (!target.offer(std::move(entry)))
            return false;
        return showTip(kind);
    }

    bool showTip(TipKind kind)
    {
        const auto& entry = *lane(kind).active();
        if (kind == TipKind::Small)
        {
            m_smallText->setVisible(false);
            m_smallText->setAlpha(0.0f);
            m_smallText->setText(entry.record.text);
            m_smallText->setVisible(true);
            return true;
        }
        hideLarge();
        if (const auto* image = std::get_if<std::string>(&entry.record.image))
        {
            auto* expected = prepareImage(*image, entry.id);
            if (!expected)
            {
                m_large.discardActive();
                return false;
            }
            m_largeImage->setURL(*image);
            auto* frame = m_largeImage->getSprite()->getSpriteFrame();
            if (!frame || frame->getTexture() != expected)
            {
                AXLOGE("BattleTextPresentation: '{}' id {} unavailable; loader did not bind authored image '{}'",
                       kFightPath, entry.id, *image);
                hideLarge();
                m_large.discardActive();
                return false;
            }
            m_largeImage->setVisible(true);
        }
        m_largeText->setText(entry.record.text);
        m_largeText->setVisible(true);
        setLargeAlpha(0.0f);
        m_largeGroup->setVisible(true);
        return true;
    }

    // 高级组复制绝对透明度；显式同步可覆盖组数值未变时的成员复位。
    void setLargeAlpha(float alpha)
    {
        m_largeGroup->setAlpha(alpha);
        m_largeText->setAlpha(alpha);
        m_largeImage->setAlpha(alpha);
    }

    void hideLarge()
    {
        m_largeGroup->setVisible(false);
        setLargeAlpha(0.0f);
        m_largeImage->setVisible(false);
        m_largeImage->setURL("");
        m_largeText->setText("");
        m_largeText->setVisible(true);
    }

    void updateLane(TipKind kind, double delta)
    {
        auto& target = lane(kind);
        if (target.active())
        {
            auto& slot = kind == TipKind::Small ? static_cast<GObject&>(*m_smallText)
                                               : static_cast<GObject&>(*m_largeGroup);
            if (!layoutAvailable(slot, kFightPath, target.active()->id))
                target.discardActive();
            else if (auto completed = target.advance(delta))
            {
                if (completed->record.nextTips > 0)
                {
                    target.awaitSuccessor(true);
                    m_successors.push_back({kind, completed->record.nextTips});
                }
            }
        }
        if (kind == TipKind::Small)
        {
            m_smallText->setAlpha(target.alpha());
            m_smallText->setVisible(target.active().has_value());
            if (!target.active())
                m_smallText->setText("");
        }
        else if (target.active())
            setLargeAlpha(target.alpha());
        else
            hideLarge();
    }

    void showTitle(std::int32_t id)
    {
        const auto text = m_sceneNames.find(id);
        if (!text)
        {
            AXLOGE("BattleTextPresentation: SceneTitle '{}' id {} unavailable; {}", kScenePath, id,
                   m_sceneNames.loaded() ? "entry is missing" : "domain is unavailable");
            return;
        }
        TextEntry entry{id, std::string(*text)};
        if (!layoutAvailable(*m_sceneText, kScenePath, id, true) ||
            !prepareText(*m_sceneText, entry.text, kTitleFont, kScenePath, id))
            return;
        resetScenePosition();
        m_title = std::move(entry);
        m_titleElapsed = 0.0;
        m_sceneText->setVisible(false);
        m_sceneText->setAlpha(0.0f);
        m_sceneText->setText(m_title->text);
    }

    void resetScenePosition()
    {
        m_sceneText->setX(m_sceneText->getX() - m_sceneOffset);
        m_sceneOffset = 0.0f;
    }

    void updateTitle(double delta)
    {
        if (!m_title)
            return;
        if (!layoutAvailable(*m_sceneText, kScenePath, m_title->id, true) || delta >= 2.5 - m_titleElapsed)
        {
            m_title.reset();
            m_sceneText->setVisible(false);
            m_sceneText->setAlpha(0.0f);
            m_sceneText->setText("");
            resetScenePosition();
            return;
        }
        m_titleElapsed += delta;
        double alpha = 0.0;
        double offset = 0.0;
        if (m_titleElapsed >= 0.5)
        {
            const double moving = m_titleElapsed - 0.5;
            offset = moving * 10.0;
            alpha = moving < 0.5 ? moving / 0.5 : (moving < 1.5 ? 1.0 : (2.0 - moving) / 0.5);
        }
        const float newOffset = static_cast<float>(offset);
        m_sceneText->setX(m_sceneText->getX() + newOffset - m_sceneOffset);
        m_sceneOffset = newOffset;
        m_sceneText->setAlpha(static_cast<float>(alpha));
        m_sceneText->setVisible(m_titleElapsed >= 0.5);
    }

    void showDenial(std::int32_t id)
    {
        const auto text = m_contentTexts.find(id);
        if (!text)
        {
            AXLOGE("BattleTextPresentation: PortalDenied '{}' id {} unavailable; {}", kContentPath, id,
                   m_contentTexts.loaded() ? "entry is missing" : "domain is unavailable");
            return;
        }
        TextEntry entry{id, std::string(*text)};
        if (!layoutAvailable(*m_denialText, kContentPath, id) ||
            !prepareText(*m_denialText, entry.text, kNormalFont, kContentPath, id))
            return;
        m_denial = std::move(entry);
        m_denialRemaining = 1.0;
        m_denialText->setVisible(false);
        m_denialText->setText(m_denial->text);
        m_denialText->setAlpha(1.0f);
        m_denialText->setVisible(true);
    }

    void updateDenial(double delta)
    {
        if (!m_denial)
            return;
        if (!layoutAvailable(*m_denialText, kContentPath, m_denial->id) || delta >= m_denialRemaining)
        {
            m_denial.reset();
            m_denialText->setVisible(false);
            m_denialText->setAlpha(0.0f);
            m_denialText->setText("");
            return;
        }
        m_denialRemaining -= delta;
    }

    GComponent& m_root;
    FightTipTextStore m_fightTips;
    SceneNameTextStore m_sceneNames;
    ContentTextStore m_contentTexts;
    GTextField* m_smallText = nullptr;
    GLoader* m_largeImage = nullptr;
    GTextField* m_largeText = nullptr;
    GGroup* m_largeGroup = nullptr;
    GTextField* m_sceneText = nullptr;
    GTextField* m_denialText = nullptr;
    bool m_nodesReady = false;
    TipLane m_small{TipKind::Small};
    TipLane m_large{TipKind::Large};
    std::deque<Successor> m_successors;
    std::optional<TextEntry> m_title;
    std::optional<TextEntry> m_denial;
    double m_titleElapsed = 0.0;
    double m_denialRemaining = 0.0;
    float m_sceneOffset = 0.0f;
};

BattleTextPresentation::BattleTextPresentation(fairygui::GComponent& component)
    : m_impl(std::make_unique<Impl>(component))
{}
BattleTextPresentation::~BattleTextPresentation() = default;

void BattleTextPresentation::accept(std::span<const mugen::sim::PresentationEvent> events, mugen::Entity localPlayer)
{
    m_impl->accept(events, localPlayer);
}

void BattleTextPresentation::update(double delta)
{
    m_impl->update(delta);
}

void BattleTextPresentation::clear()
{
    m_impl->clear();
}

}  // namespace gameui
