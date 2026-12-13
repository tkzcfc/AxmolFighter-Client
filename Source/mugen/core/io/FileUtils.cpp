#include "FileUtils.h"

NS_MG_BEGIN

namespace io
{
namespace
{
vfs::VirtualFileSystem* s_vfs = nullptr;
}  // namespace

void setVfs(vfs::VirtualFileSystem* fs)
{
    s_vfs = fs;
}

void detail::clearVfsBinding(vfs::VirtualFileSystem*& binding, const vfs::VirtualFileSystem* owner)
{
    if (binding == owner)
        binding = nullptr;
}

void clearVfsIfCurrent(const vfs::VirtualFileSystem* owner)
{
    detail::clearVfsBinding(s_vfs, owner);
}

vfs::VirtualFileSystem* vfs()
{
    MG_ASSERT(s_vfs != nullptr);
    return s_vfs;
}

}  // namespace io

NS_MG_END
