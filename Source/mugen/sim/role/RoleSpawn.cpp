#include "mugen/sim/role/RoleSpawn.h"
#include "mugen/conf/AttributeRules.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/core/MacroDefinition.h"

namespace mugen::sim
{
namespace
{
// 英雄等级的合法范围与职业属性行共用同一查询，避免边界校验与读取漂移。
const conf::AttributeConfig* heroAttributeRow(const conf::battle::RoleDef& role, int32_t level)
{
    if (level <= 0 || level > conf::kMaxHeroLevel)
        return nullptr;
    return conf::Config::instance().find<conf::AttributeConfig>(
        conf::AttributeCurveKey{conf::AttributeProfileId{role.attributeProfileId}, conf::AttributeLevel{level}});
}

// 将配置中的基础属性按运行时属性槽位顺序转换为 Fixed 数组。
std::array<Fixed, kBaseStatCount> values(const conf::AttributeConfig& a)
{
    return {Fixed::fromInt(a.sourceForce),
            Fixed::fromInt(a.agility),
            Fixed::fromInt(a.habitus),
            Fixed::fromInt(a.spirit),
            Fixed::fromInt(a.hp),
            Fixed::fromInt(a.atk),
            Fixed::fromInt(a.def),
            Fixed::fromInt(a.matk),
            Fixed::fromInt(a.mdef),
            Fixed::fromInt(a.crit),
            Fixed::fromInt(a.critResist),
            Fixed::fromInt(a.critDamage),
            Fixed::fromInt(a.critDamageResist),
            Fixed::fromInt(a.dodge),
            Fixed::fromInt(a.hit),
            Fixed::fromInt(a.baseDamage)};
}

// 精英与首领在生命和伤害上额外乘的分段倍率。
struct RankRates
{
    // 生命倍率。
    Fixed hp;
    // 伤害倍率。
    Fixed hurt;
};

// 按角色类型取分段倍率；只有精英与首领有额外倍率。
std::optional<RankRates> rankRates(EntityRoleType roleType, const conf::AttributeConfig& row)
{
    switch (roleType)
    {
    case EntityRoleType::kElite:
        return RankRates{row.eliteHpRate, row.eliteHurtRate};
    case EntityRoleType::kBoss:
        return RankRates{row.bossHpRate, row.bossHurtRate};
    case EntityRoleType::kNone:
    case EntityRoleType::kHero:
    case EntityRoleType::kMonster:
    case EntityRoleType::kSummon:
    case EntityRoleType::kMachine:
    case EntityRoleType::kCopperOre:
    case EntityRoleType::kSilverOre:
    case EntityRoleType::kGoldOre:
    case EntityRoleType::kAthena:
    case EntityRoleType::kMonsterMachine:
    case EntityRoleType::kCrystal:
    case EntityRoleType::kMax:
        return std::nullopt;
    }
    return std::nullopt;
}
}  // namespace

namespace role::rules
{
// 英雄的等级行是否存在。等级越界或缺行时属性无从读取，边界据此拒绝该等级。
bool heroLevelSupported(const conf::battle::RoleDef& role, int32_t level)
{
    return heroAttributeRow(role, level) != nullptr;
}

// 按角色类型、等级和属性倍率计算初始基础属性。
std::array<Fixed, kBaseStatCount> loadAttributes(const conf::battle::RoleDef& role, int32_t level)
{
    const EntityRoleType roleType = static_cast<EntityRoleType>(role.roleType);
    const bool fixedAttributes = level == 0 && roleType != EntityRoleType::kHero;
    const bool valid = (level > 0 || fixedAttributes) && level < 10000 &&
                       role.attributeRate.size() == static_cast<size_t>(kBaseStatCount);
    if (!valid)
    {
        MG_LOG_E("Invalid role level or attribute rates");
        MG_ASSERT(valid && "Invalid role level or attribute rates");
        return {};
    }
    const auto& config = conf::Config::instance();
    std::array<Fixed, kBaseStatCount> result{};
    if (roleType == EntityRoleType::kHero)
    {
        // 离线玩家无账号属性载荷，使用职业曲线中与等级对应的行。
        const auto* row = heroAttributeRow(role, level);
        if (!row)
        {
            MG_LOG_E("Attribute row missing: role={} profile={} level={}", role.id, role.attributeProfileId, level);
            MG_ASSERT(row != nullptr && "Attribute row missing for hero level");
            return {};
        }
        result = values(*row);
    }
    else if (fixedAttributes)
    {
        // 零级表示固定基础属性；不参与插值，也不查询技能伤害等级。
        result = values(config.get<conf::AttributeConfig>(
            conf::AttributeCurveKey{conf::AttributeProfileId{role.attributeProfileId}, conf::AttributeLevel{0}}));
    }
    else
    {
        const int32_t profile = role.attributeProfileId;
        const auto initial = values(config.get<conf::AttributeConfig>(
            conf::AttributeCurveKey{conf::AttributeProfileId{profile}, conf::AttributeLevel{0}}));
        const int32_t segmentLevel = level / 100 * 100;
        const auto& current = config.get<conf::AttributeConfig>(
            conf::AttributeCurveKey{conf::AttributeProfileId{profile}, conf::AttributeLevel{segmentLevel}});
        const auto cur      = values(current);
        const int32_t units = level % 100;
        const auto& endpoint = units != 0 ? config.get<conf::AttributeConfig>(
            conf::AttributeCurveKey{conf::AttributeProfileId{profile}, conf::AttributeLevel{segmentLevel + 100}}) : current;
        const auto next      = values(endpoint);
        const auto rates     = rankRates(roleType, endpoint);
        for (size_t i = 0; i < result.size(); ++i)
        {
            const size_t source = i == 4 ? 15 : i == 15 ? 4 : i;
            Fixed value         = initial[source];
            if (level / 100 == 0)
                value += next[source] * Fixed::fromInt(units) / Fixed::fromInt(100);
            else
                value += cur[source] + (next[source] - cur[source]) * Fixed::fromInt(units) / Fixed::fromInt(100);
            if (i == 4)
            {
                value += Fixed::fromInt(config.get<conf::SkillHurtConfig>((level + 9) / 10).hurt);
                value *= endpoint.monsterHitNumber;
                if (rates)
                    value *= rates->hp;
                value = value.floor();
            }
            else if (i == 15)
            {
                value /= Fixed::fromInt(endpoint.playerHitNumber);
                if (rates)
                    value *= rates->hurt;
            }
            result[i] = value;
        }
    }
    for (size_t i = 0; i < result.size(); ++i)
        result[i] *= role.attributeRate[i];
    return result;
}

// 将阵营位掩码转换为可碰撞的敌对阵营掩码。
EntityCamp hostileMask(EntityCamp camp)
{
    switch (camp)
    {
    case EntityCamp::Neutral:
        return kHostileToNeutral;
    case EntityCamp::Our:
    case EntityCamp::OurFriend:
        return kHostileToOurSide;
    case EntityCamp::Enemy:
    case EntityCamp::EnemyFriend:
        return kHostileToEnemySide;
    default:
        MG_LOG_E("Invalid role camp");
        MG_ASSERT(false && "Invalid role camp");
        return kNoCamp;
    }
}

// 按配置生成角色：追加 SpawnRequest 到队列。
void spawnRole(World& world, const RoleSpawnParams& params)
{
    const auto* row = conf::Config::instance().find<conf::battle::RoleDef>(params.roleId);
    if (!row)
    {
        MG_LOG_E("Invalid roleId in spawnRole");
        MG_ASSERT(row != nullptr && "Invalid roleId in spawnRole");
        return;
    }
    SpawnRequest request;
    request.kind         = SpawnKind::Role;
    request.configId     = params.roleId;
    request.level        = params.level;
    request.camp         = params.camp.value_or(row->monsterCamps);
    request.aiDifficulty = params.aiDifficulty;
    request.playerSlot   = params.playerSlot.value_or(0);
    request.hasPlayerSlot = params.playerSlot.has_value();
    request.isAi         = params.isAi;
    request.owner        = params.owner;
    request.position     = params.position;
    request.towardX      = params.toward;
    request.dropRates    = params.dropRates;
    request.placement    = params.placement;
    world.ecs().singleton<EventQueue<SpawnRequest>>().push(request);
}
}  // namespace role::rules
}  // namespace mugen::sim
