#include "resource/LoadTask.h"

#include "resource/detail/LoaderCore.h"

#include "axmol.h"

namespace gameres
{

std::shared_ptr<detail::LoaderCore> LoadTask::activeCore() const
{
    auto core = m_core.lock();
    if (!core || core->isCancelledFlag() || m_entry->isFinished())
        return {};
    return core;
}

bool LoadTask::isActive() const
{
    return activeCore() != nullptr;
}

void LoadTask::complete()
{
    if (auto core = activeCore())
        core->completeEntry(m_entry);
}

void LoadTask::fail(std::string_view error)
{
    if (auto core = activeCore())
        core->failEntry(m_entry, std::string(error));
}

void LoadTask::cancel()
{
    if (auto core = activeCore())
        core->cancelEntry(m_entry);
}

bool LoadTask::isCancelled() const
{
    auto core = m_core.lock();
    return !core || core->isCancelledFlag() || m_entry->status == detail::EntryStatus::Cancelled;
}

void LoadTask::runOnWorker(std::function<void()> work, std::function<void()> then)
{
    if (!isActive())
        return;
    ax::Director::getInstance()->getJobSystem()->enqueue(
        std::move(work), [core = m_core, entry = m_entry, then = std::move(then)]() mutable {
            if (auto locked = core.lock())
                locked->postMainThreadJob(entry, std::move(then));
        });
}

ResourcePtr LoadTask::spawnResource(ResourcePtr child)
{
    if (auto core = activeCore())
        return core->spawnChild(m_entry, std::move(child))->resource;
    return child;
}

void LoadTask::onChildrenDone(std::function<void()> fn)
{
    if (auto core = activeCore())
        core->setOnChildrenDone(m_entry, std::move(fn));
}

bool LoadTask::anyChildFailed() const
{
    auto core = m_core.lock();
    return core && core->anyChildFailed(m_entry);
}

}  // namespace gameres
