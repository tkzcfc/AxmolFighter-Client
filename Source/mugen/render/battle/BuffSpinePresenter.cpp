#include "BuffSpinePresenter.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/conf/battle/BuffDef.h"
#    include "mugen/conf/battle/RoleDef.h"

#    include <algorithm>
#    include <memory>

NS_MG_BEGIN

namespace
{
constexpr int32_t kAppearStage    = 1;
constexpr int32_t kContinueStage  = 2;
constexpr int32_t kDisappearStage = 3;
constexpr int32_t kBackZOrder     = -99;
constexpr int32_t kFrontZOrder    = 0;

constexpr const char* kAppearAnimation    = "appear";
constexpr const char* kContinueAnimation  = "continue";
constexpr const char* kDisappearAnimation = "disappear";
}  // namespace

float BuffSpinePresenter::offsetAxis(const std::vector<int32_t>& values, size_t index)
{
    return index < values.size() ? static_cast<float>(values[index]) : 0.0f;
}

BuffSpinePresenter::~BuffSpinePresenter()
{
    clear();
    m_lifeToken.reset();
}

void BuffSpinePresenter::consume(const sim::PresentationEvent& event,
                                 int32_t roleId,
                                 ax::Node* frontHost,
                                 ax::Node* backHost)
{

    if (std::holds_alternative<sim::EntityDespawned>(event.payload))
    {
        remove(event.entity.value);
        return;
    }

    const auto* buff = std::get_if<sim::BuffSpine>(&event.payload);
    if (!buff)
        return;
    const BuffKey key{event.entity.value, buff->serial};

    if (buff->stage == 0)
    {
        remove(event.entity.value, buff->serial);
        return;
    }

    auto existing = m_items.find(key);
    if (existing != m_items.end())
    {
        auto& item = existing->second;
        if (item.spineId != buff->spineId || item.buffId != buff->buffId)
        {
            erase(existing);
            existing = m_items.end();
        }
        else if (buff->stage == kDisappearStage)
        {
            if (item.stage == kDisappearStage)
                return;
            item.stage = kDisappearStage;
            if (!item.host || !item.host->getParent() || !play(key, kDisappearAnimation, false))
                erase(existing);
            return;
        }
        else if (item.stage == kDisappearStage)
        {
            erase(existing);
            existing = m_items.end();
        }
        else if (item.stage == buff->stage)
            return;
        else if (buff->stage == kContinueStage)
        {
            item.stage = kContinueStage;
            if (!play(key, kContinueAnimation, true))
                erase(existing);
            return;
        }
        else
        {
            // 同一 serial 的重新添加从 appear 重新建立，避免旧的 disappear 回调吞掉新实例。
            erase(existing);
            existing = m_items.end();
        }
    }
    if (roleId <= 0 || buff->spineId <= 0 || buff->buffId <= 0)
        return;

    const auto* role = conf::Config::instance().find<conf::battle::RoleDef>(roleId);
    const auto* definition = conf::Config::instance().find<conf::battle::BuffDef>(buff->buffId);
    if (!role || !definition || definition->presentation.spineId <= 0 ||
        definition->presentation.spineId != buff->spineId)
        return;
    if (!conf::Config::instance().find<conf::ResSpineConfig>(buff->spineId))
    {
        MG_LOG_W("BuffSpinePresenter: spine {} is missing for buff {}", buff->spineId, buff->buffId);
        return;
    }
    ax::Node* host = definition->presentation.spineLayer == 1 ? backHost : frontHost;
    if (!host || !host->getParent())
        return;

    auto* node = MgSkeletonAnimation::createFromCache(buff->spineId);
    if (!node)
    {
        MG_LOG_W("BuffSpinePresenter: failed to load spine {} for buff {}", buff->spineId, buff->buffId);
        return;
    }

    node->setAutoUpdate(false);
    node->setTimeScale(1.0f);
    node->setPosition(offsetAxis(role->buffPos, 0) + offsetAxis(definition->presentation.spineOffsets, 0),
                      offsetAxis(role->buffPos, 1) + offsetAxis(definition->presentation.spineOffsets, 1));
    node->setScale(role->buffScale.toFloatForRender());
    host->addChild(node, definition->presentation.spineLayer == 1 ? kBackZOrder : kFrontZOrder);
    node->update(0.0f);

    BuffItem item;
    item.node                  = node;
    item.host                  = host;
    item.stage                 = buff->stage;
    item.spineId               = buff->spineId;
    item.buffId                = buff->buffId;
    item.continueAfterAppear   = definition->presentation.spineStep.size() >= 2 &&
                                definition->presentation.spineStep[1] == 1;
    m_items.emplace(key, item);

    const char* animation = buff->stage == kAppearStage ? kAppearAnimation
                              : buff->stage == kDisappearStage ? kDisappearAnimation
                                                              : kContinueAnimation;
    const bool loop = buff->stage != kAppearStage && buff->stage != kDisappearStage;
    if (!play(key, animation, loop))
    {
        remove(event.entity.value, buff->serial);
    }
}

void BuffSpinePresenter::reconcileEntity(Entity entity,
                                        int32_t roleId,
                                        ax::Node* frontHost,
                                        ax::Node* backHost,
                                        const std::vector<sim::BuffSpine>& buffs)
{
    for (const auto& buff : buffs)
    {
        const BuffKey key{entity.value, buff.serial};
        const auto existing = m_items.find(key);
        if (buff.stage == 0)
        {
            remove(entity.value, buff.serial);
            continue;
        }
        if (existing != m_items.end() && existing->second.buffId == buff.buffId &&
            existing->second.spineId == buff.spineId)
        {
            if (buff.stage != kDisappearStage && existing->second.stage != kDisappearStage)
                continue;
            else if (buff.stage == kDisappearStage)
            {
                if (existing->second.stage == kDisappearStage)
                    continue;
            }
        }

        sim::PresentationEvent event;
        event.entity = entity;
        event.payload = buff;
        consume(event, roleId, frontHost, backHost);
    }

    for (auto it = m_items.begin(); it != m_items.end();)
    {
        const auto current = it++;
        if (current->first.entityValue != entity.value || current->second.stage == kDisappearStage)
            continue;
        const auto desired = std::find_if(buffs.begin(), buffs.end(), [&](const sim::BuffSpine& buff) {
            return buff.serial == current->first.serial;
        });
        if (desired == buffs.end())
            erase(current);
    }
}

bool BuffSpinePresenter::play(BuffKey key, const char* animation, bool loop)
{
    const auto it = m_items.find(key);
    if (it == m_items.end() || !it->second.node || !it->second.node->findAnimation(animation))
    {
        MG_LOG_W("BuffSpinePresenter: animation '{}' is unavailable", animation);
        return false;
    }

    it->second.node->setCompleteListener([this, token = std::weak_ptr<char>(m_lifeToken), key](const MgTrackEntry&) {
        if (!token.expired())
            onComplete(key);
    });
    if (!it->second.node->setAnimation(0, animation, loop))
    {
        MG_LOG_W("BuffSpinePresenter: failed to start animation '{}'", animation);
        return false;
    }
    return true;
}

void BuffSpinePresenter::onComplete(BuffKey key)
{
    const auto it = m_items.find(key);
    if (it == m_items.end())
        return;

    if (it->second.stage == kAppearStage && it->second.continueAfterAppear)
    {
        it->second.stage = kContinueStage;
        if (!play(key, kContinueAnimation, true))
            it->second.completed = true;
    }
    else if (it->second.stage == kDisappearStage)
        it->second.completed = true;
}

void BuffSpinePresenter::erase(std::map<BuffKey, BuffItem>::iterator it)
{
    if (it->second.node)
    {
        it->second.node->setCompleteListener(nullptr);
        it->second.node->removeFromParent();
    }
    m_items.erase(it);
}

void BuffSpinePresenter::present(float renderDelta)
{
    const float delta = std::max(renderDelta, 0.0f);
    for (auto it = m_items.begin(); it != m_items.end();)
    {
        const auto current = it++;
        if (!current->second.host || !current->second.host->getParent())
        {
            erase(current);
            continue;
        }
        if (delta > 0.0f && current->second.node)
            current->second.node->update(delta);
        if (current->second.completed)
            erase(current);
    }
}

void BuffSpinePresenter::remove(uint32_t entityValue)
{
    for (auto it = m_items.begin(); it != m_items.end();)
    {
        const auto current = it++;
        if (current->first.entityValue == entityValue)
            erase(current);
    }
}

void BuffSpinePresenter::remove(uint32_t entityValue, uint64_t serial)
{
    const auto it = m_items.find(BuffKey{entityValue, serial});
    if (it != m_items.end())
        erase(it);
}

void BuffSpinePresenter::clear()
{
    m_lifeToken.reset();
    for (auto& [_, item] : m_items)
    {
        if (item.node)
        {
            item.node->setCompleteListener(nullptr);
            item.node->removeFromParent();
        }
    }
    m_items.clear();
    m_lifeToken = std::make_shared<char>(0);
}

NS_MG_END

#endif
