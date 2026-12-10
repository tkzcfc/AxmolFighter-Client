#include "HurtNumber.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/conf/GameDef.h"

#    include <algorithm>
#    include <cstdlib>

NS_MG_BEGIN

namespace
{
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
// 文字字体中的字符：M 为未命中、D 为闪避。
constexpr const char* kMissGlyph  = "M";
constexpr const char* kDodgeGlyph = "D";
// 无接触点时飘字锚点相对实体纵深位置抬高的像素。
constexpr float kHurtHeadHeight = 220.0f;
// 文字相对数字锚点上抬的像素。
constexpr float kHurtWordRise = 50.0f;
// 动画步长（毫秒）与总步数；一步对应一次缩放/上升/淡出更新。
constexpr float kHurtStepMs = 50.0f;
constexpr int kHurtStepCount = 20;
// 第 13 步起开始上升淡出；淡出每步减少的不透明度与上升像素。
constexpr int kHurtFadeBeginStep = 13;
constexpr int kHurtFadeAlphaStep = 37;
constexpr float kHurtFadeRise    = 15.0f;
// 同时存在的飘字上限，超出时回收最早的。
constexpr size_t kHurtMaxActive = 64;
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
    for (int i = 0; i < static_cast<int>(Face::kCount); ++i)
    {
        Item item;
        item.face  = static_cast<Face>(i);
        item.label = acquireLabel(item.face);
        recycle(item);
    }
}

void HurtNumber::consume(const sim::PresentationEvent& event, sim::World& world)
{
    if (const auto* tips = std::get_if<sim::HurtNumberTips>(&event.payload))
    {
        // 闪避/未命中由逻辑侧以固定文本提示，数字以外的飘字走文字字体。
        const char* glyph = tips->text == "MISS" ? kMissGlyph : tips->text == "DODGE" ? kDodgeGlyph : nullptr;
        FixedVec3 pos;
        if (!glyph || !sim::view::readEntityPosition(world, event.entity, pos))
            return;
        spawn(Face::kWord, glyph, renderValue(pos.x),
              renderValue(pos.y + pos.z) + kHurtHeadHeight);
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
    if (hurt->critical)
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
    // 位图字体没有负号，持续回复按数值绝对值显示。
    spawn(face, std::to_string(hurt->value < 0 ? -hurt->value : hurt->value), x, y);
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
    m_root.addChild(label, 200);
    return label;
}

void HurtNumber::spawn(Face face, const std::string& text, float x, float y)
{
    if (m_active.size() >= kHurtMaxActive)
    {
        recycle(m_active.front());
        m_active.erase(m_active.begin());
    }
    Item item;
    item.face  = face;
    item.x     = x + randomOffset();
    item.y     = y + randomOffset();
    item.label = acquireLabel(face);
    item.label->setString(text);
    item.label->setScale(1.0f);
    item.label->setOpacity(255);
    item.label->setPosition(item.x, item.y + (face == Face::kWord ? kHurtWordRise : 0.0f));
    m_active.push_back(item);
}

void HurtNumber::applyStep(Item& item)
{
    const bool word = item.face == Face::kWord;
    // 出现阶段缩放曲线（前 5 步），之后恒为 1；数字比文字起点更大。
    static constexpr float kNumberScale[] = {3.0f, 2.0f, 1.4f, 0.8f, 0.6f};
    static constexpr float kWordScale[]   = {2.0f, 1.4f, 1.4f, 0.8f, 0.6f};
    const int step = item.step;
    if (step < 5)
    {
        item.label->setScale(word ? kWordScale[step] : kNumberScale[step]);
        // 数字第 0 步半透明闪入，第 1 步起全不透明。
        if (!word && step == 0)
            item.label->setOpacity(107);
        else if (!word && step == 1)
            item.label->setOpacity(255);
    }
    else if (step < kHurtFadeBeginStep)
        item.label->setScale(1.0f);
    else
    {
        item.alpha = std::max(0, item.alpha - kHurtFadeAlphaStep);
        item.y += kHurtFadeRise;
        item.label->setPosition(item.x, item.y + (word ? kHurtWordRise : 0.0f));
        item.label->setOpacity(static_cast<uint8_t>(item.alpha));
    }
}

void HurtNumber::update(float delta)
{
    for (auto& item : m_active)
    {
        item.carryMs += delta * 1000.0f;
        while (item.carryMs >= kHurtStepMs && item.step < kHurtStepCount)
        {
            applyStep(item);
            item.carryMs -= kHurtStepMs;
            ++item.step;
        }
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

void HurtNumber::recycle(Item& item)
{
    item.label->setVisible(false);
    m_pool[static_cast<size_t>(item.face)].push_back(item.label);
    item.label = nullptr;
}

void HurtNumber::clear()
{
    for (auto& item : m_active)
        item.label->removeFromParent();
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
