#pragma once

#include "core/audio/AudioBackend.h"

#include <map>
#include <string>
#include <vector>

// 假后端保留实际调用结果，避免依赖声卡与异步解码时机。
class AudioTestBackend final : public game::AudioBackend
{
public:
    struct Playback
    {
        std::string path;
        bool loop = false;
        float volume = 0.0f;
        bool paused = false;
        std::function<void(int)> finish;
    };

    bool loadPreference(const char* key, bool fallback) override
    {
        const auto it = preferences.find(key);
        return it == preferences.end() ? fallback : it->second;
    }
    void savePreference(const char* key, bool value) override { preferences[key] = value; }
    int play(std::string_view path, bool loop, float volume) override
    {
        ++starts;
        if (failNext)
        {
            failNext = false;
            return -1;
        }
        const int id = ++nextId;
        playing.emplace(id, Playback{std::string(path), loop, volume});
        return id;
    }
    bool valid(int id) const override { return playing.contains(id); }
    void stop(int id) override
    {
        stopped.push_back(id);
        playing.erase(id);
    }
    void pause(int id) override { playing.at(id).paused = true; }
    void resume(int id) override { playing.at(id).paused = false; }
    void setVolume(int id, float volume) override { playing.at(id).volume = volume; }
    void setLoop(int id, bool loop) override { playing.at(id).loop = loop; }
    void onFinish(int id, std::function<void(int)> callback) override
    {
        if (playing.contains(id))
            playing.at(id).finish = std::move(callback);
    }
    void finish(int id)
    {
        auto callback = std::move(playing.at(id).finish);
        playing.erase(id);
        if (callback)
            callback(id);
    }

    std::map<std::string, bool> preferences;
    std::map<int, Playback> playing;
    std::vector<int> stopped;
    int starts = 0;
    int nextId = 0;
    bool failNext = false;
};
