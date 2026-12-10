#pragma once

#include "PartyState.h"

namespace gameui
{

struct PartyPermissions
{
    bool canInvite = false;
    bool canLeave = false;
    bool canTransferLeadership = false;
    bool canApproveJoin = false;
    bool canEnterDungeon = false;
};

// UI hints only; every action is submitted to game for authoritative admission.
PartyPermissions partyPermissions(const PartyState& state, PartyPlayerId localPlayerId) noexcept;
bool canTransferPartyLeadership(const PartyState& state, PartyPlayerId actorId, PartyPlayerId targetId) noexcept;

}  // namespace gameui
