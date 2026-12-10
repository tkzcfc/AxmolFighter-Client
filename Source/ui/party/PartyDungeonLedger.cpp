#include "PartyDungeonLedger.h"

namespace gameui
{

bool PartyDungeonLedger::tryStart(std::uint32_t battleId, std::uint64_t partyDungeonId, std::int32_t copyId)
{
    if (battleId == 0 || partyDungeonId == 0 || copyId <= 0 || m_started.contains(battleId))
        return false;
    m_started.insert(battleId);
    m_active[battleId] = Run{partyDungeonId, copyId};
    return true;
}

bool PartyDungeonLedger::acceptReturn(std::uint32_t battleId, std::uint64_t partyDungeonId, std::int32_t copyId)
{
    const auto active = m_active.find(battleId);
    if (copyId <= 0 || active == m_active.end() || active->second.id != partyDungeonId || active->second.copyId != copyId)
        return false;
    m_active.erase(active);
    return true;
}

bool PartyDungeonLedger::started(std::uint32_t battleId) const
{
    return m_started.contains(battleId);
}

}  // namespace gameui
