#include "PartyPermissions.h"

#include <algorithm>

namespace gameui
{
namespace
{
bool containsPlayer(const PartyState& state, PartyPlayerId playerId) noexcept
{
    return playerId.value > 0 &&
           std::find_if(state.members.begin(), state.members.end(), [playerId](const PartyMemberState& member) {
               return member.playerId == playerId;
           }) != state.members.end();
}

bool isLeader(const PartyState& state, PartyPlayerId playerId) noexcept
{
    return state.partyId.value > 0 && state.leaderPlayerId == playerId && containsPlayer(state, playerId);
}
}  // namespace

PartyPermissions partyPermissions(const PartyState& state, PartyPlayerId localPlayerId) noexcept
{
    const bool member = state.partyId.value != 0 && containsPlayer(state, localPlayerId);
    const bool leader = member && isLeader(state, localPlayerId);
    const bool idle = !state.inDungeon;
    const bool hasOtherMember = leader && idle && state.members.size() > 1;
    const bool hasSpace = leader && idle && state.members.size() < kPartyCapacity;
    return PartyPermissions{hasSpace, member && idle, hasOtherMember, hasSpace,
                            localPlayerId.value > 0 && (state.partyId.value == 0 || (leader && idle))};
}

bool canTransferPartyLeadership(const PartyState& state, PartyPlayerId actorId, PartyPlayerId targetId) noexcept
{
    return !state.inDungeon && isLeader(state, actorId) && targetId != actorId && containsPlayer(state, targetId);
}

}  // namespace gameui
