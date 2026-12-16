#pragma once

#include <functional>
#include <string_view>

namespace game
{
// 引擎播放与设备存储边界；测试可注入无设备后端。
class AudioBackend
{
public:
    virtual ~AudioBackend() = default;
    virtual bool loadPreference(const char* key, bool fallback) = 0;
    virtual void savePreference(const char* key, bool value) = 0;
    virtual int play(std::string_view path, bool loop, float volume) = 0;
    virtual bool valid(int id) const = 0;
    virtual void stop(int id) = 0;
    virtual void pause(int id) = 0;
    virtual void resume(int id) = 0;
    virtual void setVolume(int id, float volume) = 0;
    virtual void setLoop(int id, bool loop) = 0;
    virtual void onFinish(int id, std::function<void(int)> callback) = 0;
};
}  // namespace game
