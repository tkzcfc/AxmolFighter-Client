#include "FashionResolver.h"
#include "mugen/avatar/AvatarPaths.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/ReflectedConfig.h"

#include <unordered_set>

NS_MG_BEGIN

namespace
{

// 用 avatar_class 的职业默认装扮填上调用方没给的部位。id 为 0 的部位跳过。
void mergeClassDefaultFashion(CharacterClass cls, std::unordered_map<FashionPosition, int32_t>& out)
{
    const auto* row = conf::Config::instance().find<conf::AvatarClassConfig>(static_cast<int32_t>(cls));
    if (!row)
    {
        MG_LOG_E("FashionResolver: avatar_class {} missing", static_cast<int32_t>(cls));
        return;
    }

    const auto put = [&out](FashionPosition pos, int32_t id) {
        if (id > 0)
            out.emplace(pos, id);
    };
    put(FashionPosition::kBody, row->defaultBody);
    put(FashionPosition::kHair, row->defaultHair);
    put(FashionPosition::kClothes, row->defaultClothes);
    put(FashionPosition::kSkin, row->defaultSkin);
    put(FashionPosition::kHat, row->defaultHat);
    put(FashionPosition::kFace, row->defaultFace);
    put(FashionPosition::kWeapon, row->defaultWeapon);
}

// 武器、翅膀、光环是独立的 spine 资源（挂件），不参与身体 atlas 合并
bool isAccessoryPosition(FashionPosition pos)
{
    return pos == FashionPosition::kWeapon || pos == FashionPosition::kWing || pos == FashionPosition::kHalo;
}

// 幻影行为与资源分别引用独立表，动画名由职业显式提供。
bool resolvePhantom(const conf::FashionConfig& item, CharacterClass cls, AvatarPhantomDesc& out)
{
    const auto& config = conf::Config::instance();
    const auto* behavior = config.find<conf::FashionPhantomConfig>(item.phantomId);
    if (item.phantomId <= 0 || !behavior || behavior->intervalMs <= 0)
    {
        MG_LOG_E("FashionResolver: invalid FashionPhantom {} for fashion {}", item.phantomId, item.id);
        return false;
    }
    const auto* resource = config.find<conf::ResSpineConfig>(item.spineUiId);
    if (item.spineUiId <= 0 || !resource || resource->fileName.empty())
    {
        MG_LOG_E("FashionResolver: ResSpine {} missing for phantom fashion {}", item.spineUiId, item.id);
        return false;
    }
    const auto* avatarClass = config.find<conf::AvatarClassConfig>(static_cast<int32_t>(cls));
    if (!avatarClass || avatarClass->phantomIdleAnimation.empty() || avatarClass->phantomMoveAnimation.empty() ||
        avatarClass->phantomFadeAnimation.empty())
    {
        MG_LOG_E("FashionResolver: phantom animations missing for class {}", static_cast<int32_t>(cls));
        return false;
    }
    out.resourceId = item.spineUiId;
    out.intervalMs = behavior->intervalMs;
    out.foreground = behavior->foreground;
    out.idleAnimation = avatarClass->phantomIdleAnimation;
    out.moveAnimation = avatarClass->phantomMoveAnimation;
    out.fadeAnimation = avatarClass->phantomFadeAnimation;
    return true;
}

// 解析时装图集路径。
std::string pickResFashionAtlas(const conf::ResFashionConfig& cfg)
{
    if (const auto* atlas = std::get_if<std::string>(&cfg.spine))
        return *atlas;

    const auto* atlasList = std::get_if<std::vector<std::string>>(&cfg.spine);
    if (!atlasList || atlasList->empty())
        return {};

    if (!atlasList->front().empty())
        return atlasList->front();
    return {};
}

// 角色表的 resFashion 使用固定槽位：第 8 项是身体图集，第 9 项是武器挂件。
void mergeRoleFallbackFashion(const conf::battle::RoleDef& role, std::unordered_map<FashionPosition, int32_t>& out)
{
    if (role.resFashion.size() >= 8)
    {
        const int32_t bodyId = role.resFashion[7];
        if (bodyId > 0 && !out.contains(FashionPosition::kBody))
            out.emplace(FashionPosition::kBody, bodyId);
    }
    if (role.resFashion.size() >= 9)
    {
        const int32_t weaponId = role.resFashion[8];
        if (weaponId > 0 && !out.contains(FashionPosition::kWeapon))
            out.emplace(FashionPosition::kWeapon, weaponId);
    }
}

}  // namespace

// 将外观选择解析为身体图集、皮肤、挂件和幻影描述。
bool FashionResolver::resolve(const FashionAppearance& appearance, AvatarDesc& out)
{
    out = AvatarDesc{};

    const int32_t roleId = appearance.roleId;
    if (roleId <= 0)
    {
        MG_LOG_E("FashionResolver: roleId missing");
        return false;
    }

    const auto* role = conf::Config::instance().find<conf::battle::RoleDef>(roleId);
    if (!role)
    {
        MG_LOG_E("FashionResolver: RoleDef {} missing", roleId);
        return false;
    }

    out.characterClass = character_class::fromRoleId(roleId).value_or(CharacterClass::kUnknown);

    const int32_t resSpineId = role->resSpineId;

    const auto* spine = conf::Config::instance().find<conf::ResSpineConfig>(resSpineId);
    if (!spine || spine->fileName.empty())
    {
        MG_LOG_E("FashionResolver: ResSpine {} missing for role {}", resSpineId, roleId);
        return false;
    }

    // baseFashion 优先；缺省部位先补职业默认武器/身体，再补角色表 resFashion。
    // 职业默认武器必须压过角色表第 9 项：那一格是实体烘焙神器挂件，不是入门武器。
    std::unordered_map<FashionPosition, int32_t> baseFashion = appearance.baseFashion;
    mergeClassDefaultFashion(out.characterClass, baseFashion);
    mergeRoleFallbackFashion(*role, baseFashion);

    // 已穿时装：身体部位 → ResFashion id；挂件与幻影分别解析 ResSpine id。
    std::unordered_map<FashionPosition, int32_t> equipBody;
    std::unordered_map<FashionPosition, int32_t> equipAccessory;
    for (const auto& kv : appearance.equipFashion)
    {
        if (kv.second == 0)
            continue;
        const auto* item = conf::Config::instance().find<conf::FashionConfig>(
            {kv.second, static_cast<int32_t>(out.characterClass)});
        if (!item)
            item = conf::Config::instance().find<conf::FashionConfig>({kv.second, 0});
        if (!item)
        {
            if (kv.first == FashionPosition::kPhantom)
            {
                MG_LOG_E("FashionResolver: phantom FashionConfig {} missing", kv.second);
                return false;
            }
            MG_LOG_W("FashionResolver: FashionConfig {} missing", kv.second);
            continue;
        }
        const auto pos = static_cast<FashionPosition>(item->position);
        if ((kv.first == FashionPosition::kPhantom) != (pos == FashionPosition::kPhantom))
        {
            MG_LOG_E("FashionResolver: phantom fashion {} has mismatched position {}", item->id, item->position);
            return false;
        }
        if (pos == FashionPosition::kPhantom)
        {
            AvatarPhantomDesc phantom;
            if (!resolvePhantom(*item, out.characterClass, phantom))
                return false;
            out.phantom = std::move(phantom);
            continue;
        }
        if (isAccessoryPosition(pos))
        {
            if (item->spineUiId != 0)
                equipAccessory[pos] = item->spineUiId;
            continue;
        }
        if (item->spineUiId != 0)
            equipBody[pos] = item->spineUiId;
        if (item->spineSkinUiId != 0)
            equipBody[FashionPosition::kSkin] = item->spineSkinUiId;
    }

    const auto pick = [&baseFashion](const std::unordered_map<FashionPosition, int32_t>& equip,
                                     FashionPosition pos) -> int32_t {
        if (auto it = equip.find(pos); it != equip.end())
            return it->second;
        if (auto it = baseFashion.find(pos); it != baseFashion.end())
            return it->second;
        return 0;
    };

    out.skeleton       = spine->fileName;
    out.scale          = spine->scale > Fixed{} ? spine->scale.toFloatForRender() : 1.0f;
    out.motionFile     = AvatarPaths::motionFileFromSpine(out.skeleton);

    const int32_t haloId = pick(equipAccessory, FashionPosition::kHalo);
    const int32_t weaponId = pick(equipAccessory, FashionPosition::kWeapon);
    out.setAccessory(AvatarAccessorySlot::kWeapon, weaponId);
    out.setAccessory(AvatarAccessorySlot::kWing, pick(equipAccessory, FashionPosition::kWing));
    out.setAccessory(AvatarAccessorySlot::kHaloBack, haloId);
    out.setAccessory(AvatarAccessorySlot::kHaloFront, haloId);

    std::unordered_set<std::string> atlasSet;

    for (int i = 0; i < static_cast<int>(FashionPosition::kCount); ++i)
    {
        const auto pos = static_cast<FashionPosition>(i);
        if (isAccessoryPosition(pos) || pos == FashionPosition::kPhantom)
            continue;
        const int32_t id = pick(equipBody, pos);
        if (id == 0)
            continue;

        const auto* cfg = conf::Config::instance().find<conf::ResFashionConfig>(id);
        if (!cfg)
        {
            MG_LOG_W("FashionResolver: ResFashion {} missing for position {}", id, i);
            continue;
        }
        const std::string atlas = pickResFashionAtlas(*cfg);
        if (atlas.empty())
        {
            MG_LOG_W("FashionResolver: ResFashion {} missing for position {}", id, i);
            continue;
        }
        if (atlasSet.emplace(atlas).second)
            out.atlases.push_back(atlas);
        if (out.skin.empty())
        {
            if (const auto* skin = std::get_if<std::string>(&cfg->skinName))
                out.skin = *skin;
        }
    }

    if (out.atlases.empty())
    {
        MG_LOG_E("FashionResolver: no atlas for role {}", roleId);
        return false;
    }
    return true;
}

NS_MG_END
