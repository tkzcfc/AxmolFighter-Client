#pragma once

#include "net/game_types.pb.h"
#include <vector>

namespace gameui
{
class PetLocalState
{
public:
    struct State { int configId = 0, level = 1, star = 0; };
    static PetLocalState& instance() { static PetLocalState state; return state; }
    void loadFromServer(const PB::Types::CharacterInfo&) {}
    std::vector<State> list() const { return {}; }
    int activeId() const { return 0; }
};
}
