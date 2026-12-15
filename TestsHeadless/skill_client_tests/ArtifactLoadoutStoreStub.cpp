#include "stubs/ArtifactCacheStub.h"

namespace gameui
{
bool saveArtifactSlotsForCharacter(int64_t characterId, const std::vector<mugen::sim::ArtifactSlotSetup>& slots)
{
    auto& cache = artifact_test::cache;
    ++cache.attempts;
    if (cache.fail)
        return false;
    cache.characterId = characterId;
    cache.slots = slots;
    return true;
}
}  // namespace gameui
