#pragma once

#include "core/audio/AudioBackend.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace game
{
class AudioManager
{
public:
    AudioManager();
    explicit AudioManager(AudioBackend& backend);

    virtual ~AudioManager();
    AudioManager(const AudioManager&) = delete;
    AudioManager& operator=(const AudioManager&) = delete;

    static AudioManager* getInstance();

    static void destroyInstance();

    // 播放背景音乐
    void playBGM(std::string_view path);
    // 配置提供原始音量与循环标记。
    void playBGM(int32_t soundId);

    // 每次地图提交接管全局音乐；旧拥有者退出只能释放自己的代次。
    struct BgmOwnership
    {
        uint64_t generation = 0;
    };
    BgmOwnership claimMapBGM(int32_t soundId);
    void releaseMapBGM(BgmOwnership ownership);

    bool musicEnabled() const { return m_musicEnabled; }
    bool effectsEnabled() const { return m_effectsEnabled; }
    void setMusicEnabled(bool enabled);
    void setEffectsEnabled(bool enabled);
    // 应用暂停不覆盖演出主动暂停音乐的意图。
    void setApplicationBackgrounded(bool backgrounded);

    // 停止背景音乐
    void stopBGM();

    // 暂停背景音乐
    void pauseBGM();

    // 恢复背景音乐
    void resumeBGM();

    // 播放音效（支持 ui:// 路径）
    int playSFX(std::string_view path, bool loop = false, float volume = 1.0f);

    // 按 res_sound id 播放音效
    int playSound(int32_t soundId);

    // 停止音效
    void stopSFX(int id);

    // 设置音效循环
    void setSFXLoop(int audioId, bool loop);

    // 播放 UI 音效
    void playUISFX(std::string_view path, float volumeScale = 1.0f);

private:
    std::string resolvePath(std::string_view path) const;
    bool canPlayFile(const std::string& resolvedPath) const;
    void retainAudio(int audioId, const std::string& resolvedPath, float volume);
    void releaseAudio(int audioId);
    void startBGM(std::string_view path, bool loop, float volume);
    void startConfiguredBGM(int32_t soundId);
    void clearBGM();
    void applyBGMPause();

    static AudioManager* s_instance;
    static constexpr int kMaxSameFileInstances = 3;

    int m_bgmId = -1;
    std::string m_bgmPath;
    AudioBackend& m_backend;
    bool m_musicEnabled = true;
    bool m_effectsEnabled = true;
    bool m_bgmPaused = false;
    bool m_backgrounded = false;
    float m_bgmVolume = 1.0f;
    uint64_t m_nextBgmGeneration = 0;
    BgmOwnership m_bgmOwner;
    // 原始配置增益，开关往返不会累计乘法误差。
    std::unordered_map<int, float> m_effectVolumes;
    std::unordered_map<std::string, int> m_filePlayCounts;
    std::unordered_map<int, std::string> m_audioIdToFile;
    std::unordered_set<int32_t> m_missingSoundWarned;
};

}  // namespace game
