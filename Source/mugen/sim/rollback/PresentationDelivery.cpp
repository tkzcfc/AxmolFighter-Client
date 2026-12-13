#include "PresentationDelivery.h"

#include "mugen/core/serialize/Hash.h"
#include <algorithm>
#include <limits>

namespace mugen::sim::rollback
{
namespace
{
// 尚未用于去重的环槽没有所属帧。
constexpr uint64_t kNoFrame = std::numeric_limits<uint64_t>::max();
}  // namespace

PresentationDelivery::PresentationDelivery(uint32_t depth) : m_depth(depth)
{
    m_presentedKeys.resize(m_depth);
    m_presentedKeyFrame.assign(m_depth, kNoFrame);
}

void PresentationDelivery::collect(uint64_t frame, const std::vector<PresentationEvent>& events)
{
    auto& keys = m_presentedKeys[presentationIndex(frame)];
    // 同帧重推要保留已交付的键，只有环槽改属另一帧时才能清空。
    if (m_presentedKeyFrame[presentationIndex(frame)] != frame)
    {
        keys.clear();
        m_presentedKeyFrame[presentationIndex(frame)] = frame;
    }
    for (const auto& event : events)
        if (keys.insert(eventKey(event)).second)
            m_eventsToPresent.push_back(event);
}

void PresentationDelivery::retractFrom(uint64_t frame)
{
    // 仅撤回尚未交付的旧分支事件及其键；同帧已交付事件的键必须保留。
    std::erase_if(m_eventsToPresent, [&](const PresentationEvent& event) {
        if (event.frame < frame)
            return false;
        const uint32_t index = presentationIndex(event.frame);
        if (m_presentedKeyFrame[index] == event.frame)
            m_presentedKeys[index].erase(eventKey(event));
        return true;
    });
}

uint64_t PresentationDelivery::eventKey(const PresentationEvent& event)
{
    ByteBuffer buffer;
    BinaryWriter writer(buffer);
    writer.write(event.frame);
    writer.write(event.entity);
    writer.write(event.ordinal);
    writer.write(hashCanonical(event.payload));
    writer.finish();
    return xxh64(buffer.data(), buffer.len());
}

void PresentationDelivery::reset()
{
    for (auto& keys : m_presentedKeys)
        keys.clear();
    for (auto& frame : m_presentedKeyFrame)
        frame = kNoFrame;
    m_eventsToPresent.clear();
}
}  // namespace mugen::sim::rollback
