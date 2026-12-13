#include "io/VfsFileUtils.h"

#include "mugen/core/io/ContentMount.h"
#include "mugen/core/io/FileUtils.h"
#include "vfs/Error.h"
#include "vfs/VirtualFileSystem.h"
#include "vfs/DirEntry.h"

#if (AX_TARGET_PLATFORM == AX_PLATFORM_ANDROID)
#    include "platform/android/FileUtils-android.h"
#    include "vfs/android/AndroidAssetBackend.h"
#    include "vfs/archive/ArchiveBackend.h"
#endif

#include <cctype>
#include <cstdint>

#if _AX_TESTS
#    include <chrono>
#    include <cstdlib>
#    include <filesystem>
#    include <fstream>
#    include "doctest/doctest.h"
#    ifdef _WIN32
#        include <io.h>
#    else
#        include <unistd.h>
#    endif
#endif

namespace
{
#if (AX_TARGET_PLATFORM != AX_PLATFORM_ANDROID)
bool mountContentDirectory(vfs::VirtualFileSystem& fs, const std::string& content)
{
    // 桌面直接只读挂载 Content 目录，原生资源仍由平台文件接口查找。
    const auto error = mugen::io::mountContentRoot(fs, content);
    if (error != vfs::Error::OK)
    {
        AXLOGE("VfsFileUtils: failed to mount Content directory '{}' read-only at /: {} ({})", content,
               vfs::errorName(error), vfs::errorMessage(error));
        return false;
    }
    AXLOGI("VfsFileUtils: mounted Content directory '{}' read-only at /", content);
    return true;
}
#endif

#if _AX_TESTS
bool validateTestWritableRoot(const char* root)
{
    if (!root || !*root)
    {
        AXLOGE("VfsFileUtils: AXMOL_TEST_WRITABLE_ROOT is required for tests; aborting startup");
        return false;
    }

    const auto path = std::filesystem::u8path(root);
    std::error_code error;
    if (!path.is_absolute() || !std::filesystem::is_directory(path, error) || error)
    {
        AXLOGE("VfsFileUtils: AXMOL_TEST_WRITABLE_ROOT must be an existing absolute directory; aborting startup");
        return false;
    }
#    ifdef _WIN32
    const bool writable = _waccess(path.c_str(), 2) == 0;
#    else
    const bool writable = access(path.c_str(), W_OK | X_OK) == 0;
#    endif
    if (!writable)
    {
        AXLOGE("VfsFileUtils: AXMOL_TEST_WRITABLE_ROOT must be writable; aborting startup");
        return false;
    }

    return true;
}
#endif

bool looksNativeAbsolute(std::string_view path)
{
    if (path.size() >= 2 && std::isalpha(static_cast<unsigned char>(path[0])) && path[1] == ':')
        return true;
    // UNC / Windows 扩展路径
    if (path.size() >= 2 && path[0] == '\\' && path[1] == '\\')
        return true;
    if (path.size() >= 2 && path[0] == '/' && path[1] == '/')
        return true;
    return false;
}

bool startsWithPath(std::string_view path, std::string_view prefix)
{
    if (path.size() < prefix.size())
        return false;
    if (path.compare(0, prefix.size(), prefix) != 0)
        return false;
    return path.size() == prefix.size() || path[prefix.size()] == '/';
}

/** 把反斜杠规范为正斜杠。 */
std::string normalizeSlashes(std::string_view filename)
{
    std::string path(filename);
    for (char& c : path)
    {
        if (c == '\\')
            c = '/';
    }
    return path;
}

/** Content/native（APK assets/native）下的路径跳过 VFS，只走平台 FileUtils。 */
bool isNativeContentRel(std::string_view path)
{
    std::string_view rel = path;
    if (!rel.empty() && rel.front() == '/')
        rel.remove_prefix(1);
    return startsWithPath(rel, "native");
}
}  // namespace

VfsFileUtils::VfsFileUtils(std::shared_ptr<vfs::VirtualFileSystem> fs, ax::FileUtils* native,
                           std::string nativeWritable)
    : m_fs(std::move(fs))
    , m_native(native)
    , m_nativeWritable(std::move(nativeWritable))
{
}

VfsFileUtils::~VfsFileUtils()
{
    // 重装可能在挂载新实例前失败，不能让进程绑定指向即将释放的 m_fs。
    mugen::io::clearVfsIfCurrent(m_fs.get());
    delete m_native;
    m_native = nullptr;
}

VfsFileUtils* VfsFileUtils::install()
{
    // 拆掉旧委托：若先前已是 VfsFileUtils，析构会释放其 m_native，避免泄漏与重复 addSearchPath。
    // destroyInstance == AX_SAFE_DELETE(s_sharedFileUtils)；setDelegate 也会 delete 旧实例。
    ax::FileUtils::destroyInstance();

    auto* native = ax::FileUtils::getInstance();
#if _AX_TESTS
    const char* testWritableRoot = std::getenv("AXMOL_TEST_WRITABLE_ROOT");
    if (!validateTestWritableRoot(testWritableRoot))
    {
        ax::FileUtils::destroyInstance();
        return nullptr;
    }
    // 必须改新建的原生实例；旧委托的路径会随 destroyInstance 丢失。
    native->setWritablePath(testWritableRoot);
#endif
    const std::string content    = native->getDefaultResourceRootPath();
    const std::string nativeUser = native->getNativeWritableAbsolutePath();
    auto fs                      = std::make_shared<vfs::VirtualFileSystem>();

#if (AX_TARGET_PLATFORM == AX_PLATFORM_ANDROID)
    // 禁止 mountNative("/", "assets/")：那是把 APK assets 当成真实文件系统目录。
    // 优先 content.vfs 只读挂到 `/`，否则用 Android AssetManager 挂 `/`。
    vfs::AndroidAssetBackend::setAssetManager(ax::FileUtilsAndroid::getAssetManager());
    vfs::Error assetErr{};
    auto assets = vfs::AndroidAssetBackend::create({}, nullptr, &assetErr);
    if (!assets)
    {
        AXLOGE("VfsFileUtils: AndroidAssetBackend::create failed: {} ({})", vfs::errorName(assetErr),
               vfs::errorMessage(assetErr));
        return nullptr;
    }

    vfs::Error srcErr{};
    auto archiveSrc = assets->archiveSource("content.vfs", &srcErr);
    vfs::Error mountErr{};
    if (archiveSrc)
    {
        auto archive = vfs::ArchiveBackend::create(archiveSrc, {}, &mountErr);
        if (!archive || fs->mount("/", archive, vfs::MountOptions{0, vfs::MountFlags::ReadOnly}, &mountErr) == 0)
        {
            AXLOGE("VfsFileUtils: failed to mount assets/content.vfs at /: {} ({})", vfs::errorName(mountErr),
                   vfs::errorMessage(mountErr));
            return nullptr;
        }
        AXLOGI("VfsFileUtils: mounted assets/content.vfs at /");
    }
    else
    {
        if (fs->mount("/", assets, vfs::MountOptions{0, vfs::MountFlags::ReadOnly}, &mountErr) == 0)
        {
            AXLOGE("VfsFileUtils: failed to mount Android assets at /: {} ({})", vfs::errorName(mountErr),
                   vfs::errorMessage(mountErr));
            return nullptr;
        }
        AXLOGI("VfsFileUtils: mounted Android AssetManager at / (no content.vfs)");
    }
#else
    if (!mountContentDirectory(*fs, content))
        return nullptr;
#endif

    const vfs::Error userErr = mugen::io::mountUserWritable(*fs, nativeUser);
    if (userErr != vfs::Error::OK)
    {
        AXLOGE("VfsFileUtils: failed to mount writable '{}' at /user: {} ({})", nativeUser, vfs::errorName(userErr),
               vfs::errorMessage(userErr));
        return nullptr;
    }
    AXLOGI("VfsFileUtils: mounted {} at /user", nativeUser);

    // Content/native（APK：assets/native）不进 VFS，由原生 FileUtils 解析相对路径。
    native->addSearchPath("native", /*front=*/true);
    AXLOGI("VfsFileUtils: native FileUtils search path +native (for Content/native / assets/native)");

    // 编译后的着色器在 exeDir/axslc（或 APK assets/axslc）。ProgramManager 会向当前
    // FileUtils 委托加搜索路径，但 VfsFileUtils::fullPathForFilename 在 VFS 未命中时
    // 回落到 m_native，须在此同步挂上，否则启动后找不到 shader。
#if (AX_TARGET_PLATFORM == AX_PLATFORM_WIN32) || (AX_TARGET_PLATFORM == AX_PLATFORM_LINUX)
    const std::string axslcDir = ax::FileUtils::getAppRoot() + "axslc";
    native->addSearchPath(axslcDir);
    AXLOGI("VfsFileUtils: native FileUtils search path +{} (compiled shaders)", axslcDir);
#else
    native->addSearchPath("axslc");
    AXLOGI("VfsFileUtils: native FileUtils search path +axslc (compiled shaders)");
#endif

    auto* self = new VfsFileUtils(fs, native, nativeUser);
    self->init();
    // getInstance() 已把 native 放进 s_sharedFileUtils；setDelegate 会 delete 旧实例。
    // 先卸掉指针，避免 setDelegate 删掉我们要持有的 m_native（由 ~VfsFileUtils 负责释放）。
    s_sharedFileUtils = nullptr;
    ax::FileUtils::setDelegate(self);
    mugen::io::setVfs(fs.get());
    return self;
}

bool VfsFileUtils::init()
{
    _defaultResRootPath  = "/";
    _writablePath        = "/user/";
    _searchPathArray     = {"/"};
    _originalSearchPaths = {"/"};
    return true;
}

std::string VfsFileUtils::toVfsPath(std::string_view filename) const
{
    std::string path = normalizeSlashes(filename);
    if (path.empty() || looksNativeAbsolute(path))
        return {};
    // native/ 跳过 VFS：MediaPlayer / 平台解码用 m_native + search path "native" 解析
    if (isNativeContentRel(path))
        return {};
    // 交 VFS 的逻辑路径且不是 `/` 开头时，前补 `/`（于是 mugen/xxx.png 与 /mugen/xxx.png）
    if (path.front() != '/')
        path.insert(path.begin(), '/');
    return path;
}

ax::FileUtils::Status VfsFileUtils::readVfs(const std::string& vfsPath, ax::ResizableBuffer* buffer) const
{
    vfs::Error err{};
    auto stream = m_fs->openFileStream(vfsPath, ax::IFileStream::Mode::READ, &err);
    if (!stream)
        return err == vfs::Error::NOT_FOUND ? ax::FileUtils::Status::NotExists : ax::FileUtils::Status::OpenFailed;

    const int64_t size = stream->size();
    if (size < 0)
        return ax::FileUtils::Status::ObtainSizeFailed;
    if (size > static_cast<int64_t>(UINT32_MAX))
        return ax::FileUtils::Status::TooLarge;

    buffer->resize(static_cast<size_t>(size));
    if (size == 0)
        return ax::FileUtils::Status::OK;

    size_t done        = 0;
    const size_t total = static_cast<size_t>(size);
    while (done < total)
    {
        const int n = stream->read(static_cast<char*>(buffer->buffer()) + done,
                                   static_cast<unsigned int>(total - done));
        if (n <= 0)
            break;
        done += static_cast<size_t>(n);
    }
    if (done != total)
    {
        // 不把残片留给调用方：getDataFromFile 常忽略 Status
        AXLOGE("VfsFileUtils: short read '{}' got {}/{} bytes", vfsPath, static_cast<unsigned long long>(done),
               static_cast<unsigned long long>(total));
        buffer->resize(0);
        return ax::FileUtils::Status::ReadFailed;
    }
    return ax::FileUtils::Status::OK;
}

ax::FileUtils::Status VfsFileUtils::getContents(std::string_view filename, ax::ResizableBuffer* buffer) const
{
    const std::string vfsPath = toVfsPath(filename);
    if (!vfsPath.empty() && m_fs->isFile(vfsPath))
        return readVfs(vfsPath, buffer);
    return m_native->getContents(filename, buffer);
}

std::unique_ptr<ax::IFileStream> VfsFileUtils::openFileStream(std::string_view filePath,
                                                             ax::IFileStream::Mode mode) const
{
    const std::string vfsPath = toVfsPath(filePath);
    if (!vfsPath.empty())
    {
        if (mode == ax::IFileStream::Mode::READ)
        {
            if (m_fs->isFile(vfsPath))
                return m_fs->openFileStream(vfsPath, mode);
        }
        else
        {
            // 写：有 VFS 路径则先试 VFS（可写性由 VirtualFileSystem / 后端决定）；失败再回落 m_native
            auto stream = m_fs->openFileStream(vfsPath, mode);
            if (stream)
                return stream;
        }
    }
    return m_native->openFileStream(filePath, mode);
}

int64_t VfsFileUtils::getFileSize(std::string_view filepath) const
{
    const std::string vfsPath = toVfsPath(filepath);
    if (!vfsPath.empty() && m_fs->isFile(vfsPath))
        return m_fs->fileSize(vfsPath);
    return m_native->getFileSize(filepath);
}

std::string VfsFileUtils::getWritablePath() const
{
    return _writablePath.empty() ? std::string{"/user/"} : _writablePath;
}

std::string VfsFileUtils::getNativeWritableAbsolutePath() const
{
    return m_nativeWritable.empty() ? m_native->getNativeWritableAbsolutePath() : m_nativeWritable;
}

std::string VfsFileUtils::fullPathForFilename(std::string_view filename) const
{
    if (filename.empty())
        return {};

    const std::string normalized = normalizeSlashes(filename);
    if (looksNativeAbsolute(normalized))
        return m_native->fullPathForFilename(filename);

    const std::string vfsPath = toVfsPath(filename);
    if (!vfsPath.empty() && m_fs->isFile(vfsPath))
        return vfsPath;

    return m_native->fullPathForFilename(filename);
}

bool VfsFileUtils::isFileExistInternal(std::string_view filename) const
{
    const std::string vfsPath = toVfsPath(filename);
    if (!vfsPath.empty() && m_fs->isFile(vfsPath))
        return true;
    // VFS 未命中（含 native/ 经 toVfsPath 返回空）：回落 m_native，不按项目目录前缀提前 false
    return m_native->isFileExistInternal(filename);
}

bool VfsFileUtils::isDirectoryExistInternal(std::string_view dirPath) const
{
    const std::string vfsPath = toVfsPath(dirPath);
    if (!vfsPath.empty() && m_fs->isDir(vfsPath))
        return true;
    return m_native->isDirectoryExistInternal(dirPath);
}

std::vector<std::string> VfsFileUtils::listFiles(std::string_view dirPath) const
{
    const std::string vfsPath = toVfsPath(dirPath);
    if (!vfsPath.empty() && m_fs->isDir(vfsPath))
    {
        std::vector<std::string> files;
        std::string dir = vfsPath;
        if (!dir.empty() && dir.back() != '/')
            dir += '/';
        for (const auto& entry : m_fs->list(dir))
            files.push_back(dir + entry.name + (entry.type == vfs::FileType::DIR ? "/" : ""));
        return files;
    }
    return m_native->listFiles(dirPath);
}

void VfsFileUtils::listFilesRecursively(std::string_view dirPath, std::vector<std::string>* files) const
{
    if (!files)
        return;
    const std::string vfsPath = toVfsPath(dirPath);
    if (!vfsPath.empty() && m_fs->isDir(vfsPath))
    {
        m_fs->walk(vfsPath, [files](const std::string& fullPath, const vfs::DirEntry& entry) {
            files->push_back(entry.type == vfs::FileType::DIR ? fullPath + "/" : fullPath);
            return true;
        });
        return;
    }
    m_native->listFilesRecursively(dirPath, files);
}

bool VfsFileUtils::createDirectories(std::string_view dirPath) const
{
    const std::string vfsPath = toVfsPath(dirPath);
    if (!vfsPath.empty())
    {
        if (m_fs->createDirs(vfsPath) == vfs::Error::OK)
            return true;
    }
    return m_native->createDirectories(dirPath);
}

bool VfsFileUtils::removeDirectory(std::string_view dirPath) const
{
    const std::string vfsPath = toVfsPath(dirPath);
    if (!vfsPath.empty())
    {
        if (m_fs->removeDir(vfsPath, true) == vfs::Error::OK)
            return true;
    }
    return m_native->removeDirectory(dirPath);
}

bool VfsFileUtils::removeFile(std::string_view filepath) const
{
    const std::string vfsPath = toVfsPath(filepath);
    if (!vfsPath.empty())
    {
        if (m_fs->removeFile(vfsPath) == vfs::Error::OK)
            return true;
    }
    return m_native->removeFile(filepath);
}

bool VfsFileUtils::renameFile(std::string_view oldfullpath, std::string_view newfullpath) const
{
    const std::string oldVfs = toVfsPath(oldfullpath);
    const std::string newVfs = toVfsPath(newfullpath);
    if (!oldVfs.empty() && !newVfs.empty())
    {
        if (m_fs->moveFile(oldVfs, newVfs) == vfs::Error::OK)
            return true;
    }
    return m_native->renameFile(oldfullpath, newfullpath);
}

bool VfsFileUtils::renameFile(std::string_view path, std::string_view oldname, std::string_view name) const
{
    std::string base(path);
    if (!base.empty() && base.back() != '/')
        base += '/';
    return renameFile(base + std::string(oldname), base + std::string(name));
}

#if _AX_TESTS
#    if (AX_TARGET_PLATFORM != AX_PLATFORM_ANDROID)
TEST_CASE("VfsFileUtils mounts the real Content directory read-only" * doctest::test_suite("RuntimeIsolation"))
{
    const auto* root = std::getenv("AXMOL_TEST_WRITABLE_ROOT");
    REQUIRE(validateTestWritableRoot(root));
    const auto directory = std::string(root) + "/mount-" +
                           std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto path = std::filesystem::u8path(directory);
    vfs::VirtualFileSystem fs;
    CHECK_FALSE(mountContentDirectory(fs, directory));
    CHECK(fs.mounts().empty());
    REQUIRE(std::filesystem::create_directory(path));
    {
        std::ofstream(path / "content.vfs") << "not an archive";
        std::ofstream(path / "loose.txt") << "loose";
    }
    CHECK_FALSE(mountContentDirectory(fs, directory + "/loose.txt"));
    CHECK(fs.mounts().empty());
    CHECK(mountContentDirectory(fs, directory + "/"));
    std::string bytes;
    CHECK(fs.readFile("/loose.txt", bytes) == vfs::Error::OK);
    CHECK(bytes == "loose");
    CHECK(fs.writeFile("/loose.txt", "changed") == vfs::Error::READ_ONLY);
    CHECK(std::filesystem::remove(path / "loose.txt"));
    CHECK(std::filesystem::remove(path / "content.vfs"));
    CHECK(std::filesystem::remove(path));
}
#    endif

TEST_CASE("VfsFileUtils releases only its own VFS binding" * doctest::test_suite("RuntimeIsolation"))
{
    vfs::VirtualFileSystem previous;
    vfs::VirtualFileSystem replacement;
    auto* binding = &previous;
    mugen::io::detail::clearVfsBinding(binding, &previous);
    CHECK(binding == nullptr);

    binding = &replacement;
    mugen::io::detail::clearVfsBinding(binding, &previous);
    CHECK(binding == &replacement);
}

TEST_CASE("VfsFileUtils test writable root rejects missing and relative paths" * doctest::test_suite("RuntimeIsolation"))
{
    CHECK_FALSE(validateTestWritableRoot(nullptr));
    CHECK_FALSE(validateTestWritableRoot(""));
    CHECK_FALSE(validateTestWritableRoot("."));
}

TEST_CASE("VfsFileUtils test writable root is applied before mounting" * doctest::test_suite("RuntimeIsolation"))
{
    const char* root = std::getenv("AXMOL_TEST_WRITABLE_ROOT");
    REQUIRE(root);
    std::string expected(root);
    if (expected.empty() || expected.back() != '/')
        expected += '/';
    auto* files = ax::FileUtils::getInstance();
    CHECK(files->getNativeWritableAbsolutePath() == expected);
    CHECK(files->getWritablePath() == "/user/");
}
#endif
