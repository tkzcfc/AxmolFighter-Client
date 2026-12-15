#include "WeaponLocalState.h"

#include "AppContext.h"

#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/ArmamentTables.h"

#include <algorithm>

namespace gameui
{
namespace
{
InventorySave::Snapshot armamentSnapshot(const PB::Types::CharacterInfo& character)
{
    InventorySave::Snapshot value;
    value.selected = std::max(0, character.armament_appearance_id());
    for (const auto& item : character.armaments())
        value.rows[item.config_id()] = {item.level(), item.star(), item.grade(), item.skin_id(), item.skill_id()};
    return value;
}
}  // namespace

WeaponLocalState& WeaponLocalState::instance()
{
    auto* p = AppContext::get().weaponLocalState();
    AXASSERT(p, "WeaponLocalState not owned by AppContext");
    return *p;
}

void WeaponLocalState::ensureUnlockedForOccupation(int32_t occupation)
{
    if (m_seededOccupation == occupation && !m_byId.empty())
        return;

    // Reseed when occupation changes so skill/appearance state stays occupation-scoped.
    if (m_seededOccupation != occupation)
    {
        m_byId.clear();
        m_appearanceId = 0;
    }

    const auto& table = mugen::conf::Config::instance().table<mugen::conf::ArmamentConfig>();
    for (const auto& row : table)
    {
        if (row.occupation != occupation && row.occupation != 0)
            continue;
        auto& st = m_byId[row.id];
        if (st.configId == 0)
        {
            st.configId = row.id;
            st.level    = 1;
            st.star     = 0;
            st.grade    = 0;
            st.skinId   = row.skin;
            st.skillId  = row.comboSkill;
            st.unlocked = true;
        }
    }
    m_seededOccupation = occupation;
    AXLOGI("WeaponLocalState: unlocked {} armaments for occupation {}", m_byId.size(), occupation);
}

std::vector<WeaponInstanceState> WeaponLocalState::listForOccupation(int32_t occupation) const
{
    std::vector<WeaponInstanceState> out;
    out.reserve(m_byId.size());
    const auto& table = mugen::conf::Config::instance().table<mugen::conf::ArmamentConfig>();
    for (const auto& row : table)
    {
        if (row.occupation != occupation && row.occupation != 0)
            continue;
        auto it = m_byId.find(row.id);
        if (it != m_byId.end())
            out.push_back(it->second);
    }
    std::sort(out.begin(), out.end(), [](const WeaponInstanceState& a, const WeaponInstanceState& b) {
        return a.configId < b.configId;
    });
    return out;
}

WeaponInstanceState* WeaponLocalState::find(int32_t configId)
{
    auto it = m_byId.find(configId);
    return it == m_byId.end() ? nullptr : &it->second;
}

const WeaponInstanceState* WeaponLocalState::find(int32_t configId) const
{
    auto it = m_byId.find(configId);
    return it == m_byId.end() ? nullptr : &it->second;
}

void WeaponLocalState::setAppearance(int32_t configId)
{
    // 穿戴与面板紧接着设置的默认皮肤属于同一次编辑。
    if (configId != 0)
    {
        auto* st = find(configId);
        if (!st)
            return;
        for (const auto& row : mugen::conf::Config::instance().table<mugen::conf::ArmamentConfig>())
        {
            if (row.id == configId && row.occupation == m_seededOccupation && row.skin != 0)
            {
                st->skinId = row.skin;
                break;
            }
        }
    }
    m_appearanceId = configId;
    AXLOGI("WeaponLocalState: set appearance armamentId={}", configId);
    persistToServer();
}


void WeaponLocalState::setSkill(int32_t configId, int32_t skillId)
{
    if (auto* st = find(configId))
    {
        st->skillId = skillId;
        AXLOGI("WeaponLocalState: set skill armamentId={} skillId={}", configId, skillId);
    }
    persistToServer();
}


void WeaponLocalState::addLevel(int32_t configId, int32_t delta)
{
    if (auto* st = find(configId))
    {
        st->level = std::clamp(st->level + delta, 1, kMaxLevel);
        AXLOGI("WeaponLocalState: level armamentId={} -> {} (no cost)", configId, st->level);
    }
    persistToServer();
}


void WeaponLocalState::addStar(int32_t configId, int32_t delta)
{
    if (auto* st = find(configId))
    {
        st->star = std::clamp(st->star + delta, 0, kMaxStar);
        AXLOGI("WeaponLocalState: star armamentId={} -> {} (no cost)", configId, st->star);
    }
    persistToServer();
}


void WeaponLocalState::addGrade(int32_t configId, int32_t delta)
{
    if (auto* st = find(configId))
    {
        st->grade = std::clamp(st->grade + delta, 0, kMaxGrade);
        AXLOGI("WeaponLocalState: grade armamentId={} -> {} (no cost)", configId, st->grade);
    }
    persistToServer();
}


void WeaponLocalState::setSkin(int32_t configId, int32_t skinId)
{
    auto* st = find(configId);
    if (!st || st->skinId == skinId)
        return;
    st->skinId = skinId;
    persistToServer();
}


void WeaponLocalState::loadFromServer(int32_t occupation, const PB::Types::CharacterInfo& character)
{
    m_seededOccupation = occupation;
    auto value = armamentSnapshot(character);
    restore(value);
    m_save.load(std::move(value));
}

void WeaponLocalState::hydrateFromCharacter(const PB::Types::CharacterInfo& character)
{
    if (!m_save.beginSelection(character.character_id(), character.class_id()))
        return;
    m_seededOccupation = character.class_id();
    auto value = armamentSnapshot(character);
    restore(value);
    m_save.hydrate(std::move(value), snapshot());
}

void WeaponLocalState::resetSession()
{
    m_byId.clear();
    m_seededOccupation = -1;
    m_appearanceId = 0;
    m_save.resetSession();
}

void WeaponLocalState::restore(const InventorySave::Snapshot& value)
{
    // 同职业也可能是另一角色，缺行只能保留配置默认值。
    m_byId.clear();
    ensureUnlockedForOccupation(m_seededOccupation);
    for (const auto& [id, row] : value.rows)
    {
        auto* st = find(id);
        if (!st)
            continue;
        st->level   = std::max(1, row.level);
        st->star    = std::max(0, row.star);
        st->grade   = std::max(0, row.grade);
        st->skinId  = std::max(0, row.skinId);
        st->skillId = std::max(0, row.skillId);
    }
    m_appearanceId = value.selected;
}

InventorySave::Snapshot WeaponLocalState::snapshot() const
{
    InventorySave::Snapshot value;
    value.selected = m_appearanceId;
    for (const auto& [id, st] : m_byId)
        value.rows[id] = {st.level, st.star, st.grade, st.skinId, st.skillId};
    return value;
}

std::vector<WeaponInstanceState> WeaponLocalState::snapshotAll() const
{
    std::vector<WeaponInstanceState> out;
    out.reserve(m_byId.size());
    for (const auto& [_, st] : m_byId)
        out.push_back(st);
    return out;
}

void WeaponLocalState::persistToServer()
{
    m_save.submit(snapshot());
}

}  // namespace gameui
