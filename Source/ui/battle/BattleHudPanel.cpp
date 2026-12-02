#include "ui/battle/BattleHudPanel.h"

#include "LaunchOptions.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/input/InputTypes.h"
#include "mugen/sim/view/HudView.h"
#include "ui/battle/BattleMode.h"
#include "ui/widgets/common/MessageDialog.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <variant>

namespace gameui
{
namespace
{
using mugen::sim::InputKey;
using mugen::sim::InputSource;

// Unwrap config icon variant; tables already store FairyGUI ui:// URLs (or int sentinel).
std::string configIconString(const std::variant<int32_t, std::string>& icon)
{
    if (const auto* path = std::get_if<std::string>(&icon))
        return *path;
    return {};
}

void setProgress(GProgressBar* bar, mugen::Fixed value, mugen::Fixed max)
{
    bar->setMax(std::max(1.0, static_cast<double>(max.toFloatForRender())));
    bar->setValue(std::max(0.0, static_cast<double>(value.toFloatForRender())));
}

}  // namespace

void BattleHudPanel::onCreate()
{
    m_playerStatus = getChild<GComponent>("playerStatus");
    m_playerHp     = m_playerStatus->getChild("hpBar")->as<GProgressBar>();
    m_playerMp     = m_playerStatus->getChild("mpBar")->as<GProgressBar>();

    auto* container = getChild<GLoader>("container")->getComponent();
    m_targetBar     = container->getChild("targetBar")->as<GComponent>();
    m_bossBar       = container->getChild("bossBar")->as<GComponent>();
    m_buffList      = container->getChild("buffList")->as<GList>();
    m_targetBar->setVisible(false);
    m_bossBar->setVisible(false);
    m_buffList->removeChildrenToPool();
    m_playerStatus->getChild("rageBar")->setVisible(false);

    addClickListener(getChild<GButton>("pauseButton"), AX_CALLBACK_1(BattleHudPanel::onClickPause, this));
    bindSkillButtons();
    bindJoystick();
}

void BattleHudPanel::onDestroy()
{
    m_joystick.release();
    for (const auto& binding : m_fixedButtons)
        if (binding.entry.has_value())
            m_battle.setKey(binding.key, false, InputSource::Touch);
    for (const InputKey key : m_pager.releaseAllHeld())
        m_battle.setKey(key, false, InputSource::Touch);
}

void BattleHudPanel::bindSkillButtons()
{
    const auto& world = m_battle.world();
    const auto player = m_battle.localPlayer();
    const auto basicRows  = mugen::sim::view::basicActionRows(world, player);
    const auto hotbarRows = mugen::sim::view::hotbarRows(world, player);
    if (basicRows.empty() && hotbarRows.empty())
    {
        AXLOGE("BattleHudPanel: local player has no loadout; skill buttons disabled");
        return;
    }

    using Action = mugen::conf::EnumBasicAction;
    struct FixedButtonSpec
    {
        const char* name;
        Action action;
        InputKey key;
    };
    const std::array<FixedButtonSpec, 4> fixedLayout = {{{"attack", Action::Attack, InputKey::Attack},
                                                         {"jump", Action::Sprint, InputKey::Jump},
                                                         {"dodge", Action::Dodge, InputKey::Dodge},
                                                         {"crazy", Action::Crazy, InputKey::Crazy}}};

    auto resolveBasic = [&](Action action) -> std::pair<std::optional<mugen::sim::SkillEntryKey>, int32_t> {
        for (const auto& row : basicRows)
            if (row.action == action)
                return {row.entry, row.skillId};
        return {};
    };

    auto* pad = getChild<GComponent>("skillPad");
    // 觉醒占位按钮：sim 暂未实现觉醒系统，保持隐藏。
    pad->getChild("awaken")->setVisible(false);

    for (const auto& spec : fixedLayout)
    {
        SkillButtonBinding binding;
        binding.button = pad->getChild(spec.name)->as<GButton>();
        binding.cdMask = binding.button->getChild("cdMask")->as<GLoader>();
        binding.cdText = binding.button->getChild("cd")->as<GTextField>();
        binding.cdMask->setVisible(false);
        binding.cdText->setText("");
        const auto [entry, skillId] = resolveBasic(spec.action);
        if (entry.has_value())
        {
            binding.entry = entry;
            binding.key      = spec.key;
            binding.button->setAlpha(1.0f);
            const auto* skill  = mugen::conf::Config::instance().find<mugen::conf::battle::SkillDef>(skillId);
            const std::string url = skill ? configIconString(skill->icon) : std::string();
            // 闪避等按钮在无配置图标时保留模板默认图标；爆气标题来自 SkillPad 模板。
            if (!url.empty())
            {
                binding.button->setIcon(url);
                binding.button->setTitle("");
            }
        }
        else
        {
            binding.button->setGrayed(true);
            binding.button->setAlpha(0.45f);
            binding.button->setTouchable(false);
        }
        m_fixedButtons.push_back(binding);
    }
    for (auto& binding : m_fixedButtons)
        if (binding.entry.has_value())
            bindFixedButton(binding);

    m_pager.reset(hotbarRows);
    m_pageFlipButton = pad->getChild("pageFlip")->as<GButton>();
    m_pageFlipButton->getChild("cdMask")->setVisible(false);
    m_pageFlipButton->getChild("cd")->setText("");
    if (m_pager.pageCount() <= 1)
    {
        m_pageFlipButton->setVisible(false);
    }
    else
    {
        m_pageFlipButton->setVisible(true);
        addClickListener(m_pageFlipButton, AX_CALLBACK_1(BattleHudPanel::onClickPageFlip, this));
    }

    // 按技能模板节点 skill0, skill1, ... 顺序绑定当前页装配栏。
    for (size_t i = 0;; ++i)
    {
        GObject* child = pad->getChild(fmt::format("skill{}", i));
        if (!child)
            break;
        SkillButtonBinding binding;
        binding.button = child->as<GButton>();
        binding.cdMask = binding.button->getChild("cdMask")->as<GLoader>();
        binding.cdText = binding.button->getChild("cd")->as<GTextField>();
        m_skillButtons.push_back(binding);
        bindSkillButton(m_skillButtons.size() - 1);
    }
    applyCurrentHotbarPage();
    if (const std::string_view pageArg = LaunchOptions::get("hud-page"); !pageArg.empty())
    {
        int32_t targetPage      = 0;
        const auto [end, error] = std::from_chars(pageArg.data(), pageArg.data() + pageArg.size(), targetPage);
        if (error != std::errc{} || end != pageArg.data() + pageArg.size() || targetPage < 1 ||
            static_cast<size_t>(targetPage) > m_pager.pageCount())
        {
            AXLOGW("BattleHudPanel: invalid --hud-page argument");
        }
        else
        {
            const size_t wantedIndex = static_cast<size_t>(targetPage - 1);
            for (size_t step = 0; step < m_pager.pageCount() && m_pager.currentPageIndex() != wantedIndex; ++step)
                onClickPageFlip(nullptr);
        }
    }
}

void BattleHudPanel::bindFixedButton(SkillButtonBinding& binding)
{
    const InputKey key = binding.key;
    binding.button->addEventListener(UIEventType::TouchBegin, [this, key](EventContext* context) {
        context->captureTouch();
        m_battle.setKey(key, true, InputSource::Touch);
    });
    binding.button->addEventListener(UIEventType::TouchEnd,
                                       [this, key](EventContext*) { m_battle.setKey(key, false, InputSource::Touch); });
}

void BattleHudPanel::bindSkillButton(size_t skillIndex)
{
    auto* button = m_skillButtons[skillIndex].button;
    button->addEventListener(UIEventType::TouchBegin, [this, skillIndex](EventContext* context) {
        context->captureTouch();
        const auto& binding = m_skillButtons[skillIndex];
        if (!binding.entry.has_value() || binding.key == InputKey::None)
            return;
        m_pager.setHeld(binding.key, true);
        m_battle.setKey(binding.key, true, InputSource::Touch);
    });
    button->addEventListener(UIEventType::TouchEnd, [this, skillIndex](EventContext*) {
        const auto& binding = m_skillButtons[skillIndex];
        if (binding.key != InputKey::None && m_pager.setHeld(binding.key, false))
            m_battle.setKey(binding.key, false, InputSource::Touch);
    });
}

void BattleHudPanel::applyCurrentHotbarPage()
{
    const auto& entries = m_pager.currentEntries();
    if (entries.size() > m_skillButtons.size())
    {
        AXLOGE("BattleHudPanel: hotbar page has {} entries but only {} skill nodes; extra entries are unbound. "
               "Converter should reject pages larger than the HUD skill node count.",
               entries.size(), m_skillButtons.size());
        AXASSERT(false, "BattleHudPanel: hotbar page exceeds skill node count");
    }
    for (size_t i = 0; i < m_skillButtons.size(); ++i)
    {
        auto& binding = m_skillButtons[i];
        binding.cdMask->setVisible(false);
        binding.cdText->setText("");
        if (i >= entries.size())
        {
            binding.entry.reset();
            binding.key = InputKey::None;
            binding.button->setVisible(false);
            binding.button->setTouchable(false);
            continue;
        }
        binding.button->setVisible(true);
        const auto& entry = entries[i];
        if (entry.row.entry.has_value())
        {
            binding.entry = entry.row.entry;
            binding.key      = entry.key;
            binding.button->setGrayed(false);
            binding.button->setAlpha(1.0f);
            binding.button->setTouchable(true);
            binding.button->setTitle("");
            const auto* skill = mugen::conf::Config::instance().find<mugen::conf::battle::SkillDef>(entry.row.skillId);
            const std::string url = skill ? configIconString(skill->icon) : std::string();
            binding.button->setIcon(url);
        }
        else
        {
            binding.entry.reset();
            binding.key = InputKey::None;
            binding.button->setGrayed(true);
            binding.button->setAlpha(0.45f);
            binding.button->setTouchable(false);
            binding.button->setIcon("");
            binding.button->setTitle("");
        }
    }
    updatePageFlipLabel();
}

void BattleHudPanel::updatePageFlipLabel()
{
    if (!m_pageFlipButton || m_pager.pageCount() <= 1)
        return;
    m_pageFlipButton->setTitle(fmt::format("{}/{}", m_pager.currentPageIndex() + 1, m_pager.pageCount()));
}

void BattleHudPanel::onClickPageFlip(EventContext* /*context*/)
{
    for (const InputKey key : m_pager.switchToNextPage())
        m_battle.setKey(key, false, InputSource::Touch);
    applyCurrentHotbarPage();
    updateSkills(m_battle.localPlayer());
}

void BattleHudPanel::bindJoystick()
{
    auto* joystick = dynamic_cast<GComponent*>(getContent()->getChild("joystick"));
    if (!m_joystick.bind(joystick, [this](mugen::sim::DirectionKey key, bool pressed) {
            m_battle.setDirectionKey(key, pressed, InputSource::Touch);
        }))
    {
        static bool s_warnedMissingJoystick = false;
        if (!s_warnedMissingJoystick)
        {
            s_warnedMissingJoystick = true;
            AXLOGW("BattleHudPanel: joystick is missing in published Screen_Battle.fui; skipping virtual joystick");
        }
    }
}

void BattleHudPanel::onClickPause(EventContext* /*context*/)
{
    m_battle.setPaused(true);
    MessageDialog::show("游戏已暂停", [this]() { m_battle.setPaused(false); });
}

void BattleHudPanel::onUpdate(float /*dt*/)
{
    const auto player = m_battle.localPlayer();
    if (!mugen::sim::view::readPlayerHud(m_battle.world(), player).valid)
        return;
    updatePlayer(player);
    updateSkills(player);
    updateBuffs(player);
    updateTarget(player);
}

void BattleHudPanel::updatePlayer(mugen::Entity player)
{
    const auto hud = mugen::sim::view::readPlayerHud(m_battle.world(), player);
    setProgress(m_playerHp, hud.hp, hud.maxHp);
    setProgress(m_playerMp, hud.mp, hud.maxMp);
    m_playerStatus->getChild("level")->setText(fmt::format("Lv.{}", hud.level));
    if (m_portraitRoleId == hud.roleId)
        return;
    m_portraitRoleId = hud.roleId;
    if (const auto* role = mugen::conf::Config::instance().find<mugen::conf::battle::RoleDef>(hud.roleId))
        m_playerStatus->getChild("portrait")->setIcon(role->headImage);
}

void BattleHudPanel::updateSkills(mugen::Entity player)
{
    for (const auto& binding : m_fixedButtons)
        updateSkillSlot(binding, player);
    for (const auto& binding : m_skillButtons)
        updateSkillSlot(binding, player);
}

void BattleHudPanel::updateSkillSlot(const SkillButtonBinding& binding, mugen::Entity player)
{
    if (!binding.entry.has_value())
        return;
    const auto cooldown = mugen::sim::view::readSlotCooldown(m_battle.world(), player, *binding.entry);
    binding.cdMask->setVisible(cooldown.cooling);
    if (!cooldown.cooling)
    {
        binding.cdText->setText("");
        return;
    }
    const float remainMs = cooldown.remainMs.toFloatForRender();
    const float maxMs    = std::max(1.0f, cooldown.maxMs.toFloatForRender());
    binding.cdMask->setFillAmount(std::clamp(remainMs / maxMs, 0.0f, 1.0f));
    binding.cdText->setText(remainMs >= 1000.0f ? fmt::format("{}", static_cast<int>(std::ceil(remainMs / 1000.0f)))
                                                  : fmt::format("{:.1f}", remainMs / 1000.0f));
}

void BattleHudPanel::updateBuffs(mugen::Entity player)
{
    std::vector<mugen::sim::view::ActiveBuffView> buffs;
    mugen::sim::view::collectActiveBuffs(m_battle.world(), player, buffs);
    const auto& config = mugen::conf::Config::instance();
    const int count    = static_cast<int>(buffs.size());
    while (m_buffList->numChildren() < count)
        m_buffList->addItemFromPool();
    while (m_buffList->numChildren() > count)
        m_buffList->removeChildToPoolAt(m_buffList->numChildren() - 1);
    int index = 0;
    for (const auto& instance : buffs)
    {
        auto* item = m_buffList->getChildAt(index++)->as<GComponent>();
        if (const auto* buff = config.find<mugen::conf::battle::BuffDef>(instance.buffId))
            item->getChild("icon")->setIcon(configIconString(buff->presentation.icon));
        item->getChild("time")->setText(instance.stacks > 1 ? fmt::format("{}", instance.stacks) : std::string());
    }
}

void BattleHudPanel::updateTarget(mugen::Entity /*player*/)
{
    const auto target = m_battle.lastHurtTarget();
    const auto barView   = mugen::sim::view::readTargetBar(m_battle.world(), target);
    const bool hasTarget = barView.valid;
    const bool isBoss    = hasTarget && barView.roleType == mugen::EntityRoleType::kBoss;
    m_targetBar->setVisible(hasTarget && !isBoss);
    m_bossBar->setVisible(isBoss);
    if (!hasTarget)
        return;
    GComponent* bar = isBoss ? m_bossBar : m_targetBar;
    setProgress(bar->getChild("hpBar")->as<GProgressBar>(), barView.hp, barView.maxHp);
    bar->getChild("level")->setText(fmt::format("Lv.{}", barView.level));
    if (m_targetRoleId == barView.roleId)
        return;
    m_targetRoleId = barView.roleId;
    bar->getChild("name")->setText(fmt::format("#{}", barView.roleId));
    if (isBoss)
        if (const auto* role = mugen::conf::Config::instance().find<mugen::conf::battle::RoleDef>(barView.roleId))
            bar->getChild("portrait")->setIcon(role->headImage);
}

}  // namespace gameui
