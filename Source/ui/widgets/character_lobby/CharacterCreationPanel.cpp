#include "CharacterCreationPanel.h"
#include "ui/screens/CharacterLobbyScreen.h"
#include "mugen/render/spine/MgSkeletonAnimation.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "core/audio/AudioManager.h"
#include "CharacterCreationChooseClouthPanel.h"
#include "fairygui/GLoader3D.h"

#include <cstring>

namespace gameui
{

namespace
{

const mugen::conf::CreateRoleConfig* findCreateRole(mugen::CharacterClass cls)
{
    return mugen::conf::Config::instance().find<mugen::conf::CreateRoleConfig>(static_cast<int32_t>(cls));
}

const char* roleButtonName(mugen::CharacterClass cls)
{
    switch (cls)
    {
    case mugen::CharacterClass::kSwordman:
        return "n0";
    case mugen::CharacterClass::kRanger:
        return "n1";
    case mugen::CharacterClass::kMage:
        return "n3";
    case mugen::CharacterClass::kUnknown:
        return nullptr;
    }
    return nullptr;
}

}  // namespace

void CharacterCreationPanel::onCreate()
{
    game::AudioManager::getInstance()->pauseBGM();

    auto backButton = this->getChild<GButton>("backButton");
    addClickListener(backButton, [this](EventContext*) { onBack(); });

    auto container = this->getChild<GLoader>("container")->getComponent();

    m_roleTypeSelector = container->getChild("roleTypeSelector")->as<GComponent>();
    m_selectableClasses = mugen::character_class::selectableClasses();
    m_roleTypeButtons.assign(m_selectableClasses.size(), nullptr);
    // 先隐藏全部职业按钮（n0..nN），再只显示配置中启用的职业。
    for (int32_t i = 0; i < m_roleTypeSelector->numChildren(); ++i)
    {
        auto* child = m_roleTypeSelector->getChildAt(i);
        if (!child->name.empty() && child->name[0] == 'n' && dynamic_cast<GButton*>(child))
            child->setVisible(false);
    }
    for (size_t i = 0; i < m_selectableClasses.size(); ++i)
    {
        const char* buttonName = roleButtonName(m_selectableClasses[i]);
        auto* btn = buttonName ? dynamic_cast<GButton*>(m_roleTypeSelector->getChild(buttonName)) : nullptr;
        if (!btn)
        {
            AXLOGE("CharacterCreationPanel: no role button exists for class {}",
                   static_cast<int32_t>(m_selectableClasses[i]));
            continue;
        }
        m_roleTypeButtons[i] = btn;
        btn->setVisible(true);
        this->addClickListener(btn, [this, i](EventContext* context) {
            this->onClickRoleTypeButton(context, static_cast<int32_t>(i));
        });
    }

    // 创建角色按钮
    auto createButton = container->getChild("createButton")->as<GButton>();
    this->addClickListener(createButton, AX_CALLBACK_1(CharacterCreationPanel::onClickCreateButton, this));

    this->updateUI();
}

void CharacterCreationPanel::onDestroy()
{
    game::AudioManager::getInstance()->resumeBGM();
}

void CharacterCreationPanel::updateUI()
{
    for (int32_t i = 0; i < static_cast<int32_t>(m_roleTypeButtons.size()); ++i)
    {
        auto* btn = m_roleTypeButtons[static_cast<size_t>(i)];
        if (!btn || !btn->isVisible())
            continue;
        btn->setTouchable(i != m_curRoleTypeIndex);
        btn->setSelected(i == m_curRoleTypeIndex);
    }

    if (m_curRoleTypeIndex < 0 || m_curRoleTypeIndex >= static_cast<int32_t>(m_selectableClasses.size()))
    {
        AXLOGE("CharacterCreationPanel: selected class index is invalid");
        return;
    }
    const auto cls = m_selectableClasses[static_cast<size_t>(m_curRoleTypeIndex)];
    const auto* row = findCreateRole(cls);
    if (!row)
    {
        AXLOGE("CharacterCreationPanel: create_role row missing for selected class");
        return;
    }

    auto container = this->getChild<GLoader>("container")->getComponent();

    if (auto* awakenLabel = container->getChild("n3"))
        awakenLabel->setVisible(false);

    for (int32_t i = 0; i < 3; ++i)
    {
        if (auto* professionButton = container->getChild("professionButton" + std::to_string(i)))
            professionButton->setVisible(false);
    }

    auto textName = container->getChild("textName")->as<GTextField>();
    textName->setText(row->name);

    auto textDesc = container->getChild("textDesc")->as<GTextField>();
    textDesc->setText(row->description);

    auto cStar = container->getController("c_star");
    cStar->setSelectedIndex(row->difficulty);

    auto loaderAvatar = container->getChild("loaderAvatar")->as<GLoader3D>();
    loaderAvatar->setContent(nullptr);

    auto weakThis = this->weak_from_this();
    mugen::MgSkeletonAnimation::createFromCacheAsync(
        row->previewSpineId,
        [weakThis, loaderAvatar, roleTypeIndex = m_curRoleTypeIndex](mugen::MgSkeletonAnimation* skeletonAnimation) {
        if (!skeletonAnimation)
        {
            AXLOGW("CharacterCreationPanel: async profession spine failed");
            return;
        }
        // 控件退出后可能仍被外部持有，此时预览节点已经释放。
        const auto panel = std::static_pointer_cast<CharacterCreationPanel>(weakThis.lock());
        if (!panel || !panel->getContent() || roleTypeIndex != panel->m_curRoleTypeIndex)
            return;

        const auto* loadedRow = findCreateRole(panel->m_selectableClasses[static_cast<size_t>(roleTypeIndex)]);
        if (!loadedRow)
            return;

        skeletonAnimation->setPosition(ax::Vec2(loaderAvatar->getWidth() * 0.5f, -loaderAvatar->getHeight()) +
                                       ax::Vec2(loadedRow->previewOffsetX.toFloatForRender(),
                                                loadedRow->previewOffsetY.toFloatForRender()));
        skeletonAnimation->setScale(loadedRow->previewScaleX.toFloatForRender(),
                                    loadedRow->previewScaleY.toFloatForRender());
        if (skeletonAnimation->findAnimation("chuxian"))
        {
            std::string animationName = loadedRow->previewAnim;
            skeletonAnimation->setAnimation(0, "chuxian", false);
            skeletonAnimation->setCompleteListener(
                [skeletonAnimation, animationName](const mugen::MgTrackEntry& entry) {
                if (entry.animationName() && std::strcmp(entry.animationName(), "chuxian") == 0)
                {
                    skeletonAnimation->setAnimation(0, animationName, true);
                    skeletonAnimation->setCompleteListener(nullptr);
                }
            });
        }
        else
        {
            skeletonAnimation->setAnimation(0, loadedRow->previewAnim, true);
        }

        loaderAvatar->setContent(skeletonAnimation);
    });
}

bool CharacterCreationPanel::canInteract() const
{
    const auto* lobby = dynamic_cast<CharacterLobbyScreen*>(m_ownerScreen);
    return getState() == UIState::Visible && lobby && lobby->isCurrentSession() &&
           getUIManager()->getTopRenderedWidget() == this && !getUIManager()->backBlocked();
}

void CharacterCreationPanel::onClickCreateButton(EventContext* context)
{
    if (!canInteract())
        return;
    if (m_curRoleTypeIndex < 0 || m_curRoleTypeIndex >= static_cast<int32_t>(m_selectableClasses.size()))
    {
        AXLOGE("CharacterCreationPanel: refusing creation for invalid class selection");
        return;
    }

    const auto cls = m_selectableClasses[static_cast<size_t>(m_curRoleTypeIndex)];
    if (!getUIManager()->open<CharacterCreationChooseClouthPanel>(cls).expired())
        close();
}

void CharacterCreationPanel::onBack()
{
    if (canInteract())
        close();
}

void CharacterCreationPanel::onClickRoleTypeButton(EventContext* context, int32_t index)
{
    if (!canInteract())
        return;
    if (index < 0 || index >= static_cast<int32_t>(m_selectableClasses.size()))
    {
        AXLOGE("CharacterCreationPanel: refusing invalid class selection");
        return;
    }

    if (m_curRoleTypeIndex == index)
        return;

    m_curRoleTypeIndex = index;
    updateUI();
}

}  // namespace gameui
