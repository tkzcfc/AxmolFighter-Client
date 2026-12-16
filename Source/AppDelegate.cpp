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

#include "AppDelegate.h"
#include "MainScene.h"
#include "io/VfsFileUtils.h"
#include "mugen/render/spine/MgSpineLoadPipeline.h"
#include "ui/input/InputFocus.h"

#define USE_AUDIO_ENGINE 1

#if USE_AUDIO_ENGINE
#    include "core/audio/AudioManager.h"
#endif

#if _AX_TESTS
#    include "doctest/doctest.h"
#endif

using namespace ax;

static ax::Size designResolutionSize = ax::Size(1136, 640);

// reset 会移除自定义监听。仅随引擎启动注册，手动切换加载会话复用同一监听。
static void initializeSpineLoading()
{
    Director::getInstance()->getEventDispatcher()->addCustomEventListener(
        Director::EVENT_RESET, [](EventCustom*) { mugen::MgSpineLoadPipeline::shutdown(); });
    mugen::MgSpineLoadPipeline::initialize();
}

AppDelegate::AppDelegate() {}

AppDelegate::~AppDelegate()
{
    // 直接返回时，基类析构会销毁 Director，可能没有经过 reset。
    mugen::MgSpineLoadPipeline::shutdown();
}

// if you want a different context, modify the value of gfxContextAttrs
// it will affect all platforms
void AppDelegate::initGfxContextAttrs()
{
    // set graphics context attributes: red,green,blue,alpha,depth,stencil,multisamplesCount
    GfxContextAttrs gfxContextAttrs = {8, 8, 8, 8, 24, 8, 0};
    // since axmol-2.2 vsync was enabled in engine by default
    // gfxContextAttrs.vsync = false;

    RenderView::setGfxContextAttrs(gfxContextAttrs);
}

bool AppDelegate::applicationDidFinishLaunching()
{
#ifdef AX_PLATFORM_PC
    // Enable logging output colored text style and prefix timestamp
    ax::setLogFmtFlag(ax::LogFmtFlag::Full);
#endif

    if (!VfsFileUtils::install())
    {
        AXLOGE("AppDelegate: VFS install failed; aborting startup");
        return false;
    }

    // initialize director
    auto director   = Director::getInstance();
    auto renderView = director->getRenderView();
    if (!renderView)
    {
#if (AX_TARGET_PLATFORM == AX_PLATFORM_WIN32) || (AX_TARGET_PLATFORM == AX_PLATFORM_MAC) || \
    (AX_TARGET_PLATFORM == AX_PLATFORM_LINUX)
        renderView = RenderViewImpl::createWithRect(
            "AxmolFighter-Client", ax::Rect(0, 0, designResolutionSize.width, designResolutionSize.height));
#else
        renderView = RenderViewImpl::create("AxmolFighter-Client");
#endif
        director->setRenderView(renderView);
    }

    // turn on display FPS
    director->setStatsDisplay(true);

    // set FPS. the default value is 1.0/60 if you don't call this
    director->setAnimationInterval(1.0f / 60);

    // Set the design resolution
    renderView->setDesignResolutionSize(designResolutionSize.width, designResolutionSize.height,
                                        ResolutionPolicy::SHOW_ALL);

    initializeSpineLoading();
#if !_AX_TESTS
    // create a scene. it's an autorelease object
    auto scene = utils::createInstance<MainScene>();

    // run
    director->runWithScene(scene);
#endif

#if (AX_TARGET_PLATFORM == AX_PLATFORM_WIN32) || (AX_TARGET_PLATFORM == AX_PLATFORM_MAC) || \
    (AX_TARGET_PLATFORM == AX_PLATFORM_LINUX)
    director->getEventDispatcher()->addCustomEventListener(
        RenderViewImpl::EVENT_WINDOW_UNFOCUSED, [](EventCustom*) { gameui::InputFocus::releaseHeld(); });
#endif

    return true;
}

// This function will be called when the app is inactive. Note, when receiving a phone call it is invoked.
void AppDelegate::applicationDidEnterBackground()
{
    gameui::InputFocus::releaseHeld();
    Director::getInstance()->stopAnimation();

#if USE_AUDIO_ENGINE
    game::AudioManager::getInstance()->setApplicationBackgrounded(true);
#endif
}

// this function will be called when the app is active again
void AppDelegate::applicationWillEnterForeground()
{
    Director::getInstance()->startAnimation();

#if USE_AUDIO_ENGINE
    game::AudioManager::getInstance()->setApplicationBackgrounded(false);
#endif
}

void AppDelegate::applicationWillQuit()
{
    mugen::MgSpineLoadPipeline::shutdown();
}

void AppDelegate::applicationRestartFinish()
{
    initializeSpineLoading();
}

#if _AX_TESTS
int AppDelegate::run(int argc, char** argv)
{
    AXLOGI("Running unit tests...\n");
    fflush(stdout);
    if (!VfsFileUtils::install())
    {
        AXLOGE("AppDelegate: VFS install failed; aborting tests");
        return 1;
    }
    AXLOGI("Default resource path: {}\n", FileUtils::getInstance()->getDefaultResourceRootPath());
    AXLOGI("Writable path: {}\n", FileUtils::getInstance()->getWritablePath());
    {
        for (auto& path : FileUtils::getInstance()->getSearchPaths())
            AXLOGI("Search path: {}\n", path);
    }
    fflush(stdout);

    ax::Director::getInstance()->init();
    initializeSpineLoading();

    doctest::Context context;

    // context.addFilter("test-case-exclude", "*math*"); // exclude test cases with "math" in their name
    // context.setOption("abort-after", 5);              // stop test execution after 5 failed assertions

    // context.setOption("order-by", "name");            // sort the test cases by their name

    context.applyCommandLine(argc, argv);

    // overrides
    context.setOption("no-breaks", true);  // don't break in the debugger when assertions fail

    int res = context.run();  // run
    mugen::MgSpineLoadPipeline::shutdown();
    return res;
}
#endif
