#pragma once

#include "ui/input/ArtifactLoadoutStore.h"

namespace artifact_test
{
struct CacheStub
{
    bool fail = false;
    int attempts = 0;
    int64_t characterId = 0;
    std::vector<mugen::sim::ArtifactSlotSetup> slots;
};
inline CacheStub cache;
}
