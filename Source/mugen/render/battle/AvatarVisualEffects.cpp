#include "AvatarVisualEffects.h"

#ifdef RUNTIME_IN_AXMOL
#    include "mugen/avatar/render/Avatar.h"

#    include <algorithm>
#    include <cmath>

NS_MG_BEGIN
namespace
{
// 每张离屏画布独享 uniform，残影和描边颜色不会互相覆盖。
void setMaterial(ax::Sprite& sprite, const char* fragment)
{
    auto* program = ax::ProgramManager::getInstance()->loadProgram(
        ax::positionTextureColor_vert, fragment, ax::backend::VertexLayoutType::Sprite);
    sprite.setProgramState(new ax::backend::ProgramState(program), true);
}
}  // namespace

void AvatarVisualEffects::takeGhostPhaseFrom(uint32_t entity, const AvatarVisualEffects& source)
{
    const auto it = source.m_states.find(entity);
    if (it == source.m_states.end() || !it->second.ghostActive)
        return;
    auto& state = m_states[entity];
    state.ghostInterval = it->second.ghostInterval;
    state.ghostPhasePending = true;
}

void AvatarVisualEffects::setGhostActive(uint32_t entity, bool active)
{
    auto& state = m_states[entity];
    if (state.ghostPhasePending && !active)
        state.ghostInterval = 0.0f;
    state.ghostPhasePending = false;
    state.ghostActive = active;
}

void AvatarVisualEffects::setGhostColor(uint32_t entity, const ax::Color3B& color)
{
    m_states[entity].ghostColor = color;
}

void AvatarVisualEffects::setProtectionOutline(uint32_t entity, const sim::ProtectionOutlineView& outline)
{
    auto& state = m_states[entity];
    const bool overlapping = std::any_of(outline.sourceSerials.begin(), outline.sourceSerials.end(),
        [&](uint32_t serial) {
            return std::find(state.outline.sourceSerials.begin(), state.outline.sourceSerials.end(), serial) !=
                   state.outline.sourceSerials.end();
        });
    const bool replaced = outline.serial == state.outline.serial && outline.buffId != state.outline.buffId;
    if (outline.kind != state.outline.kind || !overlapping || replaced)
    {
        state.outlineTime = 0.0f;
        state.blinkTime = 0.0f;
        state.blinkAlternation = false;
        state.borderGold = false;
    }
    // 同一连续画布不会因移除第一个重叠来源重新放大。
    const bool continuing = overlapping && outline.kind == state.outline.kind && !replaced;
    const bool openingZoom = state.outline.openingZoom;
    state.outline = outline;
    if (continuing)
        state.outline.openingZoom = openingZoom;
    if (outline.kind == sim::ProtectionOutlineKind::None && state.canvas)
        state.canvas->setVisible(false);
}

void AvatarVisualEffects::update(float delta)
{
    for (auto it = m_trails.begin(); it != m_trails.end();)
    {
        it->remaining -= delta;
        if (it->remaining <= 0.0f)
        {
            it->canvas->removeFromParent();
            it = m_trails.erase(it);
        }
        else
        {
            it->canvas->getSprite()->setOpacity(static_cast<uint8_t>(255.0f * it->remaining / 0.5f));
            ++it;
        }
    }
}

bool AvatarVisualEffects::active(uint32_t entity) const
{
    const auto it = m_states.find(entity);
    return it != m_states.end() &&
           (it->second.outline.kind != sim::ProtectionOutlineKind::None || it->second.ghostActive);
}

void AvatarVisualEffects::capture(ax::RenderTexture& canvas, ax::Node& node, const ax::Vec2& origin)
{
    // 离屏回调和绘制命令借用画布与源子树，帧池在渲染结束后释放临时引用。
    canvas.retain();
    canvas.autorelease();
    node.retain();
    node.autorelease();
    ax::Mat4 offset;
    ax::Mat4::createTranslation(origin.x, origin.y, 0.0f, &offset);
    const ax::Mat4 transform = node.getNodeToParentTransform();
    canvas.beginWithClear(0.0f, 0.0f, 0.0f, 0.0f);
    auto* renderer = ax::Director::getInstance()->getRenderer();
    if (auto* avatar = dynamic_cast<Avatar*>(&node))
        avatar->visitBodyForCapture(*renderer, offset);
    else
    {
        // 直接 Spine 的资源缩放已写入骨架数据，外层镜像仅在显示画布应用。
        const ax::Mat4 local = offset * transform.getInversed();
        node.visit(renderer, local, ax::Node::FLAGS_TRANSFORM_DIRTY);
    }
    canvas.end();
    // visit 缓存了离屏矩阵；让正常场景遍历重新计算整个子树的世界矩阵。
    node.setNodeToParentTransform(transform);
}

void AvatarVisualEffects::place(ax::RenderTexture& canvas, ax::Node& node, const ax::Vec2& origin, float scale)
{
    canvas.setPosition(node.getPosition() - ax::Vec2(0.0f, origin.y * node.getScaleY()));
    canvas.setScaleX(node.getScaleX());
    canvas.setScaleY(node.getScaleY());
    canvas.setLocalZOrder(node.getLocalZOrder() - 1);
    auto* sprite = canvas.getSprite();
    sprite->setAnchorPoint(ax::Vec2(0.5f, 0.0f));
    sprite->setPosition(ax::Vec2::ZERO);
    sprite->setScale(scale);
}

void AvatarVisualEffects::present(uint32_t entity, ax::Node& node, const ax::Rect& bounds,
                                   const GhostPlacement& ghostPlacement, bool ghostSamplingPaused, float delta)
{
    const auto it = m_states.find(entity);
    if (it == m_states.end() || bounds.size.width < 1.0f || bounds.size.height < 1.0f)
        return;
    auto& state = it->second;
    if (state.ghostActive && !ghostSamplingPaused)
    {
        state.ghostInterval -= delta;
        if (state.ghostInterval <= 0.0f)
        {
            state.ghostInterval = 0.12f;
            auto* canvas = ax::RenderTexture::create(static_cast<int>(std::ceil(bounds.size.width)),
                                                     static_cast<int>(std::ceil(bounds.size.height)));
            if (canvas)
            {
                node.getParent()->addChild(canvas);
                canvas->setLocalZOrder(-static_cast<int>(std::floor(ghostPlacement.depth)) - 1);
                auto* sprite = canvas->getSprite();
                sprite->setAnchorPoint(ax::Vec2(0.5f, 0.0f));
                sprite->setPosition(ghostPlacement.position);
                sprite->setScaleX(ghostPlacement.towardX);
                setMaterial(*canvas->getSprite(), "custom/avatar_ghost_fs");
                auto* material = canvas->getSprite()->getProgramState();
                const ax::Vec3 color(state.ghostColor.r / 255.0f, state.ghostColor.g / 255.0f,
                                     state.ghostColor.b / 255.0f);
                // 发射后只改变透明度，不再改写这张画布的颜色 uniform。
                material->setUniform(material->getUniformLocation("u_ghostColor"), &color, sizeof(color));
                material->updateBatchId();
                canvas->getSprite()->setBlendFunc(ax::BlendFunc::ADDITIVE);
                capture(*canvas, node, ax::Vec2(bounds.size.width * 0.5f, 0.0f));
                m_trails.push_back({entity, canvas, 0.5f});
            }
        }
    }
    if (state.outline.kind == sim::ProtectionOutlineKind::None)
        return;
    const float openingDuration = state.outline.openingZoom ? 0.09f : 0.0f;
    const float previousTime = state.outlineTime;
    state.outlineTime += std::max(0.0f, delta);
    // 开场缩放由独立动作时钟推进；冻结只停止 draw 所属的闪烁与身体重采样。
    if (!ghostSamplingPaused)
        state.blinkTime += std::max(0.0f, state.outlineTime - openingDuration) -
                           std::max(0.0f, previousTime - openingDuration);
    if (state.blinkTime > 0.3f)
    {
        // 保留首个阈值仍为红色及负超调余量；交替相位不从动作时间推导。
        state.blinkTime = 0.3f - state.blinkTime;
        state.blinkAlternation = !state.blinkAlternation;
        state.borderGold = !state.blinkAlternation;
    }
    const ax::Size size(std::ceil(bounds.size.width * 1.5f), std::ceil(bounds.size.height * 1.2f));
    bool created = false;
    if (!state.canvas || size.width > state.canvasSize.width || size.height > state.canvasSize.height)
    {
        if (state.canvas)
            state.canvas->removeFromParent();
        state.canvasSize.width = std::max(size.width, state.canvasSize.width);
        state.canvasSize.height = std::max(size.height, state.canvasSize.height);
        state.canvas = ax::RenderTexture::create(static_cast<int>(state.canvasSize.width),
                                                  static_cast<int>(state.canvasSize.height));
        if (!state.canvas)
            return;
        node.getParent()->addChild(state.canvas);
        setMaterial(*state.canvas->getSprite(), "custom/avatar_armor_fs");
        created = true;
    }
    auto& canvas = *state.canvas;
    canvas.setVisible(true);
    const ax::Vec2 origin(state.canvasSize.width * 0.5f, state.canvasSize.height * 0.1f);
    const float scale = state.outline.openingZoom
                            ? 1.2f - 0.2f * std::min(state.outlineTime / 0.09f, 1.0f) : 1.0f;
    place(canvas, node, origin, scale);
    auto* material = canvas.getSprite()->getProgramState();
    const ax::Vec2 texel(1.0f / canvas.getSprite()->getTexture()->getPixelsWide(),
                         1.0f / canvas.getSprite()->getTexture()->getPixelsHigh());
    const bool white = state.outline.kind == sim::ProtectionOutlineKind::WhiteFrame;
    const ax::Vec3 fill = white ? ax::Vec3(1.0f, 1.0f, 1.0f)
                               : ax::Vec3(216.0f / 255.0f, 56.0f / 255.0f, 64.0f / 255.0f);
    const ax::Vec3 color = !white && state.borderGold
                              ? ax::Vec3(248.0f / 255.0f, 248.0f / 255.0f, 48.0f / 255.0f) : fill;
    material->setUniform(material->getUniformLocation("u_texel"), &texel, sizeof(texel));
    material->setUniform(material->getUniformLocation("u_border"), &color, sizeof(color));
    material->setUniform(material->getUniformLocation("u_fill"), &fill, sizeof(fill));
    material->updateBatchId();
    // 重建时仍采样一次以恢复当前轮廓；之后冻结保留最后一张身体画布。
    if (created || !ghostSamplingPaused)
        capture(canvas, node, origin);
}

void AvatarVisualEffects::erase(uint32_t entity)
{
    const auto it = m_states.find(entity);
    if (it == m_states.end())
        return;
    if (it->second.canvas)
        it->second.canvas->removeFromParent();
    m_states.erase(it);
}

void AvatarVisualEffects::clear()
{
    releaseMapNodes(false);
}

void AvatarVisualEffects::releaseMapNodes(bool preserveContinuousIntent)
{
    for (auto it = m_states.begin(); it != m_states.end();)
    {
        auto& state = it->second;
        if (state.canvas)
            state.canvas->removeFromParent();
        if (!preserveContinuousIntent)
            it = m_states.erase(it);
        else
        {
            // 地图只释放画布；未采样期间的相位与颜色仍属于同一实体身份。
            state.canvas = nullptr;
            state.canvasSize = {};
            ++it;
        }
    }
    for (const auto& trail : m_trails)
        trail.canvas->removeFromParent();
    m_trails.clear();
}

void AvatarVisualEffects::suppress(uint32_t entity)
{
    erase(entity);
    for (auto it = m_trails.begin(); it != m_trails.end();)
    {
        if (it->entity != entity)
        {
            ++it;
            continue;
        }
        it->canvas->removeFromParent();
        it = m_trails.erase(it);
    }
}

NS_MG_END
#endif
