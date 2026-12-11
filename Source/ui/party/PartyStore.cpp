#include "PartyStore.h"

#include <algorithm>
#include <cstddef>
#include <set>
#include <utility>

namespace gameui
{

PartyStateError PartyStore::validate(const PartyState& state) noexcept
{
    if (state.revision == 0)
        return PartyStateError::MissingRevision;
    if (state.members.empty())
        // 空态（party_id=0）与墓碑（party_id 非 0）都合法；其余字段不参与校验。
        return PartyStateError::None;
    if (state.partyId.value == 0)
        return PartyStateError::InvalidEmptyState;
    if (state.members.size() > kPartyCapacity)
        return PartyStateError::CapacityExceeded;
    if (state.name.empty())
        return PartyStateError::InvalidName;

    std::set<std::int32_t> slots;
    for (std::size_t i = 0; i < state.members.size(); ++i)
    {
        const auto playerId = state.members[i].playerId;
        if (playerId.value <= 0)
            return PartyStateError::InvalidPlayerId;
        if (std::find_if(state.members.begin(), state.members.begin() + static_cast<std::ptrdiff_t>(i),
                         [playerId](const PartyMemberState& member) { return member.playerId == playerId; }) !=
            state.members.begin() + static_cast<std::ptrdiff_t>(i))
            return PartyStateError::DuplicatePlayer;
        // 槽位是服务端的稳定队伍顺序：必须非负且互不相同。
        if (state.members[i].slot < 0 || !slots.insert(state.members[i].slot).second)
            return PartyStateError::MemberSlotInvalid;
    }

    const auto leader = std::find_if(state.members.begin(), state.members.end(), [&state](const PartyMemberState& member) {
        return member.playerId == state.leaderPlayerId;
    });
    if (state.leaderPlayerId.value <= 0 || leader == state.members.end() || !leader->online)
        return PartyStateError::MissingLeader;

    return PartyStateError::None;
}

bool PartyStore::replace(PartyState state, PartyStateError& error)
{
    error = validate(state);
    if (error != PartyStateError::None)
        return false;
    const auto partyKey = state.partyId.value;
    auto& watermark = m_revisionWatermark[partyKey];
    if (state.revision < watermark)
    {
        error = PartyStateError::StaleRevision;
        return false;
    }
    // 同修订只接受内容一致的回放：任何同修订差异都是冲突。
    if (state.revision == watermark && state != m_state)
    {
        error = PartyStateError::ConflictingRevision;
        return false;
    }
    // 旧队墓碑可推进其水位，但不能抹掉已加入的新队成员。
    if (m_state.partyId.value != 0 && state.partyId != m_state.partyId)
    {
        if (state.members.empty())
        {
            watermark = state.revision;
            return true;
        }
        if (partyActive(m_state))
        {
            error = PartyStateError::ConflictingRevision;
            return false;
        }
    }
    watermark = state.revision;
    m_state = std::move(state);
    return true;
}

void PartyStore::clear() noexcept
{
    m_state = {};
    m_revisionWatermark.clear();
}

}  // namespace gameui
