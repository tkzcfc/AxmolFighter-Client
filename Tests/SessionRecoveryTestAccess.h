#pragma once

#include "AppContext.h"

#if _AX_TESTS
class SessionRecoveryTestAccess
{
public:
    // 测试环境禁用真实连接，只替代连接成功事件，认证和断线均走生产回调。
    static void connected(AppContext& app) { app.onConnected(); }
    static uint64_t connectionEpoch(const AppContext& app) { return app.m_connectionEpoch; }
    static gameui::NavigationTicket ticket(const AppContext& app) { return app.m_navigation; }
    static const gameui::NetBattleParams* rejoin(const AppContext& app) { return app.m_rejoin.get(); }
    static int64_t confirmed(const AppContext& app) { return app.m_confirmed.characterId; }
    static bool hasCredentials(const AppContext& app) { return !app.m_confirmed.password.empty(); }
};
#endif
