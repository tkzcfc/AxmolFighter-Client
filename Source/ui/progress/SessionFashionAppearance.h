#pragma once

#include "mugen/avatar/FashionResolver.h"
#include "net/game_types.pb.h"
#include "model/CharacterModel.h"

#include <optional>

namespace gameui
{

// 草稿整体替代已穿时装；武器压制在所有外观层合成后执行。
struct CharacterFashionOptions
{
    const std::unordered_map<mugen::FashionPosition, int32_t>* costumeDraft = nullptr;
    std::optional<int32_t> armamentAppearanceId;
    bool suppressWeapon = false;
};

// 当前项目规则：已确认职业的基础装覆盖创角选择，已穿时装仍最终优先。
// 只读取角色和配置，不修改创角默认外观或会话状态。
mugen::FashionAppearance buildCharacterFashionAppearance(
    const game::model::CharacterModel& character, const CharacterFashionOptions& options = {});

// 武装 config_id → 武器挂件 ResSpine id（按职业查 armament 表；0 = 无/回退默认武器）。
int32_t armamentWeaponSpineId(int32_t armamentId, mugen::CharacterClass cls);

// 服务端下发的外观（城镇 / 联网战斗对端）→ 表现层 FashionAppearance：
// class_id→roleId、base_skins→baseFashion、fashions→equipFashion、armament_id→武器挂件 spine。
mugen::FashionAppearance fashionAppearanceFromTown(const PB::Types::TownAppearance& appearance);

// Build FashionAppearance from selected character session + weapon appearance.
mugen::FashionAppearance buildSessionFashionAppearance(CharacterFashionOptions options = {});

}  // namespace gameui
