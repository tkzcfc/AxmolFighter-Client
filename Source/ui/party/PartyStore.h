#pragma once

#include "PartyState.h"

#include <cstdint>
#include <map>

namespace gameui
{

enum class PartyStateError : std::uint8_t
{
    None,
    EmptyMemberList,
    CapacityExceeded,
    InvalidPlayerId,
    DuplicatePlayer,
    MissingLeader,
    InvalidName,
    InvalidEmptyState,
    MissingRevision,
    MemberSlotInvalid,
    StaleRevision,
    ConflictingRevision,
};

// 服务端队伍快照的唯一权威落库点。修订水位按 party_id 分别记录：
// 跨队伍切换不互相排斥，空成员墓碑同样推进水位以拒收迟到的旧快照。
class PartyStore
{
public:
    // 校验共享给全部成员快照路径；members 为空表示空态或墓碑，一律放行。
    static PartyStateError validate(const PartyState& state) noexcept;
    // 无效、更旧或同修订不同内容的快照原样丢弃，当前状态不变。
    bool replace(PartyState state, PartyStateError& error);
    void clear() noexcept;

    const PartyState& state() const noexcept { return m_state; }

private:
    PartyState m_state;
    // 每个 party_id 已见到的最高修订水位。
    std::map<std::uint64_t, std::uint64_t> m_revisionWatermark;
};

}  // namespace gameui
