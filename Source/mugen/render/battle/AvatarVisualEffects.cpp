#include "AvatarVisualEffects.h"

#ifdef RUNTIME_IN_AXMOL
#    include <algorithm>
#    include <cmath>

NS_MG_BEGIN
namespace
{
// 每张离屏画布独享 uniform，避免不同角色的描边颜色互相覆盖。
void setMaterial(ax::Sprite& sprite, const char* fragment)
{
    auto* program = ax::ProgramManager::getInstance()->loadProgram(
        ax::positionTextureColor_vert, fragment, ax::backend::VertexLayoutType::Sprite);
    sprite.setProgramState(new ax::backend::ProgramState(program), true);
}
}  // namespace

void AvatarVisualEffects::setGhost(uint32_t entity, float duration)
{
    auto& state = m_states[entity];
    state.ghostDuration = duration;
    state.ghostInterval = 0.0f;
}

void AvatarVisualEffects::setSuperArmor(uint32_t entity, bool enabled)
{
    auto& state = m_states[entity];
    if (enabled && !state.armor)
        state.armorTime = 0.0f;
    state.armor = enabled;
    if (!enabled && state.canvas)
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
    return it != m_states.end() && (it->second.armor || it->second.ghostDuration != 0.0f);
}

void AvatarVisualEffects::capture(ax::RenderTexture& canvas, ax::Node& node, const ax::Vec2& origin)
{
    // 离屏回调和绘制命令借用画布与源子树，帧池在渲染结束后释放临时引用。
    canvas.retain();
    canvas.autorelease();
    node.retain();
    node.autorelease();
    ax::Mat4 offset;
    ax::Mat4::createTranslation(-origin.x, -origin.y, 0.0f, &offset);
    const ax::Mat4 transform = node.getNodeToParentTransform();
    const ax::Mat4 local = offset * transform.getInversed();
    canvas.beginWithClear(0.0f, 0.0f, 0.0f, 0.0f);
    node.visit(ax::Director::getInstance()->getRenderer(), local, ax::Node::FLAGS_TRANSFORM_DIRTY);
    canvas.end();
    // visit 缓存了离屏矩阵；让正常场景遍历重新计算整个子树的世界矩阵。
    node.setNodeToParentTransform(transform);
}

void AvatarVisualEffects::place(ax::RenderTexture& canvas, ax::Node& node, const ax::Vec2& origin, float scale)
{
    canvas.setPosition(node.getPosition());
    canvas.setScaleX(node.getScaleX() * scale);
    canvas.setScaleY(node.getScaleY() * scale);
    canvas.setLocalZOrder(node.getLocalZOrder() - 1);
    auto* sprite = canvas.getSprite();
    sprite->setAnchorPoint(ax::Vec2::ZERO);
    sprite->setPosition(origin);
}

void AvatarVisualEffects::present(uint32_t entity, ax::Node& node, const ax::Rect& bounds, float delta)
{
    const auto it = m_states.find(entity);
    if (it == m_states.end() || bounds.size.width < 1.0f || bounds.size.height < 1.0f)
        return;
    auto& state = it->second;
    if (state.ghostDuration != 0.0f)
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
                place(*canvas, node, bounds.origin, 1.0f);
                setMaterial(*canvas->getSprite(), "custom/avatar_ghost_fs");
                canvas->getSprite()->setBlendFunc(ax::BlendFunc::ADDITIVE);
                capture(*canvas, node, bounds.origin);
                m_trails.push_back({entity, canvas, 0.5f});
            }
        }
        if (state.ghostDuration > 0.0f)
            state.ghostDuration = std::max(0.0f, state.ghostDuration - delta);
    }
    if (!state.armor)
        return;
    state.armorTime += delta;
    const ax::Size size(std::ceil(bounds.size.width * 1.5f) + 4.0f,
                        std::ceil(bounds.size.height * 1.2f) + 4.0f);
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
    }
    auto& canvas = *state.canvas;
    canvas.setVisible(true);
    const ax::Vec2 origin(bounds.getMidX() - state.canvasSize.width * 0.5f,
                          bounds.getMidY() - state.canvasSize.height * 0.5f);
    const float scale = 1.2f - 0.2f * std::min(state.armorTime / 0.09f, 1.0f);
    place(canvas, node, origin, scale);
    auto* material = canvas.getSprite()->getProgramState();
    const ax::Vec2 texel(1.0f / canvas.getSprite()->getTexture()->getPixelsWide(),
                         1.0f / canvas.getSprite()->getTexture()->getPixelsHigh());
    const bool gold = state.armorTime >= 0.09f &&
                      static_cast<int>((state.armorTime - 0.09f) / 0.3f) % 2 == 0;
    const ax::Vec3 color = gold ? ax::Vec3(248.0f / 255.0f, 248.0f / 255.0f, 48.0f / 255.0f)
                                : ax::Vec3(216.0f / 255.0f, 56.0f / 255.0f, 64.0f / 255.0f);
    material->setUniform(material->getUniformLocation("u_texel"), &texel, sizeof(texel));
    material->setUniform(material->getUniformLocation("u_border"), &color, sizeof(color));
    material->updateBatchId();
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
    for (auto& [_, state] : m_states)
        if (state.canvas)
            state.canvas->removeFromParent();
    m_states.clear();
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
