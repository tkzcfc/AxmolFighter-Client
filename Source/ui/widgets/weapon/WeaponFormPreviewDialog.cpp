#include "WeaponFormPreviewDialog.h"

#include "AppContext.h"
#include "core/event/EventDispatcher.h"
#include "ui/progress/SessionFashionAppearance.h"
#include "mugen/avatar/AvatarAccessoryRules.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/GameDef.h"
#include "ui/utils/FGUIUtils.h"

namespace gameui
{

WeaponFormPreviewDialog::WeaponFormPreviewDialog(int32_t armamentSpineId, std::string spineAnim)
    : m_armamentSpineId(armamentSpineId), m_spineAnim(std::move(spineAnim))
{
    m_options.hasBackground     = true;
    m_options.backgroundOpacity = 180;
    m_options.closeOnClickBg    = true;
    m_playAnimation             = false;
    if (m_spineAnim.empty())
        m_spineAnim = "stand";
}

GComponent* WeaponFormPreviewDialog::onCreateContent()
{
    auto* comp = UIPackage::createObject("Panel_Weapon", "WeaponFormPreviewDialog")->as<GComponent>();
    const float x = (m_root->getWidth() - comp->getWidth()) * 0.5f;
    const float y = (m_root->getHeight() - comp->getHeight()) * 0.5f;
    comp->setPosition(x, y);
    comp->addRelation(m_root, RelationType::Center_Center);
    return comp;
}

void WeaponFormPreviewDialog::onCreate()
{
    auto* events = AppContext::get().eventDispatcher();
    for (const auto event : {game::GameEvent::ProfessionAppearanceChanged, game::GameEvent::FashionWornChanged})
        events->subscribe(event, this, [this] { refreshPreview(); });
    addClickListener(FGUIUtils::findChild<GButton>(m_content, "btnClose"),
                     AX_CALLBACK_1(WeaponFormPreviewDialog::onClickClose, this));
    m_avatarLoader = getChild<GLoader3D>("loaderAvatar");
}

void WeaponFormPreviewDialog::onShow()
{
    refreshPreview();
}

void WeaponFormPreviewDialog::onDestroy()
{
    AppContext::get().eventDispatcher()->unsubscribeAll(this);
    clearPreview();
    m_avatarLoader = nullptr;
}

void WeaponFormPreviewDialog::clearPreview()
{
    ++m_previewRevision;
    if (m_avatarLoader)
        m_avatarLoader->setContent(nullptr);
    m_avatar        = nullptr;
    m_artifactSpine = nullptr;
}

void WeaponFormPreviewDialog::refreshPreview()
{
    auto* session = AppContext::get().gameSession();
    if (!session || !m_avatarLoader)
        return;

    clearPreview();

    const auto cls = mugen::character_class::fromId(session->selectedCharacter.classID);
    if (!cls)
    {
        AXLOGE("WeaponFormPreviewDialog: selected class is invalid");
        return;
    }
    CharacterFashionOptions options;
    options.suppressWeapon = true;
    const auto appearance = buildCharacterFashionAppearance(session->selectedCharacter, options);
    if (appearance.roleId <= 0)
        return;

    auto* avatar = mugen::Avatar::create(appearance);
    if (!avatar)
    {
        AXLOGW("WeaponFormPreviewDialog: avatar create failed");
        return;
    }
    avatar->setMotion("stand", "", true);
    avatar->setAutoPlay(true);

    // GLoader3D content space: y=0 at top, y=-height at feet line (same as ChooseClouth).
    // Center the composed role and artifact on the ground line (loader origin at feet).
    const float loaderW = m_avatarLoader->getWidth();
    const float loaderH = m_avatarLoader->getHeight();
    avatar->setPosition(ax::Vec2(loaderW * 0.5f, -loaderH));
    m_avatarLoader->setContent(avatar);
    m_avatar = avatar;

    if (m_armamentSpineId <= 0)
        return;

    // Artifact spine is a child of the same role node at (0,0)
    // with the same scale factor — not a far offset in UI space.
    const int32_t spineId   = m_armamentSpineId;
    const std::string anim  = m_spineAnim;
    const int zOrder = mugen::AvatarAccessoryRules::rule(mugen::AvatarAccessorySlot::kWeapon, *cls).zOrder;
    auto weakThis           = weak_from_this();
    const auto revision = m_previewRevision;

    mugen::MgSkeletonAnimation::createFromCacheAsync(
        spineId, [weakThis, this, spineId, anim, zOrder, revision](mugen::MgSkeletonAnimation* skel) {
            if (!skel)
            {
                AXLOGW("WeaponFormPreviewDialog: artifact spine load failed id={}", spineId);
                return;
            }
            if (weakThis.expired() || revision != m_previewRevision || !m_avatar || m_armamentSpineId != spineId)
                return;

            skel->setAnimation(0, anim, true);
            skel->setPosition(ax::Vec2::ZERO);
            m_avatar->addChild(skel, zOrder);
            m_artifactSpine = skel;
            AXLOGI("WeaponFormPreviewDialog: artifact spineId={} anim={} z={} (child of Avatar @ origin)",
                   spineId, anim, zOrder);
        });

    AXLOGI("WeaponFormPreviewDialog: role centered; artifact pending spineId={}", m_armamentSpineId);
}

void WeaponFormPreviewDialog::onClickClose(EventContext*)
{
    close();
}

}  // namespace gameui
