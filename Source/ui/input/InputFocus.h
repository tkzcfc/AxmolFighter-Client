#pragma once

#include "mugen/sim/input/InputSampler.h"

#include <functional>
#include <utility>

namespace gameui
{
// 当前屏幕的输入采样器持有者。窗口焦点丢失与进入后台都走 releaseHeld，本地战、联网战与城镇共用。
class InputFocus
{
public:
    static void setSampler(mugen::sim::InputSampler* sampler)
    {
        if (s_sampler != sampler)
            s_onRelease = {};
        s_sampler = sampler;
    }
    static mugen::sim::InputSampler* sampler() { return s_sampler; }
    static void setReleaseCallback(mugen::sim::InputSampler* owner, std::function<void()> callback)
    {
        if (s_sampler == owner)
            s_onRelease = std::move(callback);
    }
    static void releaseHeld()
    {
        if (s_sampler)
            s_sampler->releaseAll();
        // 失焦也会取消没有物理按键的界面自动移动。
        const auto callback = s_onRelease;
        if (callback)
            callback();
    }

private:
    static inline mugen::sim::InputSampler* s_sampler = nullptr;
    static inline std::function<void()> s_onRelease;
};
}  // namespace gameui
