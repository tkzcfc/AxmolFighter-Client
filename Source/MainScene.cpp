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
#include "StartupController.h"
#include "ui/core/Screen.h"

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
    if (isRunning())
        return;
    Super::onEnter();
    m_startup = std::make_unique<StartupController>(*this);
    scheduleUpdate();
}

void MainScene::onExit()
{
    unscheduleUpdate();
    m_startup.reset();
    if (m_runningApp)
    {
        m_runningApp = false;
        ax::extension::ImGuiPresenter::getInstance()->removeRenderLoop(IMGUI_LOOP_ID);
        // 基类退出会遍历场景节点，先拆除 GRoot 和页面树。
        AppContext::destroy();
    }
    Super::onExit();
}

void MainScene::update(float delta)
{
    Super::update(delta);
    if (m_runningApp)
    {
        AppContext::get().update(delta);
        return;
    }
    if (!m_startup)
        return;
    switch (m_startup->update(delta))
    {
    case StartupController::Result::Waiting:
        return;
    case StartupController::Result::Running:
        m_startup.reset();
        m_runningApp = true;
        setupImGui();
        return;
    case StartupController::Result::Exit:
        unscheduleUpdate();
        ax::Director::getInstance()->end();
        return;
    }
}

void MainScene::setupImGui()
{
    auto* presenter = ax::extension::ImGuiPresenter::getInstance();

    auto fontPath = ax::FileUtils::getInstance()->fullPathForFilename("fonts/fangzhengzhunyuan_GBK.TTF");
    if (!fontPath.empty())
    {
        presenter->addFont(fontPath, 16.0f);
    }

    presenter->addRenderLoop(IMGUI_LOOP_ID, AX_CALLBACK_0(MainScene::onImGuiRender, this), this);
}

void MainScene::onImGuiRender()
{
    if (!m_runningApp)
        return;
    auto* screenManager = AppContext::get().screenManager();
    if (auto* curScreen = screenManager->getCurrentScreen())
    {
        if (curScreen->isActive() && !screenManager->isLeaving(*curScreen))
            curScreen->onImGUIRender();
    }
}
