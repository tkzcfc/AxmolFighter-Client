#include "HurtNumber.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/conf/GameDef.h"

#    include <algorithm>
#    include <cstdlib>
#    include <iterator>
#    include <string>
#    include <utility>

NS_MG_BEGIN

namespace
{
// 将战斗坐标转换到渲染平面。
float renderValue(Fixed value)
{
    return value.toFloatForRender();
}

// 飘字位图字体文件，下标与 HurtNumber::Face 一致。
constexpr const char* kHurtFontFiles[] = {
    "/mugen/font/hurt_normal.fnt",
    "/mugen/font/hurt_hero.fnt",
    "/mugen/font/hurt_crit.fnt",
    "/mugen/font/hurt_word.fnt",
};

// 每个字形都是整条提示，只接受逻辑侧约定的完整标记。
constexpr std::string_view wordGlyph(std::string_view text)
{
    constexpr std::pair<std::string_view, std::string_view> glyphs[] = {
        {"MISS", "M"}, {"DODGE", "D"}, {"BIND", "B"}, {"CRITICAL", "C"}, {"EXTRA", "E"}, {"FLASH", "F"},
        {"ICE", "I"}, {"INTROSPECTION", "N"}, {"POISON", "P"}, {"CORROSION", "R"}, {"STUN", "S"},
    };
    for (const auto& [token, glyph] : glyphs)
        if (text == token)
            return glyph;
    return {};
}

// 无接触点时飘字锚点相对实体纵深位置抬高的像素。
constexpr float kHurtHeadHeight = 220.0f;
// 文字相对数字锚点上抬的像素。
constexpr float kHurtWordRise = 50.0f;
// 放大阶段仍在两行之间保留可见空隙。
constexpr float kHurtWordGap = 5.0f;
// 动画步长（毫秒）与总步数；一步对应一次缩放/上升/淡出更新。
constexpr float kHurtStepMs = 50.0f;
constexpr int kHurtStepCount = 20;
// 完成前 13 步后开始上升淡出；淡出每步减少的不透明度与上升像素。
constexpr int kHurtHoldEndStep = 13;
constexpr int kHurtFadeAlphaStep = 37;
constexpr float kHurtFadeRise    = 15.0f;
// 同时存在的标签上限，超出时整组回收最早的飘字。
constexpr size_t kHurtMaxActive = 64;
// 同层中后到的飘字盖在正在淡出的旧飘字上方。
constexpr int kHurtLayer = 200;
// 随机偏移的最大像素。
constexpr int kHurtRandomRange = 30;

// 从 .fnt 的 page 行取出图集路径，拼接规则与引擎 fullPathFromRelativeFile 一致。
std::string hurtAtlasPath(const char* fntPath)
{
    const std::string text = ax::FileUtils::getInstance()->getStringFromFile(fntPath);
    const auto keyPos      = text.find("file=\"");
    if (keyPos == std::string::npos)
        return {};
    const auto start = keyPos + 6;
    const auto end   = text.find('"', start);
    if (end == std::string::npos)
        return {};
    return ax::FileUtils::getInstance()->fullPathFromRelativeFile(text.substr(start, end - start), fntPath);
}
}  // namespace

HurtNumber::HurtNumber(ax::Node& root) : m_root(root)
{
    static_assert(std::size(kHurtFontFiles) == static_cast<size_t>(Face::kCount));
    for (int i = 0; i < static_cast<int>(Face::kCount); ++i)
    {
        const auto face = static_cast<Face>(i);
        recycleLabel(face, acquireLabel(face));
    }
}

void HurtNumber::consume(const sim::PresentationEvent& event, sim::World& world)
{
    if (const auto* tips = std::get_if<sim::HurtNumberTips>(&event.payload))
    {
        const auto glyph = wordGlyph(tips->text);
        FixedVec3 pos;
        if (glyph.empty() || !sim::view::readEntityPosition(world, event.entity, pos))
            return;
        spawn(event, Face::kWord, glyph, renderValue(pos.x), renderValue(pos.y + pos.z) + kHurtHeadHeight);
        return;
    }
    const auto* hurt = std::get_if<sim::HurtNumber>(&event.payload);
    if (!hurt)
        return;
    float x = 0.0f;
    float y = 0.0f;
    if (hurt->hasContact)
    {
        x = renderValue(hurt->contact.x);
        y = renderValue(hurt->contact.y);
    }
    else
    {
        FixedVec3 pos;
        if (!sim::view::readEntityPosition(world, event.entity, pos))
            return;
        x = renderValue(pos.x);
        y = renderValue(pos.y + pos.z) + kHurtHeadHeight;
    }
    // 暴击优先；否则敌方打到玩家方用受击字体，其余用普通字体。
    Face face = Face::kNormal;
    if (hurt->critical && hurt->value > 0)
        face = Face::kCrit;
    else
    {
        const auto info = sim::view::readEntityRoleInfo(world, event.entity);
        if (info.valid)
        {
            const bool enemyCamp = info.camp == EntityCamp::Enemy || info.camp == EntityCamp::EnemyFriend;
            if (info.roleType == EntityRoleType::kHero && !enemyCamp)
                face = Face::kHero;
        }
    }
    // 位图字体没有负号，直接去掉符号，避免对最小负数取反。
    const auto text = std::to_string(hurt->value);
    const auto digits = std::string_view(text).substr(hurt->value < 0 ? 1 : 0);
    spawn(event, face, digits, x, y);
}

float HurtNumber::randomOffset()
{
    std::uniform_int_distribution<int> magnitude(0, kHurtRandomRange);
    const int value = magnitude(m_random);
    return static_cast<float>((m_random() & 1u) ? value : -value);
}

ax::Label* HurtNumber::acquireLabel(Face face)
{
    auto& pool = m_pool[static_cast<size_t>(face)];
    if (!pool.empty())
    {
        ax::Label* label = pool.back();
        pool.pop_back();
        m_root.reorderChild(label, kHurtLayer);
        label->setVisible(true);
        return label;
    }
    const char* path = kHurtFontFiles[static_cast<size_t>(face)];
    auto* label      = ax::Label::createWithBMFont(path, "");
    if (!label)
    {
        auto* utils             = ax::FileUtils::getInstance();
        const std::string atlas = hurtAtlasPath(path);
        MG_LOG_E("HurtNumber: BMFont load failed path={} exists={} atlas={} atlasExists={}", path,
                 utils->isFileExist(path), atlas, utils->isFileExist(atlas));
        MG_ASSERT(false && "HurtNumber BMFont load failed");
        std::abort();
    }
    m_root.addChild(label, kHurtLayer);
    return label;
}

void HurtNumber::spawn(const sim::PresentationEvent& event, Face face, std::string_view text, float x, float y)
{
    const size_t needed = face == Face::kCrit ? 2 : 1;
    while (m_activeLabels + needed > kHurtMaxActive)
    {
        recycle(m_active.front());
        m_active.erase(m_active.begin());
    }
    auto& item  = m_active.emplace_back();
    item.entity = event.entity;
    item.frame  = event.frame;
    item.face   = face;
    item.x      = x + randomOffset();
    item.y      = y + randomOffset();
    item.label  = acquireLabel(face);
    item.label->setString(text);
    if (face == Face::kCrit)
    {
        item.word = acquireLabel(Face::kWord);
        item.word->setString(wordGlyph("CRITICAL"));
    }
    applyStep(item);
    m_activeLabels += needed;
}

void HurtNumber::separate(Item& item) const
{
    float above = 0.0f;
    float below = 0.0f;
    bool overlaps = false;
    const auto& bounds = item.bounds;
    for (const auto& earlier : m_active)
    {
        if (&earlier == &item)
            break;
        if (earlier.entity != item.entity || earlier.frame != item.frame)
            continue;
        const auto& occupied = earlier.bounds;
        if (occupied.getMaxX() < bounds.getMinX() || occupied.getMinX() > bounds.getMaxX())
            continue;
        overlaps = overlaps || occupied.intersectsRect(bounds);
        above = std::max(above, occupied.getMaxY() + kHurtWordGap - bounds.getMinY());
        below = std::min(below, occupied.getMinY() - kHurtWordGap - bounds.getMaxY());
    }
    if (!overlaps)
        return;
    // 状态提示留在数字上方，其他组向距离较近的一侧避让。
    if (!item.shiftAbove.has_value())
        item.shiftAbove = item.face == Face::kWord || above <= -below;
    const float shift = *item.shiftAbove ? above : below;
    item.bounds.origin.y += shift;
    item.label->setPositionY(item.label->getPositionY() + shift);
    if (item.word)
        item.word->setPositionY(item.word->getPositionY() + shift);
}

void HurtNumber::applyStep(Item& item) const
{
    // 第 0 步为刚取出标签的初始姿态，50 毫秒后数字半透明闪入。
    static constexpr float kNumberScale[] = {1.0f, 3.0f, 2.0f, 1.4f, 0.8f, 0.6f};
    static constexpr float kWordScale[]   = {1.0f, 2.0f, 1.4f, 1.4f, 0.8f, 0.6f};
    const size_t step = static_cast<size_t>(item.step);
    const float numberScale = step < std::size(kNumberScale) ? kNumberScale[step] : 1.0f;
    const float wordScale = step < std::size(kWordScale) ? kWordScale[step] : 1.0f;
    const int fadeSteps = std::max(0, item.step - kHurtHoldEndStep);
    const auto alpha = static_cast<uint8_t>(std::max(0, 255 - fadeSteps * kHurtFadeAlphaStep));
    const float y = item.y + fadeSteps * kHurtFadeRise;
    const bool standaloneWord = item.face == Face::kWord;
    item.label->setScale(standaloneWord ? wordScale : numberScale);
    item.label->setOpacity(!standaloneWord && step == 1 ? 107 : alpha);
    item.label->setPosition(item.x, y + (standaloneWord ? kHurtWordRise : 0.0f));
    item.bounds = item.label->getBoundingBox();
    if (item.word)
    {
        // 按两行当前缩放的半高之和避让，收回后恢复原有行距。
        const float halfHeights = (item.bounds.size.height + item.word->getContentSize().height * wordScale) * 0.5f;
        item.word->setScale(wordScale);
        item.word->setOpacity(alpha);
        item.word->setPosition(item.x, y + std::max(kHurtWordRise, halfHeights + kHurtWordGap));
        item.bounds.merge(item.word->getBoundingBox());
    }

    separate(item);
}

void HurtNumber::update(float delta)
{
    for (auto& item : m_active)
    {
        item.carryMs += delta * 1000.0f;
        if (item.carryMs < kHurtStepMs)
            continue;
        while (item.carryMs >= kHurtStepMs && item.step < kHurtStepCount)
        {
            item.carryMs -= kHurtStepMs;
            ++item.step;
        }
        applyStep(item);
    }
    for (auto it = m_active.begin(); it != m_active.end();)
    {
        if (it->step >= kHurtStepCount)
        {
            recycle(*it);
            it = m_active.erase(it);
        }
        else
            ++it;
    }
}

void HurtNumber::recycleLabel(Face face, ax::Label* label)
{
    label->setVisible(false);
    m_pool[static_cast<size_t>(face)].push_back(label);
}

void HurtNumber::recycle(const Item& item)
{
    recycleLabel(item.face, item.label);
    if (item.word)
        recycleLabel(Face::kWord, item.word);
    m_activeLabels -= item.word ? 2 : 1;
}

void HurtNumber::clear()
{
    for (const auto& item : m_active)
        recycle(item);
    m_active.clear();
    for (auto& pool : m_pool)
    {
        for (ax::Label* label : pool)
            label->removeFromParent();
        pool.clear();
    }
}

NS_MG_END

#endif
