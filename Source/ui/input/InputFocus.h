#pragma once

#include "mugen/sim/input/InputSampler.h"

namespace gameui
{
// 当前屏幕的输入采样器持有者。窗口焦点丢失与进入后台都走 releaseHeld，本地战、联网战与城镇共用。
class InputFocus
{
public:
    static void setSampler(mugen::sim::InputSampler* sampler) { s_sampler = sampler; }
    static mugen::sim::InputSampler* sampler() { return s_sampler; }
    static void releaseHeld()
    {
        if (s_sampler)
            s_sampler->releaseAll();
    }

private:
    static inline mugen::sim::InputSampler* s_sampler = nullptr;
};
}  // namespace gameui
