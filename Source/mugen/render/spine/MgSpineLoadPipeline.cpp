#include "MgSpineLoadPipeline.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/render/spine/MgSpineBackend.h"
#    include "mugen/render/spine/MgSpineUtils.h"
#    include "mugen/render/spine/SpineSkeletonCache.h"

#    include <algorithm>
#    include <cstdlib>
#    include <mutex>
#    include <optional>
#    include <shared_mutex>
#    include <unordered_set>
#    include <utility>

NS_MG_BEGIN

namespace
{

// 每次启动独立的解析屏障。排队中的任务可晚于 reset 出队，但不能再访问引擎。
struct ParseBarrier
{
    std::shared_mutex gate;  // 读锁覆盖解析和投递，写锁等待二者结束
    bool closed = false;     // 仅在锁内访问
};

// 会话仅由主线程管理，关停时只允许屏障随队列中的任务存活。
struct ParseSession
{
    std::shared_ptr<ParseBarrier> barrier = std::make_shared<ParseBarrier>();  // 本次启动的屏障
    std::unordered_set<std::shared_ptr<MgSpineLoadPipeline>> pending;  // 主线程持有至完成或取消
};

// 某些平台在静态析构期才销毁 AppDelegate，关闭入口不能依赖静态对象析构顺序。
ParseSession* activeSession = nullptr;
bool closingSession = false;  // 释放旧回调期间禁止重入启动

// 读文件头部一小段做版本探测（主线程可承受的小读）；文件打不开返回 std::nullopt
std::optional<MgSpineRuntime> probeSpineRuntime(std::string_view skeletonFile)
{
#    if MG_SPINE_USE_3_4
    auto fullPath = ax::FileUtils::getInstance()->fullPathForFilename(skeletonFile);
    auto stream   = ax::FileUtils::getInstance()->openFileStream(fullPath, ax::IFileStream::Mode::READ);
    if (!stream)
        return std::nullopt;
    char buf[256];
    const int readBytes = stream->read(buf, sizeof(buf));
    if (readBytes <= 0)
        return std::nullopt;
    return runtimeFromSkeletonData(buf, static_cast<size_t>(readBytes));
#    else
    if (ax::FileUtils::getInstance()->isFileExist(skeletonFile))
        return MgSpineRuntime::Axmol;
    return std::nullopt;
#    endif
}

}  // namespace

void MgSpineLoadPipeline::initialize()
{
    if (activeSession || closingSession)
        return;
    // std::exit 不展开栈上的 AppDelegate，须在静态资源析构前关闭。
    static const int registered = std::atexit(&MgSpineLoadPipeline::shutdown);
    if (registered != 0)
    {
        MG_LOG_E("MgSpineLoadPipeline: failed to register exit handler");
        return;
    }
    activeSession = new ParseSession();
}

bool MgSpineLoadPipeline::isActive()
{
    return activeSession != nullptr;
}

void MgSpineLoadPipeline::shutdown()
{
    std::unique_ptr<ParseSession> session(std::exchange(activeSession, nullptr));
    if (!session)
        return;
    closingSession = true;
    {
        std::unique_lock lock(session->barrier->gate);
        session->barrier->closed = true;
    }
    // 先使缓存等待者失效，再在锁外释放管线持有的业务回调。
    SpineSkeletonCache::cancelPending();
    session.reset();
    closingSession = false;
}

void MgSpineLoadPipeline::start(std::string_view skeletonFile,
                                std::vector<std::string> atlasFiles,
                                float scale,
                                bool exclusive,
                                SkeletonCallback onDone)
{
    if (!activeSession || skeletonFile.empty())
    {
        onDone(nullptr);
        return;
    }

    const auto runtime = probeSpineRuntime(skeletonFile);
    if (!runtime.has_value())
    {
        MG_LOG_E("MgSpineLoadPipeline: skeleton '{}' not readable", skeletonFile);
        onDone(nullptr);
        return;
    }

    // 在 start() 内 new，才能既用私有构造，又正确初始化 enable_shared_from_this
    std::shared_ptr<MgSpineLoadPipeline> self(new MgSpineLoadPipeline());
    self->m_onSkeleton   = std::move(onDone);
    self->m_runtime      = *runtime;
    self->m_backend      = &MgSpineBackend::of(*runtime);
    self->m_exclusive    = exclusive;
    self->m_skeletonFile = std::string(skeletonFile);
    self->m_atlasFiles   = resolveAtlasFiles(skeletonFile, atlasFiles);
    self->run(scale);
}

void MgSpineLoadPipeline::loadAtlas(MgSpineRuntime runtime, std::vector<std::string> atlasFiles, AtlasCallback onDone)
{
    atlasFiles.erase(std::remove(atlasFiles.begin(), atlasFiles.end(), std::string()), atlasFiles.end());
    if (!activeSession || atlasFiles.empty())
    {
        onDone(nullptr);
        return;
    }

    std::shared_ptr<MgSpineLoadPipeline> self(new MgSpineLoadPipeline());
    self->m_onAtlas    = std::move(onDone);
    self->m_runtime    = runtime;
    self->m_backend    = &MgSpineBackend::of(runtime);
    self->m_atlasFiles = std::move(atlasFiles);
    self->run(0.0f);
}

MgSpineLoadPipeline::~MgSpineLoadPipeline() = default;

void MgSpineLoadPipeline::run(float scale)
{
    activeSession->pending.insert(shared_from_this());
    auto weak = weak_from_this();
    prewarmTexturesOnMain(collectTexturePaths(m_atlasFiles), [weak]() {
        if (auto self = weak.lock())
            self->notifyTexturesReady();
    });

    auto* director = ax::Director::getInstance();
    auto barrier = activeSession->barrier;
    director->getJobSystem()->enqueue([barrier, scheduler = director->getScheduler(), weak, scale]() {
        std::shared_lock lock(barrier->gate);
        if (barrier->closed)
            return;
        if (auto self = weak.lock())
        {
            self->parseOnWorker(scale);
            // 投递后主线程可能立即完成并移除 pending，最后一份引用须留在主线程。
            self.reset();
            scheduler->runOnAxmolThread([weak]() {
                if (auto pipeline = weak.lock())
                    pipeline->notifyParseDone();
            });
        }
    });
}

void MgSpineLoadPipeline::parseOnWorker(float scale)
{
    // 不建纹理（纯文本解析），纹理在主线程收尾时绑定
    if (void* native = m_backend->createAtlasHandle(m_atlasFiles))
        m_atlas = std::make_unique<MgAtlasHandle>(m_runtime, native);
    else
        MG_LOG_E("MgSpineLoadPipeline: failed to build atlas for '{}'",
                 m_skeletonFile.empty() ? m_atlasFiles.front() : m_skeletonFile);

    if (m_atlas && m_onSkeleton)
    {
        ax::Data skelData = ax::FileUtils::getInstance()->getDataFromFile(m_skeletonFile);
        if (skelData.isNull() || skelData.getSize() <= 0)
        {
            MG_LOG_E("MgSpineLoadPipeline: failed to read skeleton '{}'", m_skeletonFile);
        }
        else
        {
            // parseWithAtlas 成功接管 atlas，失败时内部释放
            m_data = m_backend->parseWithAtlas(skelData, m_atlas->release(), scale, m_skeletonFile);
            m_atlas.reset();
        }
    }
}

void MgSpineLoadPipeline::notifyTexturesReady()
{
    m_texturesReady = true;
    tryFinish();
}

void MgSpineLoadPipeline::notifyParseDone()
{
    m_parseDone = true;
    tryFinish();
}

void MgSpineLoadPipeline::tryFinish()
{
    if (m_finished || !m_parseDone || !m_texturesReady)
        return;
    m_finished = true;
    activeSession->pending.erase(shared_from_this());

    if (m_onSkeleton)
    {
        if (m_data)
        {
            // 先绑定纹理再材质化（AttachmentVertices 需要纹理）
            m_backend->bindAtlasTextures(m_data->nativeAtlas());
            m_backend->materialize(*m_data);
            m_data->m_exclusive = m_exclusive;
        }
        auto onDone = std::move(m_onSkeleton);
        onDone(std::move(m_data));
        return;
    }

    if (m_atlas)
        m_backend->bindAtlasTextures(m_atlas->native());
    auto onDone = std::move(m_onAtlas);
    onDone(std::move(m_atlas));
}

NS_MG_END

#endif
