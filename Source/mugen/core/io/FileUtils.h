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

// 旧委托析构时只解除自己的绑定，保留已接管的实例。
void clearVfsIfCurrent(const vfs::VirtualFileSystem* owner);

// 返回入口已设置的 VFS。调用前必须已经 setVfs。
vfs::VirtualFileSystem* vfs();

namespace detail
{
// 绑定槽由调用方提供，局部夹具无需替换进程 VFS。
void clearVfsBinding(vfs::VirtualFileSystem*& binding, const vfs::VirtualFileSystem* owner);
}  // namespace detail

}  // namespace io

NS_MG_END
