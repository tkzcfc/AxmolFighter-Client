#pragma once

#include <cassert>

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
class FeatureProgressSync;
class SkillLocalState;
}

// 只替换宿主依赖；被测逻辑仍为实际客户端实现。
class AppContext
{
public:
    static AppContext& get() { return *s_current; }
    static void bind(AppContext* context) { s_current = context; }
    game::model::GameSessionModel* gameSession() const { return m_session; }
    gameui::FeatureProgressSync* featureProgressSync() const { return m_sync; }
    gameui::SkillLocalState* skillLocalState() const { return m_skills; }
    void set(game::model::GameSessionModel* session, gameui::FeatureProgressSync* sync,
             gameui::SkillLocalState* skills)
    {
        m_session = session;
        m_sync = sync;
        m_skills = skills;
    }

private:
    inline static AppContext* s_current = nullptr;
    game::model::GameSessionModel* m_session = nullptr;
    gameui::FeatureProgressSync* m_sync = nullptr;
    gameui::SkillLocalState* m_skills = nullptr;
};
