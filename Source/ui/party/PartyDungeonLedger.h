#pragma once

#include <cstdint>
#include <map>
#include <set>

namespace gameui
{

// 组队副本运行簿记：同一 battle 只入战一次、只返城一次；
// 返城必须与启动登记的 party_dungeon_id 一致，迟到/错配一律拒收。
class PartyDungeonLedger
{
public:
    // 启动登记：battle 从未启动过才受理，并登记其运行标识。
    bool tryStart(std::uint32_t battleId, std::uint64_t partyDungeonId, std::int32_t copyId);
    // 返城校验：battle 已启动、未返城且运行标识一致才受理；受理即关闭该运行。
    bool acceptReturn(std::uint32_t battleId, std::uint64_t partyDungeonId, std::int32_t copyId);
    // battle 是否已启动过（含已返城），用于丢弃迟到的重复启动。
    bool started(std::uint32_t battleId) const;

private:
    // battle -> 运行标识；仅在启动后、返城前存在。
    struct Run { std::uint64_t id; std::int32_t copyId; };
    std::map<std::uint32_t, Run> m_active;
    // 已启动过的 battle 集合（启动永久去重）。
    std::set<std::uint32_t> m_started;
};

}  // namespace gameui
