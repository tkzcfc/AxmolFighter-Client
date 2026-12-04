#include "RoleBubble.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/conf/battle/RoleDef.h"

#    include "rapidjson/document.h"
#    include "rapidjson/error/en.h"

#    include <algorithm>
#    include <cmath>
#    include <optional>

NS_MG_BEGIN

namespace
{
constexpr const char* kBubbleTextPath = "/UI/dialogue_text.json";
constexpr const char* kBubbleBackgroundPath = "/UI/role_skill_bubble.png";
constexpr const char* kBubbleFontPath = "fonts/font-normal.ttf";
constexpr float kBubbleZoomInSeconds = 0.1f;
constexpr float kBubbleZoomInScale = 1.3f;
constexpr float kBubbleHoldSeconds = 0.2f;
constexpr float kBubbleZoomOutSeconds = 0.2f;
constexpr float kBubbleZoomOutScale = 1.0f;
constexpr float kBubbleVisibleSeconds = 0.5f;
constexpr float kBubbleFontSize = 22.0f;
constexpr float kBubbleTextWidth = 92.0f;
constexpr float kBubbleTextHeight = 30.0f;
constexpr size_t kMaxRoleBubbles = 16;

// 将定点坐标转换为表现层像素。
float renderValue(Fixed value)
{
    return value.toFloatForRender();
}
}  // namespace

RoleBubble::RoleBubble(ax::Node& root) : m_root(root) {}

std::string RoleBubble::loadText(int32_t dialogId)
{
    static rapidjson::Document document;
    static bool loaded = false;
    if (!loaded)
    {
        loaded = true;
        document.SetObject();
        const std::string json = ax::FileUtils::getInstance()->getStringFromFile(kBubbleTextPath);
        if (json.empty())
        {
            MG_LOG_W("RoleBubble: missing text file '{}'", kBubbleTextPath);
            return {};
        }
        document.Parse<rapidjson::kParseValidateEncodingFlag>(json.data(), json.size());
        if (document.HasParseError() || !document.IsObject())
        {
            MG_LOG_W("RoleBubble: invalid text file '{}': {}", kBubbleTextPath,
                     document.HasParseError() ? rapidjson::GetParseError_En(document.GetParseError())
                                              : "expected object");
            document.SetObject();
            return {};
        }
        for (const auto& member : document.GetObject())
        {
            if (!member.value.IsString())
            {
                MG_LOG_W("RoleBubble: invalid dialogue entry in '{}'", kBubbleTextPath);
                document.SetObject();
                return {};
            }
        }
    }

    const std::string key = std::to_string(dialogId);
    const auto entry = document.FindMember(key.c_str());
    if (entry == document.MemberEnd())
        return {};
    if (entry->value.IsString() && entry->value.GetStringLength() > 0)
        return {entry->value.GetString(), entry->value.GetStringLength()};
    return {};
}

void RoleBubble::consume(const sim::PresentationEvent& event, sim::World& world)
{
    if (std::holds_alternative<sim::EntityDespawned>(event.payload))
    {
        remove(event.entity.value);
        return;
    }
    const auto* bubble = std::get_if<sim::Bubble>(&event.payload);
    if (!bubble || bubble->id <= 0)
        return;
    show(event, world, bubble->id);
}

void RoleBubble::show(const sim::PresentationEvent& event, sim::World& world, int32_t dialogId)
{
    const auto text = loadText(dialogId);
    if (text.empty())
        return;
    const auto role = sim::view::readEntityRoleInfo(world, event.entity);
    if (!role.valid)
        return;
    const auto* config = conf::Config::instance().find<conf::battle::RoleDef>(role.roleId);
    if (!config || config->dialogPos.empty())
        return;
    const size_t positionCount = config->dialogPos.size() - 1;
    if (positionCount == 0)
        return;
    const auto nextPosition = m_nextPosition.find(event.entity.value);
    const size_t startIndex = nextPosition == m_nextPosition.end() ? 0 : nextPosition->second % positionCount;
    std::optional<size_t> selectedIndex;
    for (size_t attempt = 0; attempt < positionCount; ++attempt)
    {
        const size_t candidate = (startIndex + attempt) % positionCount;
        if (config->dialogPos[candidate].size() >= 2 && !m_items.contains({event.entity.value, candidate}))
        {
            selectedIndex = candidate;
            break;
        }
    }
    if (!selectedIndex)
    {
        const auto oldestForRole = std::min_element(m_items.begin(), m_items.end(), [&](const auto& left, const auto& right) {
            const bool leftMatches = left.first.first == event.entity.value;
            const bool rightMatches = right.first.first == event.entity.value;
            if (leftMatches != rightMatches)
                return leftMatches;
            return left.second.order < right.second.order;
        });
        if (oldestForRole == m_items.end() || oldestForRole->first.first != event.entity.value)
            return;
        selectedIndex = oldestForRole->first.second;
    }
    const size_t index = *selectedIndex;
    const std::pair<uint32_t, size_t> key{event.entity.value, index};

    auto* background = ax::Sprite::create(kBubbleBackgroundPath);
    auto* label = ax::Label::createWithTTF(text, kBubbleFontPath, kBubbleFontSize);
    if (!background || !label)
    {
        MG_LOG_W("RoleBubble: failed to load bubble resources '{}' or '{}', text id {}", kBubbleBackgroundPath,
                 kBubbleFontPath, dialogId);
        return;
    }
    label->setDimensions(kBubbleTextWidth, kBubbleTextHeight);
    label->setOverflow(ax::Label::Overflow::SHRINK);
    label->setAlignment(ax::TextHAlignment::CENTER, ax::TextVAlignment::CENTER);
    background->setAnchorPoint(ax::Vec2(0.5f, 0.5f));
    background->setCascadeOpacityEnabled(true);
    label->setTextColor(ax::Color4B(30, 43, 60, 255));
    label->setAnchorPoint(ax::Vec2(0.5f, 0.5f));
    label->setCascadeOpacityEnabled(true);
    if (m_items.size() >= kMaxRoleBubbles)
        removeOldest();
    removePosition(event.entity.value, index);
    m_root.addChild(background, 100);
    m_root.addChild(label, 101);

    Item item;
    item.entity = event.entity;
    item.background = background;
    item.label = label;
    item.duration = kBubbleZoomInSeconds + kBubbleHoldSeconds + kBubbleZoomOutSeconds + kBubbleVisibleSeconds;
    item.roleId = role.roleId;
    item.positionIndex = index;
    item.order = m_nextOrder++;
    m_nextPosition[event.entity.value] = (index + 1) % positionCount;
    m_items.emplace(key, item);
}

void RoleBubble::update(const sim::World& world, float delta, const ax::Node& entityLayer)
{
    sim::view::collectVisualEntities(world, m_visuals);
    std::map<uint32_t, const sim::VisualEntityView*> views;
    for (const auto& view : m_visuals)
        if (view.kind == sim::VisualEntityKind::Role)
            views.emplace(view.entity.value, &view);

    const float safeDelta = std::max(delta, 0.0f);
    std::vector<uint32_t> removedEntities;
    for (auto it = m_items.begin(); it != m_items.end();)
    {
        const uint32_t entityValue = it->first.first;
        const auto view = views.find(entityValue);
        if (view == views.end())
        {
            it->second.background->removeFromParent();
            it->second.label->removeFromParent();
            it = m_items.erase(it);
            removedEntities.push_back(entityValue);
            continue;
        }

        auto& item = it->second;
        item.elapsed += safeDelta;
        if (item.elapsed >= item.duration)
        {
            item.background->removeFromParent();
            item.label->removeFromParent();
            it = m_items.erase(it);
            removedEntities.push_back(entityValue);
            continue;
        }

        const auto& roleView = *view->second;
        const auto* role = conf::Config::instance().find<conf::battle::RoleDef>(item.roleId);
        if (!role || item.positionIndex >= role->dialogPos.size() || role->dialogPos[item.positionIndex].size() < 2)
        {
            item.background->removeFromParent();
            item.label->removeFromParent();
            it = m_items.erase(it);
            removedEntities.push_back(entityValue);
            continue;
        }
        const float towardX = roleView.towardX < 0 ? -1.0f : 1.0f;
        const float x = renderValue(roleView.position.x) + static_cast<float>(role->dialogPos[item.positionIndex][0]) * towardX;
        const float y = renderValue(roleView.position.y + roleView.position.z) +
                        static_cast<float>(role->dialogPos[item.positionIndex][1]);
        const ax::Vec2 worldPosition = entityLayer.convertToWorldSpace(ax::Vec2(x, y));
        const ax::Vec2 overlayPosition = m_root.convertToNodeSpace(worldPosition);
        float scale = kBubbleZoomOutScale;
        if (item.elapsed < kBubbleZoomInSeconds)
            scale = kBubbleZoomOutScale +
                    (kBubbleZoomInScale - kBubbleZoomOutScale) * item.elapsed / kBubbleZoomInSeconds;
        else if (item.elapsed < kBubbleZoomInSeconds + kBubbleHoldSeconds)
            scale = kBubbleZoomInScale;
        else if (item.elapsed < kBubbleZoomInSeconds + kBubbleHoldSeconds + kBubbleZoomOutSeconds)
        {
            const float t = (item.elapsed - kBubbleZoomInSeconds - kBubbleHoldSeconds) / kBubbleZoomOutSeconds;
            scale = kBubbleZoomInScale + (kBubbleZoomOutScale - kBubbleZoomInScale) * t;
        }

        item.background->setPosition(overlayPosition);
        item.label->setPosition(overlayPosition);
        item.background->setScale(scale);
        item.label->setScale(scale);
        item.background->setOpacity(255);
        item.label->setOpacity(255);
        item.background->setLocalZOrder(-static_cast<int>(std::floor(renderValue(roleView.position.z))) + 100);
        item.label->setLocalZOrder(-static_cast<int>(std::floor(renderValue(roleView.position.z))) + 101);
        ++it;
    }
    std::sort(removedEntities.begin(), removedEntities.end());
    removedEntities.erase(std::unique(removedEntities.begin(), removedEntities.end()), removedEntities.end());
    for (const uint32_t entityValue : removedEntities)
        prunePosition(entityValue);
}

void RoleBubble::remove(uint32_t entityValue)
{
    for (auto it = m_items.begin(); it != m_items.end();)
    {
        if (it->first.first != entityValue)
        {
            ++it;
            continue;
        }
        it->second.background->removeFromParent();
        it->second.label->removeFromParent();
        it = m_items.erase(it);
    }
    m_nextPosition.erase(entityValue);
}

void RoleBubble::prunePosition(uint32_t entityValue)
{
    const auto item = std::find_if(m_items.begin(), m_items.end(), [entityValue](const auto& entry) {
        return entry.first.first == entityValue;
    });
    if (item == m_items.end())
        m_nextPosition.erase(entityValue);
}

void RoleBubble::removeOldest()
{
    if (m_items.empty())
        return;
    const auto oldest = std::min_element(m_items.begin(), m_items.end(), [](const auto& left, const auto& right) {
        return left.second.order < right.second.order;
    });
    removePosition(oldest->first.first, oldest->first.second);
}

void RoleBubble::removePosition(uint32_t entityValue, size_t index)
{
    const auto it = m_items.find({entityValue, index});
    if (it == m_items.end())
        return;
    it->second.background->removeFromParent();
    it->second.label->removeFromParent();
    m_items.erase(it);
    prunePosition(entityValue);
}

void RoleBubble::clear()
{
    for (auto& [_, item] : m_items)
    {
        item.background->removeFromParent();
        item.label->removeFromParent();
    }
    m_items.clear();
    m_nextPosition.clear();
    m_visuals.clear();
    m_nextOrder = 0;
}

NS_MG_END

#endif
