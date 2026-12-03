#pragma once

#include "net/game_types.pb.h"
#include <vector>

namespace gameui
{
class WeaponLocalState
{
public:
    struct State { int configId = 0, level = 1, star = 0, grade = 0, skinId = 0, skillId = 0; };
    static WeaponLocalState& instance() { static WeaponLocalState state; return state; }
    void loadFromServer(int, const PB::Types::CharacterInfo&) {}
    std::vector<State> snapshotAll() const { return {}; }
    int appearanceId() const { return 0; }
};
}
