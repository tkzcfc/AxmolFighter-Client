#include "TownNpcPresenter.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/avatar/data/AvatarAssetCache.h"
#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/render/battle/AvatarPresenter.h"
#    include "mugen/render/spine/MgSkeletonAnimation.h"
#    include "mugen/sim/view/WorldView.h"

#    include "rapidjson/document.h"

#    include <charconv>
#    include <cmath>
#    include <limits>

NS_MG_BEGIN

namespace
{
constexpr size_t kMaxDisplays = 64;
constexpr float kSpeechSeconds = 3.0f;
constexpr float kSpeechWidth = 160.0f;
constexpr const char* kFont = "fonts/font-normal.ttf";
constexpr const char* kTextPath = "/UI/npc_text.json";
// 此作者类型通过接触进入功能，不响应点击。
constexpr int32_t kContactOnlyNpcType = 2;

// 骨架与编译框共享正式资源目录结构；不读取原始 .box 或建立查询缓存。
std::string colliderDirectory(const std::string& skeleton)
{
    constexpr std::string_view prefix = "/mugen/spine/";
    if (!skeleton.starts_with(prefix))
        return {};
    const auto dot = skeleton.find_last_of('.');
    const auto slash = skeleton.find_last_of('/');
    if (dot == std::string::npos || dot <= slash)
        return {};
    return "/mugen/box/" + skeleton.substr(prefix.size(), dot - prefix.size()) + "/";
}

// 编译 DamageBox 的 X/Z 面是保留下来的碰撞多边形；深度 Y 单独由作者半径门槛处理。
bool projectDamage(const std::vector<const DamageBox*>& damage, const ax::Vec2& origin, float scale, int32_t towardX,
                   std::vector<ax::Rect>& polygons)
{
    for (const auto* box : damage)
    {
        if (box->size.x < 0 || box->size.z < 0)
            return false;
        if (box->size.x == 0 || box->size.z == 0)
            continue;
        const float left = static_cast<float>(box->pos.x) * scale * towardX;
        const float right = (static_cast<float>(box->pos.x) + static_cast<float>(box->size.x)) * scale * towardX;
        const float bottom = static_cast<float>(box->pos.z) * scale;
        const ax::Rect polygon(origin.x + std::min(left, right), origin.y + bottom, std::abs(right - left),
                               static_cast<float>(box->size.z) * scale);
        if (!std::isfinite(polygon.origin.x) || !std::isfinite(polygon.origin.y) ||
            !std::isfinite(polygon.getMaxX()) || !std::isfinite(polygon.getMaxY()))
            return false;
        polygons.push_back(polygon);
    }
    return true;
}

// 内层骨架边界位于外层节点局部空间，触点通过当前完整祖先变换逆投影。
bool containsWorldPoint(const MgSkeletonAnimation& skeleton, const ax::Vec2& worldPoint)
{
    for (const ax::Node* node = &skeleton; node; node = node->getParent())
        if (!node->isVisible())
            return false;
    if (skeleton.getDisplayedOpacity() == 0)
        return false;

    const ax::Rect bounds = skeleton.getBoundingBox();
    if (!std::isfinite(bounds.origin.x) || !std::isfinite(bounds.origin.y) ||
        !std::isfinite(bounds.size.width) || !std::isfinite(bounds.size.height) ||
        bounds.size.width <= 0.0f || bounds.size.height <= 0.0f ||
        !std::isfinite(bounds.getMaxX()) || !std::isfinite(bounds.getMaxY()))
        return false;

    ax::Mat4 inverse = skeleton.getNodeToWorldTransform();
    for (float value : inverse.m)
        if (!std::isfinite(value))
            return false;
    if (!inverse.inverse())
        return false;
    ax::Vec3 local(worldPoint.x, worldPoint.y, 0.0f);
    inverse.transformPoint(&local);
    return std::isfinite(local.x) && std::isfinite(local.y) && bounds.containsPoint({local.x, local.y});
}

// 只比较实际显示层和深度；同深度由作者槽位稳定决胜，不使用配置 id 或指针排序。
bool drawnInFront(const ax::Node& candidate, int32_t candidateSlot, const ax::Node& selected, int32_t selectedSlot)
{
    const int candidateTier = candidate.getParent()->getLocalZOrder();
    const int selectedTier = selected.getParent()->getLocalZOrder();
    if (candidateTier != selectedTier)
        return candidateTier > selectedTier;
    if (candidate.getLocalZOrder() != selected.getLocalZOrder())
        return candidate.getLocalZOrder() > selected.getLocalZOrder();
    return candidateSlot < selectedSlot;
}

// 缺省尾部分量是零，第三个聊天分量由调用方单独解释为方向。
float axis(const std::vector<int32_t>& values, size_t index)
{
    return index < values.size() ? static_cast<float>(values[index]) : 0.0f;
}

// 正整数键与字符串值组成一个文本键空间；不接受部分解析的 id。
bool readTextMap(const rapidjson::Value& object, std::map<int32_t, std::string>& output)
{
    if (!object.IsObject())
        return false;
    for (const auto& member : object.GetObject())
    {
        int32_t id = 0;
        const char* first = member.name.GetString();
        const char* last = first + member.name.GetStringLength();
        const auto result = std::from_chars(first, last, id);
        if (result.ec != std::errc{} || result.ptr != last || id <= 0 || !member.value.IsString() || output.contains(id))
            return false;
        output.emplace(id, std::string(member.value.GetString(), member.value.GetStringLength()));
    }
    return true;
}

// 片段开头的三通道颜色可带一个字体字段；正文中的普通花括号保持原样。
size_t colorTagEnd(std::string_view text, size_t start)
{
    const size_t end = text.find('}', start + 1);
    if (end == std::string_view::npos)
        return start;
    const char* current = text.data() + start + 1;
    const char* last = text.data() + end;
    for (int channel = 0; channel < 3; ++channel)
    {
        int value = 0;
        const auto result = std::from_chars(current, last, value);
        if (result.ec != std::errc{} || value < 0 || value > 255)
            return start;
        current = result.ptr;
        if (channel < 2)
        {
            if (current == last || *current != ',')
                return start;
            ++current;
        }
    }
    if (current != last && (*current != ',' || current + 1 == last))
        return start;
    return end + 1;
}
}  // namespace

TownNpcPresenter::~TownNpcPresenter()
{
    clear();
}

std::string TownNpcPresenter::normalizeSpeechText(std::string_view text)
{
    std::string normalized;
    bool fragmentStart = true;
    for (size_t index = 0; index < text.size();)
    {
        if (text[index] == '@')
        {
            ++index;
            fragmentStart = true;
            continue;
        }
        if (fragmentStart && text[index] == '{')
        {
            const size_t end = colorTagEnd(text, index);
            if (end != index)
            {
                index = end;
                fragmentStart = false;
                continue;
            }
        }
        fragmentStart = false;
        normalized.push_back(text[index] == '$' ? '\n' : text[index]);
        ++index;
    }
    return normalized;
}

void TownNpcPresenter::loadText()
{
    const std::string json = ax::FileUtils::getInstance()->getStringFromFile(kTextPath);
    if (json.empty())
    {
        MG_LOG_W("TownNpcPresenter: missing text file '{}'", kTextPath);
        return;
    }
    rapidjson::Document document;
    document.Parse<rapidjson::kParseValidateEncodingFlag>(json.data(), json.size());
    if (document.HasParseError() || !document.IsObject() || !document.HasMember("names") ||
        !document.HasMember("speech") || !readTextMap(document["names"], m_names) ||
        !readTextMap(document["speech"], m_speech))
    {
        MG_LOG_W("TownNpcPresenter: invalid text file '{}'", kTextPath);
        m_names.clear();
        m_speech.clear();
    }
}

bool TownNpcPresenter::setup(int32_t townId, const conf::Config& config, AvatarPresenter& parents)
{
    const auto* town = config.find<conf::TownConfig>(townId);
    if (!town)
    {
        clear();
        MG_LOG_E("TownNpcPresenter: town {} not found", townId);
        return false;
    }
    return setup(*town, config, parents);
}

bool TownNpcPresenter::setup(const conf::TownConfig& town, const conf::Config& config, AvatarPresenter& parents)
{
    clear();
    const size_t count = town.npcIds.size();
    if (count > kMaxDisplays || town.npcSlots.size() != count || town.npcPosX.size() != count ||
        town.npcPosZ.size() != count)
    {
        MG_LOG_E("TownNpcPresenter: invalid NPC placement vectors for town {}", town.id);
        return false;
    }
    std::set<int32_t> slots;
    for (size_t index = 0; index < count; ++index)
    {
        if (town.npcIds[index] <= 0)
            continue;
        if (town.npcSlots[index] <= 0 || !slots.insert(town.npcSlots[index]).second ||
            !config.find<conf::NpcConfig>(town.npcIds[index]))
        {
            MG_LOG_E("TownNpcPresenter: invalid NPC slot {} in town {}", town.npcSlots[index], town.id);
            return false;
        }
    }
    loadText();
    m_occurrence = std::make_shared<const uint8_t>(0);
    for (size_t index = 0; index < count; ++index)
    {
        if (town.npcIds[index] <= 0)
            continue;
        if (!createDisplay(config.get<conf::NpcConfig>(town.npcIds[index]), town.npcSlots[index],
                           town.npcPosX[index], town.npcPosZ[index], parents))
        {
            clear();
            return false;
        }
    }
    return true;
}

bool TownNpcPresenter::createDisplay(const conf::NpcConfig& npc, int32_t slot, int32_t x, int32_t z,
                                     AvatarPresenter& parents)
{
    auto& display = *m_displays.emplace_back(std::make_unique<Display>());
    display.target = {{m_occurrence, slot}, npc.id, x, z, npc.npcType, npc.radius};
    display.config = npc;
    if (npc.resSpineId <= 0 || npc.actionName.empty() || npc.actionName == "0")
    {
        MG_LOG_E("TownNpcPresenter: invalid visual configuration for NPC {}", npc.id);
        return false;
    }
    display.body = MgSkeletonAnimation::createFromCache(npc.resSpineId);
    if (!display.body)
    {
        MG_LOG_E("TownNpcPresenter: failed to load NPC {} spine {}", npc.id, npc.resSpineId);
        return false;
    }
    const auto& spine = conf::Config::instance().get<conf::ResSpineConfig>(npc.resSpineId);
    display.colliderDirectory = colliderDirectory(spine.fileName);
    display.colliderScale = spine.scale.toFloatForRender();
    auto& bodyLayer = parents.sharedTierLayer(npc.tier);
    bodyLayer.addChild(display.body);
    display.body->setName(fmt::format("town_npc_{}", slot));
    display.body->setAutoUpdate(false);
    display.body->setTimeScale(1.0f);
    const float depth = static_cast<float>(z) + axis(npc.spineRelativePosition, 2);
    const ax::Vec2 position{static_cast<float>(x) + axis(npc.spineRelativePosition, 0),
                            depth + axis(npc.spineRelativePosition, 1)};
    const int order = -static_cast<int>(std::floor(depth));
    display.body->setPosition(position);
    display.body->setLocalZOrder(order);
    if (npc.resSpineIdExt > 0)
    {
        display.extra = MgSkeletonAnimation::createFromCache(npc.resSpineIdExt);
        if (!display.extra)
        {
            MG_LOG_E("TownNpcPresenter: failed to load NPC {} extra spine {}", npc.id, npc.resSpineIdExt);
            return false;
        }
        parents.sharedTierLayer(npc.tierExt).addChild(display.extra, order);
        display.extra->setName(fmt::format("town_npc_extra_{}", slot));
        display.extra->setPosition(position);
        display.extra->setAutoUpdate(false);
        display.extra->setTimeScale(1.0f);
    }
    if (npc.shadow > 0)
    {
        display.shadow = MgSkeletonAnimation::createFromCache(2203);
        if (!display.shadow)
            return false;
        parents.ordinaryShadowLayer().addChild(display.shadow, order);
        display.shadow->setName(fmt::format("town_npc_shadow_{}", slot));
        display.shadow->setAutoUpdate(false);
        display.shadow->setTimeScale(1.0f);
        display.shadow->setScale(static_cast<float>(npc.shadow));
        display.shadow->setPosition(position.x, depth);
        if (!display.shadow->setAnimation(0, "npc", true))
            return false;
        display.shadow->update(0.0f);
    }
    display.title = ax::Node::create();
    display.title->setName(fmt::format("town_npc_title_{}", slot));
    display.title->setPosition(position + ax::Vec2(axis(npc.vertexPos, 0), axis(npc.vertexPos, 1)));
    bodyLayer.addChild(display.title, order);
    const auto name = m_names.find(npc.id);
    if (npc.nameId > 0 && name != m_names.end() && !name->second.empty() && name->second != "0")
    {
        display.name = ax::Label::createWithTTF(name->second, kFont, 18.0f);
        if (!display.name)
            return false;
        display.name->setName("name");
        display.name->enableOutline(ax::Color4B::BLACK, 1);
        display.title->addChild(display.name);
    }
    if (!npc.sayText.empty() && npc.sayText.front() > 0)
    {
        for (int32_t id : npc.sayText)
        {
            const auto line = m_speech.find(id);
            if (id <= 0 || line == m_speech.end() || line->second.empty() || line->second == "0")
                continue;
            std::string text = normalizeSpeechText(line->second);
            if (!text.empty())
                display.lines.push_back(std::move(text));
        }
    }
    if (!display.lines.empty())
    {
        display.speech = ax::Label::createWithTTF("", kFont, 16.0f);
        if (!display.speech)
            return false;
        display.speech->setName("speech");
        display.speech->setDimensions(kSpeechWidth, 0.0f);
        display.speech->setLineHeight(18.0f);
        display.speech->setLineSpacing(3.0f);
        display.speech->setAlignment(ax::TextHAlignment::LEFT);
        display.speech->enableOutline(ax::Color4B::BLACK, 1);
        const bool right = npc.vertexPosChat.size() >= 3 && npc.vertexPosChat[2] == 1;
        display.speech->setAnchorPoint(ax::Vec2(right ? 0.0f : 1.0f, 0.0f));
        const float offsetX = 16.0f + axis(npc.vertexPosChat, 0);
        display.speech->setPosition(right ? offsetX : -offsetX, 12.0f + axis(npc.vertexPosChat, 1));
        display.speech->setVisible(false);
        display.title->addChild(display.speech);
    }
    if (!play(display, "stand", true) || !display.body->findAnimation(npc.actionName) ||
        (display.extra && !display.extra->findAnimation(npc.actionName)))
    {
        MG_LOG_E("TownNpcPresenter: missing authored animation for NPC {}", npc.id);
        return false;
    }
    return true;
}

bool TownNpcPresenter::play(Display& display, const std::string& animation, bool loop)
{
    const auto authored = display.body->findAnimation(animation);
    if (!authored)
        return false;
    display.animationDuration = authored.duration();
    display.animationRemaining = display.animationDuration;
    display.poseTimeSeconds = 0.0f;
    display.body->resetToSetupPose();
    if (!display.body->setAnimation(0, animation, loop))
        return false;
    // 作者时钟拥有轨道寿命；原生完成检查不再对零时长取余或相除，求姿态仍使用原始动画时长。
    display.body->keepCurrentTrackAlive();
    display.body->update(0.0f);
    if (display.extra)
    {
        if (!display.extra->setAnimation(0, animation, loop))
            return false;
        display.extra->keepCurrentTrackAlive();
        display.extra->update(0.0f);
    }
    return true;
}

void TownNpcPresenter::showSpeech(Display& display)
{
    if (!display.speech)
        return;
    display.speech->setString(display.lines[display.nextLine]);
    display.nextLine = (display.nextLine + 1) % display.lines.size();
    display.speechRemaining = kSpeechSeconds;
    display.speech->setVisible(true);
}

void TownNpcPresenter::present(float renderDelta)
{
    const float delta = std::max(renderDelta, 0.0f);
    for (auto& owned : m_displays)
    {
        auto& display = *owned;
        if (display.speechRemaining > 0.0f)
        {
            display.speechRemaining = std::max(display.speechRemaining - delta, 0.0f);
            display.speech->setVisible(display.speechRemaining > 0.0f);
        }
        display.body->update(delta);
        display.poseTimeSeconds += delta;
        if (display.extra)
            display.extra->update(delta);
        if (display.shadow)
            display.shadow->update(delta);
        // 原生循环回调只检测余数回绕，整圈更新和零时长动画都可能漏报。
        // 完成时钟每个有效更新至多处理一次；静态动画每次更新完成一次，不编造最短时长。
        if (delta == 0.0f)
            continue;
        display.animationRemaining -= delta;
        if (display.animationRemaining > 0.0f)
            continue;
        if (display.special)
        {
            display.special = false;
            display.standCompletions = 0;
            play(display, "stand", true);
        }
        else
        {
            display.animationRemaining = std::max(display.animationRemaining + display.animationDuration, 0.0f);
            ++display.standCompletions;
            if (display.standCompletions >= display.config.actionTimes)
            {
                display.special = true;
                play(display, display.config.actionName, false);
                showSpeech(display);
            }
        }
    }
}

void TownNpcPresenter::clear()
{
    m_occurrence.reset();
    for (auto& display : m_displays)
    {
        for (auto* skeleton : {display->body, display->extra, display->shadow})
            if (skeleton)
            {
                skeleton->setAutoUpdate(false);
                skeleton->setCompleteListener(nullptr);
                skeleton->clearTracks();
                skeleton->removeFromParent();
            }
        if (display->title)
            display->title->removeFromParent();
    }
    m_displays.clear();
    m_names.clear();
    m_speech.clear();
}

std::optional<TownNpcTarget> TownNpcPresenter::pick(const ax::Vec2& worldPoint) const
{
    if (!std::isfinite(worldPoint.x) || !std::isfinite(worldPoint.y))
        return std::nullopt;
    const Display* selected = nullptr;
    const ax::Node* selectedVisual = nullptr;
    for (const auto& display : m_displays)
    {
        if (display->config.npcType == kContactOnlyNpcType)
            continue;
        const auto& body = *display->body;
        if (!containsWorldPoint(body, worldPoint))
            continue;
        if (!selected || drawnInFront(body, display->target.handle.placementSlot, *selectedVisual,
                                      selected->target.handle.placementSlot))
        {
            selected = display.get();
            selectedVisual = &body;
        }
    }
    return selected ? std::optional<TownNpcTarget>(selected->target) : std::nullopt;
}

std::optional<TownNpcTarget> TownNpcPresenter::query(const TownNpcHandle& handle) const
{
    const auto occurrence = handle.occurrence.lock();
    if (!occurrence || occurrence != m_occurrence || handle.placementSlot <= 0)
        return std::nullopt;
    for (const auto& display : m_displays)
        if (display->target.handle.placementSlot == handle.placementSlot)
            return display->target;
    return std::nullopt;
}

std::vector<TownNpcTarget> TownNpcPresenter::targets() const
{
    std::vector<TownNpcTarget> result;
    result.reserve(m_displays.size());
    for (const auto& display : m_displays)
        result.push_back(display->target);
    std::sort(result.begin(), result.end(), [](const auto& first, const auto& second) {
        return first.handle.placementSlot < second.handle.placementSlot;
    });
    return result;
}

std::optional<TownNpcContact> TownNpcPresenter::queryContact(const TownNpcHandle& handle,
                                                          const sim::VisualEntityView& hero) const
{
    const auto target = query(handle);
    if (!target || hero.kind != sim::VisualEntityKind::Role || hero.entity.value == 0 ||
        (hero.towardX != -1 && hero.towardX != 1) || hero.timeMs < Fixed{} || target->radius < 0)
        return std::nullopt;
    const auto* role = conf::Config::instance().find<conf::battle::RoleDef>(hero.configId);
    if (!role || role->radius < 0)
        return std::nullopt;
    const auto* spine = conf::Config::instance().find<conf::ResSpineConfig>(role->resSpineId);
    if (!spine || spine->scale <= Fixed{})
        return std::nullopt;
    const auto& assets = *AvatarAssetCache::getInstance();
    const auto* motions = assets.getMotionMap(hero.motionFile);
    const auto* motion = motions ? motions->findMotion(hero.motionName) : nullptr;
    if (!motion || hero.timeMs > Fixed::fromInt(motion->durationMs()))
        return std::nullopt;
    // query 已确认槽位存在，之后只读取该批次的作者姿态镜像。
    const auto found = std::find_if(m_displays.begin(), m_displays.end(), [&](const auto& display) {
        return display->target.handle.placementSlot == handle.placementSlot;
    });
    const auto& display = **found;
    if (display.colliderDirectory.empty() || display.colliderScale <= 0.0f ||
        !std::isfinite(display.poseTimeSeconds) || display.poseTimeSeconds < 0.0f)
        return std::nullopt;
    const std::string animation = display.special ? display.config.actionName : "stand";
    const auto* timeline = assets.getCombatTimeline(display.colliderDirectory + animation + ".box");
    if (!timeline)
        return std::nullopt;
    const float duration = display.animationDuration;
    const float seconds = duration > 0.0f
        ? (display.special ? std::min(display.poseTimeSeconds, duration) : std::fmod(display.poseTimeSeconds, duration))
        : 0.0f;
    const double timeMs = static_cast<double>(seconds) * 1000.0;
    if (!std::isfinite(timeMs) || timeMs > std::numeric_limits<int32_t>::max())
        return std::nullopt;
    std::vector<const DamageBox*> attack;
    std::vector<const DamageBox*> heroDamage;
    std::vector<const DamageBox*> npcDamage;
    motion->boxesAt(static_cast<int32_t>(hero.timeMs.toInt()), attack, heroDamage);
    attack.clear();
    timeline->boxesAt(static_cast<int32_t>(timeMs), attack, npcDamage);

    const ax::Vec2 heroOrigin{
        hero.position.x.toFloatForRender() + hero.towardX * axis(role->spineRelativePosition, 0),
        hero.position.y.toFloatForRender() + hero.position.z.toFloatForRender() + axis(role->spineRelativePosition, 1) +
            (hero.vectorZ < Fixed{} ? -1.0f : 1.0f) * axis(role->spineRelativePosition, 2)};
    const ax::Vec2 npcOrigin{
        static_cast<float>(target->groundX) + axis(display.config.spineRelativePosition, 0),
        static_cast<float>(target->groundZ) + axis(display.config.spineRelativePosition, 1) +
            axis(display.config.spineRelativePosition, 2)};
    std::vector<ax::Rect> heroPolygons;
    std::vector<ax::Rect> npcPolygons;
    if (!projectDamage(heroDamage, heroOrigin, spine->scale.toFloatForRender(), hero.towardX, heroPolygons) ||
        !projectDamage(npcDamage, npcOrigin, display.colliderScale, 1, npcPolygons))
        return std::nullopt;

    TownNpcContact result;
    result.target = *target;
    const Fixed depth = Fixed::fromInt(target->groundZ);
    const Fixed radius = Fixed::fromInt(static_cast<int64_t>(role->radius) + target->radius);
    result.depthOverlap = hero.position.z > depth - radius && hero.position.z < depth + radius;
    for (const auto& heroPolygon : heroPolygons)
        for (const auto& npcPolygon : npcPolygons)
            if (heroPolygon.intersectsRect(npcPolygon))
                result.polygonOverlap = true;
    result.touching = result.depthOverlap && result.polygonOverlap;
    return result;
}

bool TownNpcPresenter::setPressed(std::optional<TownNpcHandle> handle)
{
    const auto target = handle ? query(*handle) : std::nullopt;
    const bool valid = target && target->npcType != kContactOnlyNpcType;
    for (const auto& display : m_displays)
        display->body->setIntensity(valid && display->target.handle == target->handle ? 1.2f : 1.0f);
    return !handle || valid;
}

NS_MG_END

#endif
