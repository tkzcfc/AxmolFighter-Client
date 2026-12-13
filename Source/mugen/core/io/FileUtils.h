#pragma once

#include "../StdC.h"

namespace vfs
{
class VirtualFileSystem;
}

NS_MG_BEGIN

namespace io
{

// 进程入口设置的 VFS。整个进程只有一个实例，客户端 FileUtils 代理持有它。
void setVfs(vfs::VirtualFileSystem* fs);

// 返回入口已设置的 VFS。调用前必须已经 setVfs。
vfs::VirtualFileSystem* vfs();

}  // namespace io

NS_MG_END
