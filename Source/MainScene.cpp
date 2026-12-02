/****************************************************************************
 Copyright (c) 2017-2018 Xiamen Yaji Software Co., Ltd.
 Copyright (c) 2019-present Axmol Engine contributors (see AUTHORS.md).

 https://axmol.dev/

 Permission is hereby granted, free of charge, to any person obtaining a copy
 of this software and associated documentation files (the "Software"), to deal
 in the Software without restriction, including without limitation the rights
 to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 copies of the Software, and to permit persons to whom the Software is
 furnished to do so, subject to the following conditions:

 The above copyright notice and this permission notice shall be included in
 all copies or substantial portions of the Software.

 THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 THE SOFTWARE.
 ****************************************************************************/

#include "MainScene.h"
#include "ImGui/ImGuiPresenter.h"
#include "AppContext.h"
#include "ui/core/ScreenManager.h"
#include "ui/screens/GameScreen.h"
#include "ui/screens/LaunchScreen.h"
#include "LaunchOptions.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/CharacterClassRules.h"
#include "mugen/conf/tables/PetTables.h"

#include <charconv>

const std::string_view IMGUI_LOOP_ID = "#MainScene";

using namespace ax;

MainScene::MainScene() {}

MainScene::~MainScene() {}

bool MainScene::init()
{
    if (!Super::init())
    {
        return false;
    }

    return true;
}

void MainScene::onEnter()
{
    Super::onEnter();

    setupImGui();

    // Initialize application context
    AppContext::create();
    AppContext::get().init(this);

    if (parseOfflineLaunch())
        startOfflineBattle();
    else
        AppContext::get().screenManager()->switchScreen<gameui::LaunchScreen>();
    AppContext::get().screenManager()->flushPendingScreens();

    // scheduleUpdate() is required to ensure update(float) is called on every loop
    scheduleUpdate();
}

bool MainScene::parseOfflineLaunch()
{
    const std::string_view room = LaunchOptions::get("offline-room");
    if (room.empty())
        return false;
    const auto parseInt = [](std::string_view value, int32_t& result) {
        const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), result);
        return error == std::errc{} && end == value.data() + value.size();
    };
    if (!parseInt(room, m_offline.roomId) || m_offline.roomId <= 0)
    {
        AXLOGE("Invalid offline room argument");
        return false;
    }
    const std::string_view role = LaunchOptions::get("offline-role");
    const std::string_view pet = LaunchOptions::get("offline-pet");
    // 职业默认角色与宠物校验都依赖配置表，启动参数解析早于常规资源加载
    if (!role.empty() || !pet.empty())
    {
        auto& config = mugen::conf::Config::instance();
        if (!config.loaded() && !config.load("/mugen/config/config.bin"))
        {
            AXLOGE("Offline launch validation failed to load config");
            return false;
        }
    }
    if (!role.empty())
    {
        int32_t value = 0;
        if (parseInt(role, value))
        {
            const auto roleClass = mugen::character_class::fromRoleId(value);
            if (roleClass)
                m_offline.roleId = value;
            else if (const auto classId = mugen::character_class::fromId(value))
            {
                const auto roleId = mugen::character_class::defaultRoleId(*classId);
                if (!roleId)
                {
                    AXLOGE("Offline role class has no default role");
                    return false;
                }
                m_offline.roleId = *roleId;
            }
            else
            {
                AXLOGE("Invalid offline role argument");
                return false;
            }
        }
        else
        {
            mugen::CharacterClass cls = mugen::CharacterClass::kUnknown;
            if (role == "swordman")
                cls = mugen::CharacterClass::kSwordman;
            else if (role == "ranger")
                cls = mugen::CharacterClass::kRanger;
            else if (role == "mage")
                cls = mugen::CharacterClass::kMage;
            else
            {
                AXLOGE("Invalid offline role argument");
                return false;
            }
            const auto roleId = mugen::character_class::defaultRoleId(cls);
            if (!roleId)
            {
                AXLOGE("Offline role class has no default role");
                return false;
            }
            m_offline.roleId = *roleId;
        }
    }
    const std::string_view frames = LaunchOptions::get("autotest-frames");
    if (!frames.empty() && (!parseInt(frames, m_offline.autotestFrames) || m_offline.autotestFrames <= 0))
    {
        AXLOGE("Invalid autotest frame argument");
        return false;
    }
    if (!pet.empty())
    {
        if (!parseInt(pet, m_offline.petId) || m_offline.petId <= 0 ||
            !mugen::conf::Config::instance().find<mugen::conf::PetConfig>(m_offline.petId))
        {
            AXLOGE("Invalid offline pet argument");
            return false;
        }
    }
    m_offlineRequested = true;
    return true;
}

void MainScene::startOfflineBattle()
{
    auto loader = AppContext::get().globalLoader();
    loader->start({}, [this](const std::vector<gameres::ResourcePtr>& failed) {
        if (!failed.empty())
        {
            AXLOGE("Offline startup resource load failed");
            ax::Director::getInstance()->end();
            return;
        }
        if (!m_offlineStarted)
        {
            m_offlineStarted = true;
            AppContext::get().screenManager()->switchScreen<gameui::GameScreen>(m_offline);
        }
    });
}

void MainScene::onExit()
{
    ax::extension::ImGuiPresenter::getInstance()->removeRenderLoop(IMGUI_LOOP_ID);

    // Tear down GRoot / screens while the scene node tree is still intact.
    // Super::onExit() walks FUIContainers; releasing GRoot after that hits refcount asserts.
    AppContext::destroy();
    Super::onExit();
}

void MainScene::update(float delta)
{
    Super::update(delta);
    AppContext::get().update(delta);
}

void MainScene::setupImGui()
{
    auto* presenter = ax::extension::ImGuiPresenter::getInstance();

    auto fontPath = ax::FileUtils::getInstance()->fullPathForFilename("fonts/fangzhengzhunyuan_GBK.ttf");
    if (!fontPath.empty())
    {
        presenter->addFont(fontPath, 16.0f);
    }

    presenter->addRenderLoop(IMGUI_LOOP_ID, AX_CALLBACK_0(MainScene::onImGuiRender, this), this);
}

void MainScene::onImGuiRender()
{
    auto* screenManager = AppContext::get().screenManager();
    if (auto* curScreen = screenManager->getCurrentScreen())
    {
        if (!curScreen->isLoading())
            curScreen->onImGUIRender();
    }
    // ImGui 回调内可能 switchScreen；必须在当前 Screen 的 onImGUIRender 返回后再销毁
    screenManager->flushPendingScreens();
}
