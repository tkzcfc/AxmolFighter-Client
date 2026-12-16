#include "ui/battle/BattleHudPanel.h"

#include "LaunchOptions.h"
#include "axmol.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/SkillTables.h"
#include "mugen/sim/input/InputTypes.h"
#include "mugen/sim/view/HudView.h"
#include "rapidjson/document.h"
#include "rapidjson/error/en.h"
#include "ui/battle/BattleMode.h"
#include "ui/battle/BattleTextPresentation.h"
#include "ui/battle/NetBattleMode.h"
#include "ui/widgets/common/MessageDialog.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <set>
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
        for (const auto& member : m_document.GetObj())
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

BattleHudPanel::~BattleHudPanel() = default;

void BattleHudPanel::setLeaveHandler(std::function<void()> handler)
{
    m_leave = std::move(handler);
    auto* back = UIPackage::createObject("Common_Base", "ButtonBack")->as<GButton>();
    back->name = "battleBack";
    back->setPosition(getRoot()->getWidth() - back->getWidth() - 16, 12);
    back->addRelation(getRoot(), RelationType::Right_Right);
    getRoot()->addChild(back);
    addClickListener(back, [this](EventContext*) {
        if (getUIManager()->getTopRenderedWidget() == this)
            getUIManager()->requestBack();
    });
}

void BattleHudPanel::onBack()
{
    if (m_leave)
        m_leave();
}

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
    bindAutoButton();
    bindSkillButtons();
    // 神器槽独立绑定：装配栏为空导致上方提前返回时仍须执行。
    bindArtifactButtons();
    bindPartyHud();
    bindJoystick();
    layoutTouchControls();
    // 只在此处绑定一次 battleText；文本表现借用其子节点直到 onDestroy。
    m_textPresentation = std::make_unique<BattleTextPresentation>(*getChild<GComponent>("battleText"));
    m_textEpoch        = m_battle.textEpoch();
    m_touchInput.setCancelCallback([this]() { clearTouchOwners(); });
    syncWarningTouch();
}

void BattleHudPanel::onDestroy()
{
    // 借用节点的拥有者必须先于 UIWidget 移除节点/卸载包销毁。
    m_textPresentation.reset();
    m_touchInput.cancel();
    m_touchInput.setCancelCallback({});

    // 捕获中的节点在摘下后仍可能收到 Move / End，不能让它们再访问已销毁的 HUD。
    const auto unbindTouch = [](GObject* node) {
        node->removeEventListener(UIEventType::TouchBegin);
        node->removeEventListener(UIEventType::TouchMove);
        node->removeEventListener(UIEventType::TouchEnd);
    };
    for (auto& binding : m_fixedButtons)
        unbindTouch(binding.button);
    for (auto& binding : m_skillButtons)
        unbindTouch(binding.button);
    for (auto& binding : m_artifactButtons)
        if (binding.button)
            unbindTouch(binding.button);
    if (auto* joystick = dynamic_cast<GComponent*>(getContent()->getChild("joystick")))
        if (auto* area = joystick->getChild("touchArea"))
            unbindTouch(area);
}

void BattleHudPanel::syncWarningTouch()
{
    m_touchInput.syncWarning(mugen::sim::view::readBossWarning(m_battle.hudWorld()));
}

void BattleHudPanel::clearTouchOwners()
{
    m_joystick.release();
    for (auto& binding : m_fixedButtons)
        binding.touch = {};
    for (auto& binding : m_skillButtons)
        binding.touch = {};
    for (auto& binding : m_artifactButtons)
        binding.touch = {};
    m_pager.releaseAllHeld();
}

void BattleHudPanel::bindSkillButtons()
{
    const auto& world = m_battle.hudWorld();
    const auto player = m_battle.hudLocalPlayer();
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
    AXASSERT(m_skillButtons.size() == static_cast<size_t>(mugen::conf::kHotbarPageNodeCount),
             "BattleHudPanel: published skill node count must match the hotbar page capacity");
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

void BattleHudPanel::layoutTouchControls()
{
    const auto safeArea = ax::Director::getInstance()->getSafeAreaRect();
    auto* uiRoot = GRoot::getInstance();
    auto* content = getContent();
    const auto topLeft = content->globalToLocal(uiRoot->worldToRoot({safeArea.getMinX(), safeArea.getMaxY()}));
    const auto bottomRight = content->globalToLocal(uiRoot->worldToRoot({safeArea.getMaxX(), safeArea.getMinY()}));
    const float left = std::max(0.0f, topLeft.x);
    const float top = std::max(0.0f, topLeft.y);
    const float right = std::min(content->getWidth(), bottomRight.x);
    const float bottom = std::min(content->getHeight(), bottomRight.y);
    const std::array<float, 4> bounds{left, top, right, bottom};
    // 按下效果也会修改按钮缩放；安全区未变化时不覆盖其交互动画。
    if (m_touchLayoutBounds.has_value() && *m_touchLayoutBounds == bounds)
        return;
    m_touchLayoutBounds = bounds;
    const float scale = std::min({1.0f, (right - left) / 1280.0f, (bottom - top) / 720.0f});

    auto* pad = getChild<GComponent>("skillPad");
    pad->setScale(scale, scale);
    pad->setPosition(right - (pad->getWidth() + 16.0f) * scale, bottom - (pad->getHeight() + 16.0f) * scale);
    auto* joystick = getChild<GComponent>("joystick");
    joystick->setScale(scale, scale);
    joystick->setPosition(left + 16.0f * scale, bottom - (joystick->getHeight() + 16.0f) * scale);

    const std::array<std::pair<GTextField*, float>, 3> comboRows = {
        std::pair{m_comboCount, 60.0f}, std::pair{m_comboGrade, 100.0f}, std::pair{m_comboExperience, 128.0f}};
    for (const auto& [text, y] : comboRows)
    {
        text->setScale(scale, scale);
        text->setPosition(right - (text->getWidth() + 28.0f) * scale, top + y * scale);
    }

    const float center = (left + right) * 0.5f;
    for (size_t i = 0; i < m_artifactButtons.size(); ++i)
    {
        auto* button = m_artifactButtons[i].button;
        if (!button)
            continue;
        button->setScale(scale, scale);
        button->setPosition(center + (i == 0 ? -100.0f : 12.0f) * scale,
                            bottom - (button->getHeight() + 32.0f) * scale);
    }
}

void BattleHudPanel::bindFixedButton(size_t buttonIndex)
{
    auto* button = m_fixedButtons[buttonIndex].button;
    button->addEventListener(UIEventType::TouchBegin, [this, buttonIndex](EventContext* context) {
        syncWarningTouch();
        if (m_battle.gameplayControlsFrozen())
            return;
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
        if (m_battle.gameplayControlsFrozen())
            return;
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

// 绑定神器活动槽两格按钮：独立数组保存，不进入固定/装配栏容器，也不参与翻页。
// 发布包尚未包含节点时整体跳过（与摇杆同族的容错），不阻塞其余 HUD。
void BattleHudPanel::bindArtifactButtons()
{
    GObject* const first  = getContent()->getChild("artifact1");
    GObject* const second = getContent()->getChild("artifact2");
    if (!first || !second)
    {
        static bool s_warnedMissingArtifactButtons = false;
        if (!s_warnedMissingArtifactButtons)
        {
            s_warnedMissingArtifactButtons = true;
            AXLOGW("BattleHudPanel: artifact buttons are missing in published Screen_Battle.fui; skipping artifact slots");
        }
        return;
    }

    const std::array<std::pair<GObject*, InputKey>, 2> layout = {
        std::pair{first, InputKey::Artifact1}, std::pair{second, InputKey::Artifact2}};
    for (size_t i = 0; i < m_artifactButtons.size(); ++i)
    {
        auto& binding = m_artifactButtons[i];
        binding.button = layout[i].first->as<GButton>();
        // 图标走 GButton::setIcon 驱动模板内的 icon(GLoader) 子节点，与技能按钮槽一致；标题恒为空。
        binding.cdMask = binding.button->getChild("cdMask")->as<GLoader>();
        binding.cdText = binding.button->getChild("cd")->as<GTextField>();
        binding.key    = layout[i].second;
        binding.cdMask->setVisible(false);
        binding.cdMask->setFillAmount(1.0f);
        binding.cdText->setText("");
        binding.button->setTitle("");
        binding.button->setAlpha(1.0f);
        binding.button->addEventListener(UIEventType::TouchBegin, [this, i](EventContext* context) {
            syncWarningTouch();
            if (m_battle.gameplayControlsFrozen())
                return;
            auto& binding = m_artifactButtons[i];
            if (m_touchInput.beginButton(binding.touch, binding.key, context->getInput()->getTouchId()))
                context->captureTouch();
        });
        binding.button->addEventListener(UIEventType::TouchEnd, [this, i](EventContext* context) {
            auto& binding = m_artifactButtons[i];
            m_touchInput.endButton(binding.touch, context->getInput()->getTouchId());
        });
    }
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
    if (m_battle.gameplayControlsFrozen())
        return;
    syncWarningTouch();
    if (!m_touchInput.enabled())
        return;
    if (m_pager.pageCount() > 1)
        for (auto& binding : m_skillButtons)
            m_touchInput.cancelButton(binding.touch);
    for (const InputKey key : m_pager.switchToNextPage())
        m_touchInput.setKey(key, false);
    applyCurrentHotbarPage();
    updateSkills(m_battle.hudLocalPlayer());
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
                return m_touchInput.enabled() && !m_battle.gameplayControlsFrozen();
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
    if (m_battle.gameplayControlsFrozen() || getUIManager()->getTopRenderedWidget() != this)
        return;
    const bool online = dynamic_cast<NetBattleMode*>(&m_battle) != nullptr;
    m_pause = MessageDialog::show(online ? "联网战斗仍在进行。" : "游戏已暂停");
    if (!m_pause.expired())
    {
        m_paused = true;
        m_battle.setControlsBlocked(true);
        m_battle.setPaused(true);
    }
}

void BattleHudPanel::dismissPause()
{
    if (!m_paused)
        return;
    if (auto dialog = m_pause.lock())
        dialog->dismiss();
    m_pause.reset();
    m_paused = false;
    m_battle.setPaused(false);
    m_battle.setControlsBlocked(false);
}

// 绑定自动战斗开关：发布包尚未包含节点时警告一次并整体跳过，不阻塞其余 HUD。
void BattleHudPanel::bindAutoButton()
{
    GObject* const node = getContent()->getChild("autoButton");
    if (!node)
    {
        static bool s_warnedMissingAutoButton = false;
        if (!s_warnedMissingAutoButton)
        {
            s_warnedMissingAutoButton = true;
            AXLOGW("BattleHudPanel: autoButton is missing in published Screen_Battle.fui; skipping auto-fight switch");
        }
        return;
    }
    m_autoButton = node->as<GButton>();
    // 不是模拟输入：普通点击回调即可，不走 BattleTouchInput / InputKey 发射。
    addClickListener(m_autoButton, AX_CALLBACK_1(BattleHudPanel::onClickAutoFight, this));
}

void BattleHudPanel::onClickAutoFight(EventContext* /*context*/)
{
    if (m_battle.gameplayControlsFrozen())
        return;
    m_battle.setAutoFightEnabled(!m_battle.isAutoFightEnabled());
}

// 绑定队友栏：与其它 HUD 必备节点同级。
void BattleHudPanel::bindPartyHud()
{
    m_partyHud = getChild<GComponent>("partyHud");
    m_partyHudList = m_partyHud->getChild("memberList")->as<GList>();
    m_partyHud->setVisible(false);
}

// 组队副本时逐帧投影队友血量/倒下/队长标记；决斗与本地战斗保持隐藏。
void BattleHudPanel::updatePartyHud()
{
    auto* net = dynamic_cast<NetBattleMode*>(&m_battle);
    if (!net || net->kind() != NetBattleKind::PartyDungeon || !net->isStarted())
    {
        m_partyHud->setVisible(false);
        return;
    }
    m_partyHud->setVisible(true);
    if (m_partyRoster != net->roster())
    {
        m_partyRoster = net->roster();
        rebuildPartyRows(m_partyRoster, net->localSlot());
    }
    for (auto& row : m_partyRows)
    {
        const auto entity = mugen::sim::view::playerEntity(m_battle.hudWorld(), row.slot);
        const auto hud = mugen::sim::view::readPlayerHud(m_battle.hudWorld(), entity);
        // 倒下 = 有效读数且生命不大于 0；读数缺失（未入场）维持 alive 显示，不虚构掉线状态。
        row.stateController->setSelectedPage(hud.valid && hud.hp <= mugen::Fixed{} ? "down" : "alive");
        if (hud.valid)
            setProgress(row.hpBar, hud.hp, hud.maxHp);
        row.leaderMark->setVisible(row.playerId == net->captainPlayerId());
    }
}

// 名单变化时整行重建；本机槽位不重复入列（自身状态由 playerStatus 呈现）。
void BattleHudPanel::rebuildPartyRows(const std::vector<NetBattleRosterPlayer>& roster, std::uint32_t localSlot)
{
    m_partyRows.clear();
    m_partyHudList->removeChildrenToPool();
    m_partyHudList->getItemPool()->clear();
    for (const auto& player : roster)
    {
        if (player.slot == localSlot)
            continue;
        PartyHudRow row;
        row.slot = player.slot;
        row.playerId = player.playerId;
        row.item = m_partyHudList->addItemFromPool()->as<GComponent>();
        row.nameText = row.item->getChild("memberNameText")->as<GTextField>();
        row.hpBar = row.item->getChild("hpBar")->as<GProgressBar>();
        row.leaderMark = row.item->getChild("leaderMark")->as<GTextField>();
        row.stateController = row.item->getController("state");
        row.nameText->setText(player.name);
        row.stateController->setSelectedPage("alive");
        m_partyRows.push_back(row);
    }
}

// 逐帧同步自动开关显示。设计冻结的机制是标题互换：
// autoButton 为普通标题按钮（无选中态皮肤、无 selectedTitle），以标题文本表达开关。
void BattleHudPanel::updateAutoButton()
{
    if (!m_autoButton)
        return;
    if (!m_battle.isAutoFightSupported())
    {
        // 联网战斗不支持自动战斗：隐藏并禁触控。
        m_autoButton->setVisible(false);
        m_autoButton->setTouchable(false);
        return;
    }
    m_autoButton->setVisible(true);
    m_autoButton->setTouchable(true);
    // 自动可能被物理输入或终态悄悄解除，每帧投影事实，不缓存。
    // XML 默认标题即「自动：关」，与默认关闭一致，无需初始改写。
    m_autoButton->setTitle(m_battle.isAutoFightEnabled() ? "自动：开" : "自动：关");
}

void BattleHudPanel::onUpdate(float dt)
{
    if (m_paused)
    {
        auto dialog = m_pause.lock();
        if (!dialog || dialog->getState() == UIState::None)
            dismissPause();
    }
    const auto delivery = m_battle.delivery();
    refreshHud(dt);
    if (!m_revealed)
        return;
    showTransition(delivery.ack != PresentationAck::Presented && m_battle.hasPublishedPresentation());
    if (delivery.ack == PresentationAck::Presented && delivery.awaitingReveal)
        m_battle.acknowledgeReveal(delivery.batch);
}

void BattleHudPanel::showTransition(bool visible)
{
    if (visible == (m_transition && m_transition->isVisible()))
        return;
    if (!m_transition)
    {
        m_transition = GComponent::create();
        m_transition->name = "roomTransition";
        m_transition->setTouchable(false);
        m_transition->setSize(286, 56);
        getRoot()->addChild(m_transition);
        m_transition->setPosition((getRoot()->getWidth() - 286) / 2, getRoot()->getHeight() * 0.69f);
        m_transition->addRelation(getRoot(), RelationType::Center_Center);
        m_transition->addRelation(getRoot(), RelationType::Middle_Middle);
        auto* shade = GGraph::create();
        shade->drawRect(286, 56, 0, ax::Color4F::BLACK, ax::Color4F(0.04f, 0.07f, 0.12f, 0.86f));
        m_transition->addChild(shade);
        auto* label = GBasicTextField::create();
        label->setAutoSize(AutoSizeType::NONE);
        label->setSize(286, 56);
        auto& format = *label->getTextFormat();
        format.face = "fonts/font-normal.ttf";
        format.fontSize = 24;
        format.color = ax::Color3B::WHITE;
        format.align = ax::TextHAlignment::CENTER;
        format.verticalAlign = ax::TextVAlignment::CENTER;
        label->applyTextFormat();
        label->setText("正在换房…");
        m_transition->addChild(label);
    }
    m_transition->setVisible(visible);
    for (const char* name : {"joystick", "skillPad", "artifact1", "artifact2", "autoButton"})
        if (auto* control = getContent()->getChild(name))
            control->setAlpha(visible ? 0.35f : 1.0f);
}

void BattleHudPanel::refreshHud(float dt)
{
    layoutTouchControls();
    // 纪元与文本交付先于玩家视图有效性判断：缺数据时仍须清空或推进已接受的文本。
    if (m_battle.textPresentationRevealed())
    {
        const auto epoch = m_battle.textEpoch();
        if (epoch != m_textEpoch)
        {
            m_textEpoch = epoch;
            m_textPresentation->clear();
        }
        auto textBatch = m_battle.takeTextBatch();
        if (!textBatch.empty())
            m_textPresentation->accept(textBatch, m_battle.hudLocalPlayer());
        m_textPresentation->update(static_cast<double>(dt));
    }

    syncWarningTouch();
    updateAutoButton();
    updatePartyHud();
    const auto player = m_battle.hudLocalPlayer();
    updateCombo(player);
    if (!mugen::sim::view::readPlayerHud(m_battle.hudWorld(), player).valid)
    {
        // 玩家视图无效时收起神器槽，避免保留上一帧的占用显示，也释放残留的神器触屏按下。
        hideArtifactSlots();
        return;
    }
    updatePlayer(player);
    updateSkills(player);
    updateArtifacts(player);
    updateBuffs(player);
    updateTarget(player);
}

void BattleHudPanel::updatePlayer(mugen::Entity player)
{
    const auto hud = mugen::sim::view::readPlayerHud(m_battle.hudWorld(), player);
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
    const auto cooldown = mugen::sim::view::readSlotCooldown(m_battle.hudWorld(), player, *binding.entry);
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

// 收起并复位两个神器槽：隐藏、清空图标/标题/冷却、复位灰度/透明度/遮罩，并取消未结束的神器触屏按下。
void BattleHudPanel::hideArtifactSlots()
{
    for (auto& binding : m_artifactButtons)
    {
        m_touchInput.cancelButton(binding.touch);
        if (!binding.button)
            continue;
        binding.button->setVisible(false);
        binding.button->setIcon("");
        binding.button->setTitle("");
        binding.button->setGrayed(false);
        binding.button->setAlpha(1.0f);
        binding.button->setTouchable(false);
        binding.cdMask->setVisible(false);
        binding.cdMask->setFillAmount(1.0f);
        binding.cdText->setText("");
    }
}

// 刷新神器活动槽两格显示；只读取 HudView 投影的事实，不重算占用、禁用或冷却规则。
void BattleHudPanel::updateArtifacts(mugen::Entity player)
{
    const auto rows = mugen::sim::view::artifactRows(m_battle.hudWorld(), player);
    bool anyOccupied = false;
    for (const auto& row : rows)
        anyOccupied = anyOccupied || row.occupied;
    // 无神器槽组件或两行都未占用：整体收起。
    if (rows.empty() || !anyOccupied)
    {
        hideArtifactSlots();
        return;
    }

    // 有任一占用时两格都保留位置；按行序对应 slot0=Artifact1、slot1=Artifact2。
    for (size_t i = 0; i < m_artifactButtons.size(); ++i)
    {
        auto& binding = m_artifactButtons[i];
        if (!binding.button)
            continue;
        const auto& row = rows[i];
        binding.button->setVisible(true);
        binding.button->setTitle("");
        if (!row.occupied)
        {
            // 空槽：灰显占位，不可点击，无图标无冷却文本。取消按住的触屏，避免卸装后神器键仍持下。
            m_touchInput.cancelButton(binding.touch);
            binding.button->setIcon("");
            binding.button->setGrayed(true);
            binding.button->setTouchable(false);
            binding.cdMask->setVisible(false);
            binding.cdText->setText("");
            continue;
        }

        // 占用槽图标直接取武装配置的 icon 字符串；配置行或图标缺失时保持占用、留空图标并告警一次。
        std::string icon;
        if (const auto* cfg = mugen::conf::Config::instance().find<mugen::conf::ArmamentConfig>(
                {row.armamentId, row.occupation}))
            icon = cfg->icon;
        if (icon.empty())
        {
            static std::set<std::pair<int32_t, int32_t>> warnedMissingIcon;
            if (warnedMissingIcon.insert({row.armamentId, row.occupation}).second)
                AXLOGW("BattleHudPanel: armament id={} occupation={} has no icon in config; keeping the slot with a "
                       "blank icon",
                       row.armamentId, row.occupation);
        }
        binding.button->setIcon(icon);
        // 只有禁用才灰显；冷却/延迟不作为灰显理由，点击仍上送、由 sim 丢弃。禁用时取消按住的触屏，避免沉默/眩晕仍持神器键。
        if (row.disabled)
            m_touchInput.cancelButton(binding.touch);
        binding.button->setGrayed(row.disabled);
        binding.button->setTouchable(!row.disabled);
        if (row.displayActive)
        {
            // displayRemain 单位是秒（延迟优先于冷却）；HudView 无总量事实，遮罩恒满、只走数字。
            binding.cdMask->setVisible(true);
            binding.cdMask->setFillAmount(1.0f);
            const float remainSeconds = row.displayRemain.toFloatForRender();
            binding.cdText->setText(remainSeconds >= 1.0f
                                        ? fmt::format("{}", static_cast<int>(std::ceil(remainSeconds)))
                                        : fmt::format("{:.1f}", remainSeconds));
        }
        else
        {
            binding.cdMask->setVisible(false);
            binding.cdText->setText("");
        }
    }
}

void BattleHudPanel::updateBuffs(mugen::Entity player)
{
    std::vector<mugen::sim::view::ActiveBuffView> buffs;
    mugen::sim::view::collectActiveBuffs(m_battle.hudWorld(), player, buffs);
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
    const auto barView   = mugen::sim::view::readTargetBar(m_battle.hudWorld(), target);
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
    const auto room = mugen::sim::view::readBattleRoom(m_battle.hudWorld(), player);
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
