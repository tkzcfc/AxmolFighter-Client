#pragma once

#include "mugen/core/StdC.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/render/spine/MgSkeletonAnimation.h"

#    include <cstdint>
#    include <random>

NS_MG_BEGIN

// 战斗表现层宠物跟随器：只驱动渲染节点，不写模拟状态。
class PetFollower
{
public:
    // 主角插值姿态（屏幕投影前的世界坐标）。
    struct HeroPose
    {
        float x       = 0.0f;
        float y       = 0.0f;
        float z       = 0.0f;
        float towardX = 1.0f;
        float towardZ = 1.0f;
    };

    explicit PetFollower(ax::Node& root, bool manualAnimation = false)
        : m_root(root), m_manualAnimation(manualAnimation) {}

    // 绑定宠物骨架；同 id 重入直接复用。
    void setPet(int32_t petId, int32_t spineId);
    // 保留独立显示意图，当前与后续创建/替换节点均在附着前采用。
    void setPresentation(bool visible, uint8_t opacity);
    // 清理当前宠物节点。
    void clear();
    // 每帧按主角姿态推进跟随与动作状态。
    void present(const HeroPose& heroPose, float renderDelta, float poseInterval = 0.0f);

private:
    enum class Motion : uint8_t
    {
        Idle,
        Follow,
        SpecIdle,
    };

    // 切换宠物动作和缩放。
    void setMotion(Motion motion);
    // 处理 special 动作播完后的回落。
    void onAnimationComplete(const MgTrackEntry& entry);

    ax::Node& m_root;
    // 仅城镇远端改由预算驱动骨骼，其他宠物沿用场景调度。
    bool m_manualAnimation = false;
    // 显示意图不属于某个骨架发生，clear 或同资源复用不能把它丢弃。
    bool m_visible = true;
    uint8_t m_opacity = 255;
    MgSkeletonAnimation* m_skeleton = nullptr;
    int32_t m_petId                 = 0;
    int32_t m_spineId               = 0;
    float m_x                       = 0.0f;
    float m_z                       = 0.0f;
    float m_vx                      = 0.0f;
    float m_vz                      = 0.0f;
    float m_towardX                 = 1.0f;
    float m_scale                   = 1.0f;
    float m_idleMs                  = 0.0f;
    // 动画求姿态可降频，跟随坐标仍逐渲染帧推进。
    float m_poseElapsed             = 0.0f;
    bool m_positioned               = false;
    bool m_specPlaying              = false;
    bool m_hasLastHeroPose          = false;
    Motion m_motion                 = Motion::Idle;
    HeroPose m_lastHeroPose;
    std::minstd_rand m_random{0x6A09E667u};
};

NS_MG_END

#endif
