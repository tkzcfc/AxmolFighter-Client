#include "ui/battle/BattleHudPanel.h"

#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/input/ControlManagerCore.h"
#include "mugen/sim/view/HudView.h"
#include "ui/battle/BattleMode.h"
#include "ui/widgets/common/MessageDialog.h"

#include <algorithm>
#include <cmath>
#include <variant>

namespace gameui
{
namespace
{
using mugen::sim::ControlKey;

// Unwrap config icon variant; tables already store FairyGUI ui:// URLs (or int sentinel).
std::string configIconString(const std::variant<int32_t, std::string>& icon)
{
    if (const auto* path = std::get_if<std::string>(&icon))
        return *path;
    return {};
}

// 技能池槽位字母与 ControlKey 一一对应（AttackA..AttackO 对应 A..O，AttackQ 对应 P）。
bool poolSlotToControlKey(const std::string& poolSlot, uint32_t& key)
{
    if (poolSlot.size() != 1)
        return false;
    const char c = poolSlot[0];
    if (c >= 'A' && c <= 'O')
    {
        key = static_cast<uint32_t>(ControlKey::AttackA) + static_cast<uint32_t>(c - 'A');
        return true;
    }
    if (c == 'P' || c == 'Q')
    {
        key = static_cast<uint32_t>(ControlKey::AttackQ);
        return true;
    }
    return false;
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
    getChild<GComponent>("skillPad")->getChild("rageSkill")->setVisible(false);

    addClickListener(getChild<GButton>("pauseButton"), AX_CALLBACK_1(BattleHudPanel::onClickPause, this));
    bindSkillButtons();
    bindJoystick();
}

void BattleHudPanel::onDestroy()
{
    m_joystick.release();
    for (const auto& binding : m_skillButtons)
        if (!binding.m_poolSlot.empty())
            m_battle.setInput(binding.m_controlKey, false);
}

void BattleHudPanel::bindSkillButtons()
{
    const auto& world = m_battle.world();
    const auto player = m_battle.localPlayer();
    // 固定动作按钮取已学会的固定动作条目；技能按钮依次对应装配栏第 1 页的前 6 个栏位。
    const auto basicRows  = mugen::sim::view::basicActionRows(world, player);
    const auto hotbarRows = mugen::sim::view::hotbarRows(world, player);
    if (basicRows.empty() && hotbarRows.empty())
    {
        AXLOGE("BattleHudPanel: local player has no loadout; skill buttons disabled");
        return;
    }
    // 按钮来源：固定动作或装配栏下标。
    struct ButtonSource
    {
        // 按钮组件名。
        const char* name;
        // 固定动作；None 表示来源为装配栏。
        mugen::conf::EnumBasicAction action;
        // 装配栏下标（hotbar_slot 表顺序）。
        size_t hotbarIndex;
    };
    using Action = mugen::conf::EnumBasicAction;
    const std::array<ButtonSource, 9> layout = {{{"attack", Action::Attack, 0},
                                                 {"jump", Action::Sprint, 0},
                                                 {"dodge", Action::Dodge, 0},
                                                 {"skill0", Action::None, 0},
                                                 {"skill1", Action::None, 1},
                                                 {"skill2", Action::None, 2},
                                                 {"skill3", Action::None, 3},
                                                 {"skill4", Action::None, 4},
                                                 {"skill5", Action::None, 5}}};
    // 按钮绑定的技能簿槽位名与首段技能；没有来源时槽位名为空。
    auto resolve = [&](const ButtonSource& source) -> std::pair<std::string, int32_t> {
        if (source.action != Action::None)
        {
            for (const auto& row : basicRows)
                if (row.action == source.action)
                    return {row.poolSlot, row.skillId};
            return {};
        }
        if (source.hotbarIndex < hotbarRows.size())
            return {hotbarRows[source.hotbarIndex].poolSlot, hotbarRows[source.hotbarIndex].skillId};
        return {};
    };

    auto* pad = getChild<GComponent>("skillPad");
    for (const auto& source : layout)
    {
        SkillButtonBinding binding;
        binding.m_button = pad->getChild(source.name)->as<GButton>();
        binding.m_cdMask = binding.m_button->getChild("cdMask")->as<GLoader>();
        binding.m_cdText = binding.m_button->getChild("cd")->as<GTextField>();
        binding.m_cdMask->setVisible(false);
        binding.m_cdText->setText("");
        const auto [poolSlot, skillId] = resolve(source);
        if (!poolSlot.empty() && poolSlotToControlKey(poolSlot, binding.m_controlKey))
        {
            binding.m_poolSlot = poolSlot;
            const auto* attack = mugen::conf::Config::instance().find<mugen::conf::battle::SkillDef>(skillId);
            const std::string url = attack ? configIconString(attack->icon) : std::string();
            // 闪避按钮在原版使用固定的 HUD 图标，配置图标缺失时保留组件默认图标。
            if (!url.empty())
                binding.m_button->setIcon(url);
        }
        else
        {
            binding.m_button->setGrayed(true);
            binding.m_button->setTouchable(false);
        }
        m_skillButtons.push_back(binding);
    }
    for (auto& binding : m_skillButtons)
        if (!binding.m_poolSlot.empty())
            bindSkillButton(binding);
}

void BattleHudPanel::bindSkillButton(SkillButtonBinding& binding)
{
    const uint32_t key = binding.m_controlKey;
    binding.m_button->addEventListener(UIEventType::TouchBegin, [this, key](EventContext* context) {
        context->captureTouch();
        m_battle.setInput(key, true);
    });
    binding.m_button->addEventListener(UIEventType::TouchEnd,
                                       [this, key](EventContext*) { m_battle.setInput(key, false); });
}

void BattleHudPanel::bindJoystick()
{
    auto* joystick = dynamic_cast<GComponent*>(getContent()->getChild("joystick"));
    if (!m_joystick.bind(joystick, [this](ControlKey key, bool pressed) {
            m_battle.setInput(static_cast<uint32_t>(key), pressed);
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
    for (auto& binding : m_skillButtons)
    {
        if (binding.m_poolSlot.empty())
            continue;
        const auto cooldown = mugen::sim::view::readSlotCooldown(m_battle.world(), player, binding.m_poolSlot);
        binding.m_cdMask->setVisible(cooldown.cooling);
        if (!cooldown.cooling)
        {
            binding.m_cdText->setText("");
            continue;
        }
        const float remainMs = cooldown.remainMs.toFloatForRender();
        const float maxMs    = std::max(1.0f, cooldown.maxMs.toFloatForRender());
        binding.m_cdMask->setFillAmount(std::clamp(remainMs / maxMs, 0.0f, 1.0f));
        binding.m_cdText->setText(remainMs >= 1000.0f ? fmt::format("{}", static_cast<int>(std::ceil(remainMs / 1000.0f)))
                                                      : fmt::format("{:.1f}", remainMs / 1000.0f));
    }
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
