#include "HitFlashMaterial.h"

#ifdef RUNTIME_IN_AXMOL

NS_MG_BEGIN

HitFlashMaterial::~HitFlashMaterial()
{
    reset();
}

void HitFlashMaterial::apply(MgSkeletonAnimation& body, float intensity)
{
    restore();
    auto& inner = *body.getChildren().front();
    auto* original = inner.getProgramState();
    if (m_body != &body || m_original != original)
        reset();

    if (!m_flash)
    {
        auto* program = ax::ProgramManager::getInstance()->loadProgram(
            ax::positionTextureColor_vert, "custom/avatar_intensity_fs", ax::backend::VertexLayoutType::Sprite);
        ax::backend::ProgramState* flash = nullptr;
        if (original->getProgram() == program)
            flash = original->clone();
        else if (original->getProgram()->getProgramType() == ax::backend::ProgramType::POSITION_TEXTURE_COLOR)
            flash = new ax::backend::ProgramState(program);
        else
            return;
        m_body = &body;
        m_original = original;
        m_flash = flash;
        flash->release();
    }
    m_flash->setUniform(m_flash->getUniformLocation("u_intensity"), &intensity, sizeof(intensity));
    m_flash->updateBatchId();
    inner.setProgramState(m_flash.get());
}

void HitFlashMaterial::restore()
{
    if (m_body)
    {
        auto& inner = *m_body->getChildren().front();
        // 其它表现若已替换材质，不把旧材质强行写回。
        if (inner.getProgramState() == m_flash.get())
            inner.setProgramState(m_original.get());
    }
}

void HitFlashMaterial::reset()
{
    restore();
    m_flash = nullptr;
    m_original = nullptr;
    m_body = nullptr;
}

NS_MG_END

#endif
