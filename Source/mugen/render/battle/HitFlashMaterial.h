#pragma once

#include "mugen/render/spine/MgSkeletonAnimation.h"

#ifdef RUNTIME_IN_AXMOL

NS_MG_BEGIN

// 身体提亮的临时材质覆盖；不修改顶点色、透明度或骨架自身的状态亮度缓存。
class HitFlashMaterial
{
public:
    HitFlashMaterial() = default;
    // 归还原材质后再释放身体引用，换装摘除旧身体时也不会留下悬空节点。
    ~HitFlashMaterial();
    HitFlashMaterial(const HitFlashMaterial&) = delete;
    HitFlashMaterial& operator=(const HitFlashMaterial&) = delete;

    // RGB 使用合成亮度，alpha 只沿用状态亮度；其它自定义材质保持原有所有权。
    void apply(MgSkeletonAnimation& body, float intensity, float stateIntensity);
    // 临时归还原材质，允许 RoleIntensity 更新后重新合成。
    void restore();
    // 结束覆盖并清理所有缓存；重复调用无副作用。
    void reset();

private:
    // 保活整个包装节点，使原生 Spine 数据与被暂存的 inner 同寿命。
    ax::RefPtr<MgSkeletonAnimation> m_body;
    // 命中之前的材质按原对象恢复，保留其纹理、uniform 和批次属性。
    ax::RefPtr<ax::backend::ProgramState> m_original;
    // 当前身体独享的命中亮度材质，不写入共享程序状态。
    ax::RefPtr<ax::backend::ProgramState> m_flash;
};

NS_MG_END

#endif
