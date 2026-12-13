#include "mugen/avatar/data/SpineAssetQuery.h"
#include "mugen/avatar/AvatarPaths.h"
#include "mugen/conf/ReflectedConfig.h"

namespace mugen::avatar
{
// 由 resSpineId 解析动作文件。
std::string motionFile(int32_t resSpineId)
{
    const auto* spine = conf::Config::instance().find<conf::ResSpineConfig>(resSpineId);
    return spine ? AvatarPaths::motionFileFromSpine(spine->fileName) : std::string{};
}
}  // namespace mugen::avatar
