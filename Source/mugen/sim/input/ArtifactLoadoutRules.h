#pragma once

#include "mugen/sim/WorldSetup.h"
#include "mugen/conf/tables/ArtifactTables.h"
#include <optional>

namespace mugen::sim::artifact::rules
{
// 当前职业的显式基础职业必须与创角职业一致，不从职业编号推导。
std::optional<CharacterClass> resolveBaseClass(CharacterClass creationClass, conf::ProfessionId professionId,
                                             std::string& error);
// 按武装、基础职业和星级查找作者配置，缺行返回空。
const conf::ArtifactConfig* findStarRow(int32_t armamentId, int32_t occupation, int32_t star);
// 两个占用槽均须属于当前基础职业，且星级技能与 Buff 引用完整；允许同职业及同武装。
bool validateSlots(CharacterClass creationClass, conf::ProfessionId professionId,
                   const std::vector<ArtifactSlotSetup>& slots, std::string& error);
}  // namespace mugen::sim::artifact::rules
