#include "CameraDirector.h"

#ifdef RUNTIME_IN_AXMOL

#    include "mugen/conf/ReflectedConfig.h"
#    include "mugen/conf/tables/ActionTables.h"

NS_MG_BEGIN

namespace
{
float renderValue(Fixed value)
{
    return value.toFloatForRender();
}
}  // namespace

void CameraDirector::follow(sim::World& world, Entity entity)
{
    if (!m_map.camera())
        return;
    if (!m_hasFollowEntity || entity != m_followEntity)
    {
        m_map.camera()->cancelShake();
        m_followEntity    = entity;
        m_hasFollowEntity = true;
    }

    FixedVec3 pos;
    if (!sim::view::readEntityPosition(world, entity, pos))
        return;
    m_map.camera()->setFocusPosition({renderValue(pos.x), renderValue(pos.z)});
}

void CameraDirector::clear()
{
    if (m_map.camera())
        m_map.camera()->cancelShake();
    m_followEntity = {};
    m_hasFollowEntity = false;
}

void CameraDirector::resetForMap(sim::World& world, Entity entity)
{
    clear();
    m_map.resetCamera();
    follow(world, entity);
    if (m_map.camera())
        m_map.camera()->snapToFocus();
}

void CameraDirector::consume(const sim::PresentationEvent& event)
{
    if (const auto* shake = std::get_if<sim::CameraShake>(&event.payload); shake && m_map.camera())
    {
        const auto* config = conf::Config::instance().findById<conf::CameraConfig>(shake->cameraId);
        if (!config)
        {
            MG_LOG_E("CameraDirector: camera config {} not found", shake->cameraId);
            return;
        }
        m_map.camera()->shake(static_cast<float>(config->amplitudeX), static_cast<float>(config->amplitudeY),
                              static_cast<float>(config->duration), config->times, config->modifier, config->level);
    }
}

void CameraDirector::update(float delta)
{
    m_map.update(delta);
}

NS_MG_END

#endif
