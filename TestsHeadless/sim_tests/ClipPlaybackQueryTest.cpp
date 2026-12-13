#include "doctest.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/sim/skill/timeline/ClipPlaybackQuery.h"
#include <utility>

using namespace mugen;
using namespace mugen::sim::timeline::rules::detail;
using namespace mugen::conf::battle;

namespace
{
// 合成表仅在用例作用域内生效，提前退出也恢复原有配置与顺序。
class ScopedClipTables
{
public:
    // 保存原表，安装按 id 排序的独立角色与特效命名空间。
    ScopedClipTables(std::vector<ClipDef> roles, std::vector<EffectClipDef> effects)
        : m_roles(roleRows()), m_effects(effectRows())
    {
        roleRows() = std::move(roles);
        effectRows() = std::move(effects);
    }
    // 恢复用例开始前的完整表。
    ~ScopedClipTables()
    {
        roleRows() = std::move(m_roles);
        effectRows() = std::move(m_effects);
    }
    ScopedClipTables(const ScopedClipTables&) = delete;
    ScopedClipTables& operator=(const ScopedClipTables&) = delete;

    // 仅用于测试作用域内修改角色配置。
    static std::vector<ClipDef>& roleRows()
    {
        return const_cast<std::vector<ClipDef>&>(conf::Config::instance().table<ClipDef>());
    }
    // 仅用于测试作用域内修改特效配置。
    static std::vector<EffectClipDef>& effectRows()
    {
        return const_cast<std::vector<EffectClipDef>&>(conf::Config::instance().table<EffectClipDef>());
    }

private:
    // 原角色片段表。
    std::vector<ClipDef> m_roles;
    // 原特效片段表。
    std::vector<EffectClipDef> m_effects;
};
}  // namespace

TEST_CASE("Clip playback query keeps role and effect lookup independent and owns copied data")
{
    ClipCue cue;
    cue.frame = 3;
    cue.kind = ClipCueKind::DisplaySpine;
    cue.customVec = {-1, 2};
    cue.soundIds = {17, 19};
    cue.displaySpineGroups = {{23, 29}, {31}};
    cue.summonTime = 12345678901LL;
    ClipDef role;
    role.id = 41;
    role.motion = std::string("role-motion-with-owned-storage");
    role.rate = "1.5"_fx;
    role.loops = "-1"_fx;
    role.tailDelayMs = 37;
    role.displacementId = -1;
    role.clipBuffs = {43, -1, 47};
    role.cues = {cue};
    role.displacementPolicy.floor = ClipFloorPolicy::EndClip;
    role.displacementPolicy.wall = ClipWallPolicy::EndClip;
    role.displacementPolicy.endOnBrake = -2;
    role.control.mode = ClipControlMode::MoveNoTurn;
    role.control.velocity = "12.25"_fx;
    EffectClipDef effect;
    effect.id = role.id;
    effect.motion = std::string("effect-motion-with-owned-storage");
    effect.rate = "3"_fx;
    effect.loops = "2.5"_fx;
    effect.tailDelayMs = 53;
    effect.displacementId = 59;
    effect.displacementPolicy.wall = ClipWallPolicy::Pass;
    effect.control.mode = ClipControlMode::FreeMove;
    effect.control.velocity = "-4.5"_fx;
    cue.displaySpineGroups[0][0] = 61;
    effect.cues = {cue};
    ScopedClipTables tables({role}, {effect});

    ClipCommon roleCopy;
    ClipCommon effectCopy;
    effectCopy.clipBuffs = {999};
    REQUIRE(loadClip(41, false, roleCopy));
    REQUIRE(loadClip(41, true, effectCopy));

    // 修改源表的动态载荷，再销毁行，副本仍独立拥有所有嵌套值。
    auto& roleSource = tables.roleRows().front();
    roleSource.motion = std::string("changed");
    roleSource.clipBuffs[0] = 0;
    roleSource.cues[0].customVec[0] = 0;
    roleSource.cues[0].soundIds[0] = 0;
    roleSource.cues[0].displaySpineGroups[0][0] = 0;
    auto& effectSource = tables.effectRows().front();
    effectSource.motion = std::string("changed");
    effectSource.cues[0].customVec[0] = 0;
    effectSource.cues[0].soundIds[0] = 0;
    effectSource.cues[0].displaySpineGroups[0][0] = 0;
    tables.roleRows().clear();
    tables.effectRows().clear();

    CHECK(clipMotionName(roleCopy.motion) == "role-motion-with-owned-storage");
    CHECK(roleCopy.rate == "1.5"_fx);
    CHECK(roleCopy.loops == "-1"_fx);
    CHECK(roleCopy.tailDelayMs == 37);
    CHECK(roleCopy.displacementId == -1);
    CHECK(roleCopy.clipBuffs == std::vector<int32_t>{43, -1, 47});
    CHECK(roleCopy.floorPolicy == ClipFloorPolicy::EndClip);
    CHECK(roleCopy.wallPolicy == ClipWallPolicy::EndClip);
    CHECK(roleCopy.endOnBrake);
    CHECK(roleCopy.control == ClipControlMode::MoveNoTurn);
    CHECK(roleCopy.controlVelocity == "12.25"_fx);
    CHECK(clipMotionName(effectCopy.motion) == "effect-motion-with-owned-storage");
    CHECK(effectCopy.rate == "3"_fx);
    CHECK(effectCopy.loops == "2.5"_fx);
    CHECK(effectCopy.tailDelayMs == 53);
    CHECK(effectCopy.displacementId == 59);
    CHECK(effectCopy.clipBuffs.empty());
    CHECK(effectCopy.floorPolicy == ClipFloorPolicy::Default);
    CHECK(effectCopy.wallPolicy == ClipWallPolicy::Pass);
    CHECK_FALSE(effectCopy.endOnBrake);
    CHECK(effectCopy.control == ClipControlMode::FreeMove);
    CHECK(effectCopy.controlVelocity == "-4.5"_fx);
    for (const auto* copy : {&roleCopy, &effectCopy})
    {
        REQUIRE(copy->cues.size() == 1);
        CHECK(copy->cues[0].frame == 3);
        CHECK(copy->cues[0].kind == ClipCueKind::DisplaySpine);
        CHECK(copy->cues[0].customVec == std::vector<int32_t>{-1, 2});
        CHECK(copy->cues[0].soundIds == std::vector<int32_t>{17, 19});
        REQUIRE(copy->cues[0].displaySpineGroups.size() == 2);
        CHECK(copy->cues[0].displaySpineGroups[1] == std::vector<int32_t>{31});
        CHECK(copy->cues[0].summonTime == 12345678901LL);
    }
    CHECK(roleCopy.cues[0].displaySpineGroups[0] == std::vector<int32_t>{23, 29});
    CHECK(effectCopy.cues[0].displaySpineGroups[0] == std::vector<int32_t>{61, 29});
    CHECK_FALSE(loadClip(41, false, roleCopy));
    CHECK_FALSE(loadClip(41, true, effectCopy));
}

TEST_CASE("Clip playback query preserves missing-output and Fixed playback calculations")
{
    ClipDef role;
    role.id = 71;
    EffectClipDef effect;
    effect.id = 73;
    ScopedClipTables tables({role}, {effect});
    ClipCommon out;
    out.motion = std::string("sentinel");
    out.rate = "-3"_fx;
    out.loops = "2.5"_fx;
    out.tailDelayMs = 79;
    out.displacementId = 83;
    out.clipBuffs = {89, -1};
    out.floorPolicy = ClipFloorPolicy::EndClip;
    out.wallPolicy = ClipWallPolicy::StopAtWall;
    out.endOnBrake = true;
    out.control = ClipControlMode::TurnOnly;
    out.controlVelocity = "4.25"_fx;
    ClipCue cue;
    cue.kind = ClipCueKind::Sound;
    cue.frame = 7;
    cue.soundIds = {97};
    cue.displaySpineGroups = {{101, 103}};
    out.cues = {cue};
    // 另一命名空间存在相同 id 也不能回退；两表均缺失时同样保留输出。
    for (const auto [id, isEffect] : {std::pair{71, true}, std::pair{73, false},
                                    std::pair{107, true}, std::pair{107, false}})
    {
        CHECK_FALSE(loadClip(id, isEffect, out));
        CHECK(clipMotionName(out.motion) == "sentinel");
        CHECK(out.rate == "-3"_fx);
        CHECK(out.loops == "2.5"_fx);
        CHECK(out.tailDelayMs == 79);
        CHECK(out.displacementId == 83);
        CHECK(out.clipBuffs == std::vector<int32_t>{89, -1});
        CHECK(out.floorPolicy == ClipFloorPolicy::EndClip);
        CHECK(out.wallPolicy == ClipWallPolicy::StopAtWall);
        CHECK(out.endOnBrake);
        CHECK(out.control == ClipControlMode::TurnOnly);
        CHECK(out.controlVelocity == "4.25"_fx);
        REQUIRE(out.cues.size() == 1);
        CHECK(out.cues[0].kind == ClipCueKind::Sound);
        CHECK(out.cues[0].frame == 7);
        CHECK(out.cues[0].soundIds == std::vector<int32_t>{97});
        CHECK(out.cues[0].displaySpineGroups == std::vector<std::vector<int32_t>>{{101, 103}});
    }
    // Q20 字面量先得到 dt.raw=34953；以下期望保留乘法再除法的截断顺序。
    CHECK(clipInterval("1"_fx).raw == 34953000);
    CHECK(clipInterval("1.5"_fx).raw == 23302000);
    CHECK(clipInterval("3"_fx).raw == 11651000);
    CHECK(clipInterval("-3"_fx).raw == -11651000);
    CHECK(clipInterval(Fixed::fromRaw(1048577)).raw == 34952966);
    CHECK(clipMotionName(int32_t{0}) == "0");
    CHECK(clipMotionName(int32_t{-2147483647 - 1}) == "-2147483648");
    CHECK(clipMotionName(int32_t{2147483647}) == "2147483647");
    CHECK(clipMotionName(std::string("0012")) == "0012");
    CHECK(clipMotionName(std::string("-0")) == "-0");
    CHECK(clipMotionName(std::string{}) == "");
}
