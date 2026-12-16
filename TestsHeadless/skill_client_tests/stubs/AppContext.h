#pragma once

#include <cassert>
#include <memory>
#include "core/event/EventDispatcher.h"

#define AXASSERT(condition, message) assert(condition)
#define AXLOGE(...) ((void)0)
#define AXLOGW(...) ((void)0)
#define AXLOGI(...) ((void)0)

namespace game::model
{
class GameSessionModel;
}
namespace gameui
{
class ArtifactSave;
class SkillLocalState;
}

// 只替换宿主依赖；被测逻辑仍为实际客户端实现。
class AppContext
{
public:
    static AppContext& get() { return *s_current; }
    static void bind(AppContext* context) { s_current = context; }
    game::model::GameSessionModel* gameSession() const { return m_session; }
    gameui::ArtifactSave* artifactSave() const { return m_artifact; }
    gameui::SkillLocalState* skillLocalState() const { return m_skills; }
    game::EventDispatcher* eventDispatcher() const { return m_events.get(); }
    void set(game::model::GameSessionModel* session,
             gameui::SkillLocalState* skills, gameui::ArtifactSave* artifact)
    {
        m_session = session;
        m_skills = skills;
        m_artifact = artifact;
    }

private:
    inline static AppContext* s_current = nullptr;
    game::model::GameSessionModel* m_session = nullptr;
    gameui::SkillLocalState* m_skills = nullptr;
    gameui::ArtifactSave* m_artifact = nullptr;
    std::unique_ptr<game::EventDispatcher> m_events = std::make_unique<game::EventDispatcher>();
};
