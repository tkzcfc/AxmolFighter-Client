#include "ui/battle/BattleHudPanel.h"

#include "LaunchOptions.h"
#include "axmol.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/input/InputTypes.h"
#include "mugen/sim/view/HudView.h"
#include "rapidjson/document.h"
#include "rapidjson/error/en.h"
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

// 名称资源以角色配置标识为键；未导出的名称保持空白。
class RoleNameCache
{
public:
    // 加载并校验角色名称表。
    RoleNameCache()
    {
        constexpr auto path = "/UI/role_name.json";
        const auto text = ax::FileUtils::getInstance()->getStringFromFile(path);
        if (text.empty())
        {
            AXLOGE("BattleHudPanel: cannot read {}", path);
            m_document.SetObject();
            return;
        }
        m_document.Parse<rapidjson::kParseValidateEncodingFlag>(text.data(), text.size());
        if (m_document.HasParseError())
        {
            AXLOGE("BattleHudPanel: cannot parse {} at offset {}: {}", path, m_document.GetErrorOffset(),
                   rapidjson::GetParseError_En(m_document.GetParseError()));
            m_document.SetObject();
            return;
        }
        if (!m_document.IsObject())
        {
            AXLOGE("BattleHudPanel: expected an object in {}", path);
            m_document.SetObject();
            return;
        }
        for (const auto& member : m_document.GetObject())
        {
            int32_t roleId = 0;
            const char* begin = member.name.GetString();
            const char* end = begin + member.name.GetStringLength();
            const auto [parsedEnd, error] = std::from_chars(begin, end, roleId);
            if (error != std::errc{} || parsedEnd != end || !member.value.IsString())
            {
                AXLOGE("BattleHudPanel: invalid role name entry in {}", path);
                m_document.SetObject();
                return;
            }
        }
    }

    // 返回角色名称；表中没有该角色时返回空文本。
    std::string name(int32_t roleId) const
    {
        const auto key = std::to_string(roleId);
        const auto member = m_document.FindMember(key.c_str());
        if (member == m_document.MemberEnd())
            return {};
        return {member->value.GetString(), member->value.GetStringLength()};
    }

private:
    rapidjson::Document m_document;
};

// 读取按角色配置标识索引的本地化名称。
std::string roleName(int32_t roleId)
{
    static const RoleNameCache cache;
    return cache.name(roleId);
}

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

// 目标血条优先显示当前分段；未配置分段时仍显示总生命比例。
void setTargetProgress(GProgressBar* bar, const mugen::sim::view::TargetBarView& view)
{
    if (view.currentSegmentMax > mugen::Fixed{})
    {
        setProgress(bar, view.currentSegmentHp, view.currentSegmentMax);
        return;
    }
    setProgress(bar, view.hp, view.maxHp);
}

}  // namespace

BattleHudPanel::BattleHudPanel(IBattleMode& battle) : m_battle(battle), m_touchInput(m_battle.touchInput()) {}

void BattleHudPanel::onCreate()
{
    m_playerStatus = getChild<GComponent>("playerStatus");
    m_playerHp     = m_playerStatus->getChild("hpBar")->as<GProgressBar>();
    m_playerMp     = m_playerStatus->getChild("mpBar")->as<GProgressBar>();
    m_playerEp     = m_playerStatus->getChild("rageBar")->as<GProgressBar>();
    m_comboCount      = getChild<GTextField>("comboCount");
    m_comboGrade      = getChild<GTextField>("comboGrade");
    m_comboExperience = getChild<GTextField>("comboExperience");

    auto* container = getChild<GLoader>("container")->getComponent();
    m_targetBar     = container->getChild("targetBar")->as<GComponent>();
    m_bossBar       = container->getChild("bossBar")->as<GComponent>();
    m_buffList      = container->getChild("buffList")->as<GList>();
    m_targetBar->setVisible(false);
    m_bossBar->setVisible(false);
    m_buffList->removeChildrenToPool();

    addClickListener(getChild<GButton>("pauseButton"), AX_CALLBACK_1(BattleHudPanel::onClickPause, this));
    bindSkillButtons();
    bindJoystick();
    m_touchInput.setCancelCallback([this]() { clearTouchOwners(); });
    syncWarningTouch();
}

void BattleHudPanel::onDestroy()
{
    m_touchInput.cancel();
    m_touchInput.setCancelCallback({});
}

void BattleHudPanel::syncWarningTouch()
{
    m_touchInput.syncWarning(mugen::sim::view::readBossWarning(m_battle.world()));
}

void BattleHudPanel::clearTouchOwners()
{
    m_joystick.release();
    for (auto& binding : m_fixedButtons)
        binding.touch = {};
    for (auto& binding : m_skillButtons)
        binding.touch = {};
    m_pager.releaseAllHeld();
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
    for (size_t i = 0; i < m_fixedButtons.size(); ++i)
        if (m_fixedButtons[i].entry.has_value())
            bindFixedButton(i);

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

void BattleHudPanel::bindFixedButton(size_t buttonIndex)
{
    auto* button = m_fixedButtons[buttonIndex].button;
    button->addEventListener(UIEventType::TouchBegin, [this, buttonIndex](EventContext* context) {
        syncWarningTouch();
        auto& binding = m_fixedButtons[buttonIndex];
        if (m_touchInput.beginButton(binding.touch, binding.key, context->getInput()->getTouchId()))
            context->captureTouch();
    });
    button->addEventListener(UIEventType::TouchEnd, [this, buttonIndex](EventContext* context) {
        auto& binding = m_fixedButtons[buttonIndex];
        m_touchInput.endButton(binding.touch, context->getInput()->getTouchId());
    });
}

void BattleHudPanel::bindSkillButton(size_t skillIndex)
{
    auto* button = m_skillButtons[skillIndex].button;
    button->addEventListener(UIEventType::TouchBegin, [this, skillIndex](EventContext* context) {
        syncWarningTouch();
        auto& binding = m_skillButtons[skillIndex];
        if (!binding.entry.has_value() || binding.key == InputKey::None)
            return;
        if (!m_touchInput.beginButton(binding.touch, binding.key, context->getInput()->getTouchId()))
            return;
        context->captureTouch();
        m_pager.setHeld(binding.key, true);
    });
    button->addEventListener(UIEventType::TouchEnd, [this, skillIndex](EventContext* context) {
        auto& binding = m_skillButtons[skillIndex];
        if (m_touchInput.endButton(binding.touch, context->getInput()->getTouchId()))
            m_pager.setHeld(binding.key, false);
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
    syncWarningTouch();
    if (!m_touchInput.enabled())
        return;
    if (m_pager.pageCount() > 1)
        for (auto& binding : m_skillButtons)
            m_touchInput.cancelButton(binding.touch);
    for (const InputKey key : m_pager.switchToNextPage())
        m_touchInput.setKey(key, false);
    applyCurrentHotbarPage();
    updateSkills(m_battle.localPlayer());
}

void BattleHudPanel::bindJoystick()
{
    auto* joystick = dynamic_cast<GComponent*>(getContent()->getChild("joystick"));
    if (!m_joystick.bind(
            joystick,
            [this](mugen::sim::DirectionKey key, bool pressed) {
                m_battle.setDirectionKey(key, pressed, InputSource::Touch);
            },
            [this]() {
                syncWarningTouch();
                return m_touchInput.enabled();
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
    syncWarningTouch();
    const auto player = m_battle.localPlayer();
    updateCombo(player);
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
    setProgress(m_playerEp, hud.ep, hud.maxEp);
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
    {
        m_targetRoleId.reset();
        m_namedTargetBar = nullptr;
        return;
    }
    GComponent* bar = isBoss ? m_bossBar : m_targetBar;
    setTargetProgress(bar->getChild("hpBar")->as<GProgressBar>(), barView);
    bar->getChild("level")->setText(fmt::format("Lv.{}", barView.level));
    // Integration note: TargetBarView owns the projected segment facts; this UI must not rebuild them from HP.
    const int64_t totalLayers = int64_t{barView.hpBarCount} * barView.hpBarMultiplier;
    const bool hasRemainingLayers = barView.remainingLayers > 0 && barView.hpBarCount > 0 &&
                                    barView.hpBarMultiplier > 0 && totalLayers > 0;
    bar->getChild("layers")->setText(hasRemainingLayers
                                          ? fmt::format("{}/{}", barView.remainingLayers, totalLayers)
                                          : std::string());
    if (m_targetRoleId == barView.roleId && m_namedTargetBar == bar)
        return;
    m_targetRoleId = barView.roleId;
    m_namedTargetBar = bar;
    bar->getChild("name")->setText(roleName(barView.roleId));
    if (isBoss)
        if (const auto* role = mugen::conf::Config::instance().find<mugen::conf::battle::RoleDef>(barView.roleId))
            bar->getChild("portrait")->setIcon(role->headImage);
}

// 显示战斗模拟提供的当前连击摘要。
void BattleHudPanel::updateCombo(mugen::Entity player)
{
    const auto room = mugen::sim::view::readBattleRoom(m_battle.world(), player);
    const bool active = room.comboCount > 0 || room.comboExperience > mugen::Fixed{};
    m_comboCount->setVisible(active);
    m_comboGrade->setVisible(active);
    m_comboExperience->setVisible(active);
    if (!active)
        return;
    m_comboCount->setText(fmt::format("{} 连击", room.comboCount));
    m_comboGrade->setText(fmt::format("评价 {}", room.comboGrade));
    m_comboExperience->setText(fmt::format("经验 {:.1f}", room.comboExperience.toFloatForRender()));
}

}  // namespace gameui
