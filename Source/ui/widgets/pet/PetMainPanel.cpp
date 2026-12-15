#include "PetMainPanel.h"

#include "PetLocalState.h"
#include "ui/widgets/common/MessageDialog.h"

#include "mugen/conf/ReflectedConfig.h"
#include "mugen/render/spine/MgSkeletonAnimation.h"
#include "fairygui/UIPackage.h"

#include <fmt/format.h>

namespace gameui
{

namespace
{
const char* kItemUrl = "ui://Panel_Pet/PetItem";

bool canResolvePet(const PetLocalState& state)
{
    // 未发送和明确拒绝也会保留草稿，只有就绪时没有状态消息。
    return !state.saving() && !state.resultUnknown() && (state.hasConflict() || !state.saveMessage().empty());
}

void setItemSelectedVisual(GComponent* item, bool selected)
{
    if (auto* btn = dynamic_cast<GButton*>(item))
        btn->setSelected(selected);
    if (auto* glow = item->getChild("loaderSelectGlow"))
        glow->setVisible(selected);
}
}  // namespace

GComponent* PetMainPanel::container() const
{
    return getChild<GLoader>("container")->getComponent();
}

void PetMainPanel::onCreate()
{
    addClickListener(getChild<GButton>("btnBack"), [this](EventContext*) { onBack(); });

    auto* root      = container();
    m_itemList      = root->getChild("itemList")->as<GList>();
    m_titleText     = root->getChild("titleText")->as<GTextField>();
    m_detailText    = root->getChild("detailText")->as<GTextField>();
    m_previewSpine  = root->getChild("previewSpine")->as<GLoader3D>();
    m_btnActive     = root->getChild("btnActive")->as<GButton>();
    m_btnLevel      = root->getChild("btnLevel")->as<GButton>();
    m_btnStar       = root->getChild("btnStar")->as<GButton>();

    m_titleText->setText("宠物");
    m_detailText->setAutoSize(AutoSizeType::SHRINK);
    auto addAction = [root](float x, const char* title) {
        auto* button = UIPackage::createObject("Common_Base", "ButtonYes")->as<GButton>();
        button->setPosition(x, 652);
        button->setTitle(title);
        button->setVisible(false);
        root->addChild(button);
        return button;
    };
    m_retryPet = addAction(40, "重新提交");
    m_discardPet = addAction(220, "放弃草稿");
    addClickListener(m_retryPet, [](EventContext*) {
        auto& state = PetLocalState::instance();
        if (canResolvePet(state))
            state.retryDraft();
    });
    addClickListener(m_discardPet, [this](EventContext*) { confirmDiscard(false); });
    m_btnActive->setTitle("设为跟随");
    m_btnLevel->setTitle("升级");
    m_btnStar->setTitle("升星");

    addClickListener(m_btnActive, AX_CALLBACK_1(PetMainPanel::onClickActive, this));
    addClickListener(m_btnLevel, AX_CALLBACK_1(PetMainPanel::onClickLevel, this));
    addClickListener(m_btnStar, AX_CALLBACK_1(PetMainPanel::onClickStar, this));
    m_itemList->setDefaultItem(kItemUrl);
}

void PetMainPanel::onShow()
{
    PetLocalState::instance().ensureUnlocked();
    rebuildList();
    const std::weak_ptr<PetMainPanel> weakPanel = std::static_pointer_cast<PetMainPanel>(shared_from_this());
    m_petObserver = PetLocalState::instance().observe([weakPanel] {
        if (auto panel = weakPanel.lock(); panel && panel->getState() == UIState::Visible)
        {
            ++panel->m_petRevision;
            panel->refreshItemCells();
            panel->refreshDetail();
        }
    });
    refreshDetail();
    refreshSpinePreview();
}

void PetMainPanel::onHide()
{
    m_petObserver.reset();
}

void PetMainPanel::onDestroy()
{
    m_petObserver.reset();
    m_retryPet = nullptr;
    m_discardPet = nullptr;
    if (m_previewSpine)
        m_previewSpine->setContent(nullptr);
    m_itemList       = nullptr;
    m_titleText      = nullptr;
    m_detailText     = nullptr;
    m_previewSpine   = nullptr;
    m_btnActive      = nullptr;
    m_btnLevel       = nullptr;
    m_btnStar        = nullptr;
    m_previewSpineId = 0;
}

void PetMainPanel::onBack()
{
    confirmDiscard(true);
}

void PetMainPanel::confirmDiscard(bool leave)
{
    const auto& state = PetLocalState::instance();
    const bool unknown = state.resultUnknown();
    const bool discard = canResolvePet(state);
    if (!discard && (!leave || !unknown))
    {
        if (leave)
            close();
        return;
    }
    const auto message = unknown ? "宠物保存结果待确认。请重新登录选角核对，重登会清除未提交的草稿。现在离开吗？"
                         : leave ? "放弃宠物草稿并离开吗？取消可继续编辑。"
                                 : "放弃宠物草稿并恢复已确认的设置吗？";
    const std::weak_ptr<PetMainPanel> weakPanel = std::static_pointer_cast<PetMainPanel>(shared_from_this());
    const std::weak_ptr<void> visit = m_petObserver;
    MessageDialog::show(message, [weakPanel, visit, revision = m_petRevision, discard, leave] {
        auto panel = weakPanel.lock();
        if (!panel || visit.expired() || panel->getState() != UIState::Visible || panel->m_petRevision != revision)
            return;
        if (discard)
            PetLocalState::instance().discardDraft();
        if (leave)
            panel->close();
    }, [] {}, MessageDialog::BackPolicy::Cancel);
}

const mugen::conf::PetConfig* PetMainPanel::findConfig(int32_t petId) const
{
    return mugen::conf::Config::instance().find<mugen::conf::PetConfig>(petId);
}

void PetMainPanel::bindItem(GComponent* item, int32_t petId, bool selected)
{
    auto* icon       = item->getChild("icon")->as<GLoader>();
    const auto* cfg  = findConfig(petId);
    const auto* inst = PetLocalState::instance().find(petId);
    icon->setURL(cfg ? cfg->icon : std::string());

    const bool isActive = PetLocalState::instance().draftActiveId() == petId;
    if (auto* title = item->getChild("title"))
    {
        title->setText(fmt::format("#{} L{}★{}{}", petId, inst ? inst->level : 1, inst ? inst->star : 0,
                                   isActive ? "跟随" : ""));
    }
    setItemSelectedVisual(item, selected);
    item->setData(reinterpret_cast<void*>(static_cast<intptr_t>(petId)));
}

void PetMainPanel::rebuildList()
{
    const auto list = PetLocalState::instance().list();
    m_listIds.clear();
    m_listIds.reserve(list.size());
    for (const auto& st : list)
        m_listIds.push_back(st.configId);

    if (m_selectedId == 0 && !m_listIds.empty())
        m_selectedId = m_listIds.front();

    m_itemList->removeChildrenToPool();
    for (int32_t petId : m_listIds)
    {
        auto* item = m_itemList->addItemFromPool()->as<GComponent>();
        bindItem(item, petId, petId == m_selectedId);
        item->addClickListener([this, petId](EventContext*) { onClickItem(petId); });
    }
    refreshSelectionHighlights();
}

void PetMainPanel::refreshItemCells()
{
    // In-place rebind when membership is unchanged (level/star/active).
    // Avoid removeChildrenToPool — that resets scroll and flickers the list.
    const int n = m_itemList->numChildren();
    for (int i = 0; i < n; ++i)
    {
        auto* item    = m_itemList->getChildAt(i)->as<GComponent>();
        const auto id = static_cast<int32_t>(reinterpret_cast<intptr_t>(item->getData()));
        bindItem(item, id, id == m_selectedId);
    }
}

void PetMainPanel::refreshSelectionHighlights()
{
    const int n = m_itemList->numChildren();
    for (int i = 0; i < n; ++i)
    {
        auto* item    = m_itemList->getChildAt(i)->as<GComponent>();
        const auto id = static_cast<int32_t>(reinterpret_cast<intptr_t>(item->getData()));
        setItemSelectedVisual(item, id == m_selectedId);
    }
}

void PetMainPanel::refreshDetail()
{
    const auto& state = PetLocalState::instance();
    const bool resolve = canResolvePet(state);
    m_retryPet->setVisible(resolve);
    m_discardPet->setVisible(resolve);
    auto status = state.saveMessage();
    if (status.empty())
        status = state.activeId() ? fmt::format("已确认跟随：#{}", state.activeId()) : "已确认跟随：无";
    if (state.resultUnknown())
        status += "\n可继续编辑或离开。";
    if (!state.hasConflict() && state.activeId() != state.draftActiveId())
    {
        auto follow = [](int32_t id) { return id ? fmt::format("#{}", id) : std::string("无"); };
        status += fmt::format("\n跟随 · 已确认：{}　草稿：{}", follow(state.activeId()), follow(state.draftActiveId()));
    }
    const auto* cfg  = findConfig(m_selectedId);
    const auto* inst = PetLocalState::instance().find(m_selectedId);
    if (!cfg || !inst)
    {
        m_detailText->setText("请选择宠物\n" + status);
        return;
    }

    const bool active = state.draftActiveId() == m_selectedId;
    m_btnActive->setTitle(active ? "取消跟随" : "设为跟随");
    m_detailText->setText(fmt::format(
        "宠物 #{}　品质 {}　稀有度 {}\n等级 {}/{}　星级 {}/{}\n\n{}",
        cfg->id, cfg->quality, cfg->rare, inst->level,
        cfg->levelMax > 0 ? cfg->levelMax : PetLocalState::kMaxLevel, inst->star,
        cfg->starMax > 0 ? cfg->starMax : PetLocalState::kMaxStar, status));
}

void PetMainPanel::refreshSpinePreview()
{
    if (!m_previewSpine)
        return;

    const auto* cfg = findConfig(m_selectedId);
    if (!cfg || cfg->spineId <= 0)
    {
        m_previewSpine->setContent(nullptr);
        m_previewSpineId = 0;
        return;
    }

    if (m_previewSpineId == cfg->spineId && m_previewSpine->getContent() != nullptr)
        return;

    m_previewSpineId = cfg->spineId;
    m_previewSpine->setContent(nullptr);

    const int32_t spineId  = cfg->spineId;
    const std::string anim = cfg->spineAnim.empty() ? "stand1" : cfg->spineAnim;
    const int32_t selected = m_selectedId;
    auto weakThis          = weak_from_this();

    mugen::MgSkeletonAnimation::createFromCacheAsync(
        spineId, [weakThis, this, spineId, anim, selected](mugen::MgSkeletonAnimation* skel) {
            if (!skel)
            {
                AXLOGW("PetMainPanel: spine load failed id={}", spineId);
                return;
            }
            if (weakThis.expired())
                return;
            if (m_selectedId != selected || m_previewSpineId != spineId || !m_previewSpine)
                return;

            skel->setPosition(ax::Vec2(m_previewSpine->getWidth() * 0.5f, 40.0f));
            skel->setScale(0.75f);
            skel->setAnimation(0, anim, true);
            m_previewSpine->setContent(skel);
            AXLOGI("PetMainPanel: preview spineId={} anim={}", spineId, anim);
        });
}

void PetMainPanel::onClickItem(int32_t petId)
{
    m_selectedId = petId;
    refreshSelectionHighlights();
    refreshDetail();
    refreshSpinePreview();
}

void PetMainPanel::onClickActive(EventContext*)
{
    if (m_selectedId <= 0)
        return;
    auto& state = PetLocalState::instance();
    if (state.draftActiveId() == m_selectedId)
        state.setActive(0);
    else
        state.setActive(m_selectedId);
    // Membership unchanged — rebind labels (跟随) without list rebuild.
    refreshItemCells();
    refreshDetail();
}

void PetMainPanel::onClickLevel(EventContext*)
{
    if (m_selectedId <= 0)
        return;
    PetLocalState::instance().addLevel(m_selectedId, 1);
    refreshItemCells();
    refreshDetail();
}

void PetMainPanel::onClickStar(EventContext*)
{
    if (m_selectedId <= 0)
        return;
    PetLocalState::instance().addStar(m_selectedId, 1);
    refreshItemCells();
    refreshDetail();
}

}  // namespace gameui
