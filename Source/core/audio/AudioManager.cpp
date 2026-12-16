#include "core/audio/AudioManager.h"

#include "audio/AudioEngine.h"
#include "base/UserDefault.h"
#include "FairyGUI.h"

#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/SoundTables.h"

USING_NS_FGUI;

namespace game
{
namespace
{
class EngineAudioBackend final : public AudioBackend
{
public:
    bool loadPreference(const char* key, bool fallback) override
    {
        return ax::UserDefault::getInstance()->getBoolForKey(key, fallback);
    }
    void savePreference(const char* key, bool value) override
    {
        auto* storage = ax::UserDefault::getInstance();
        storage->setBoolForKey(key, value);
        storage->flush();
    }
    int play(std::string_view path, bool loop, float volume) override
    {
        return ax::AudioEngine::play2d(path, loop, volume);
    }
    bool valid(int id) const override
    {
        return id != -1 && ax::AudioEngine::getState(id) != ax::AudioEngine::AudioState::ERROR;
    }
    void stop(int id) override { ax::AudioEngine::stop(id); }
    void pause(int id) override { ax::AudioEngine::pause(id); }
    void resume(int id) override { ax::AudioEngine::resume(id); }
    void setVolume(int id, float volume) override { ax::AudioEngine::setVolume(id, volume); }
    void setLoop(int id, bool loop) override { ax::AudioEngine::setLoop(id, loop); }
    void onFinish(int id, std::function<void(int)> callback) override
    {
        if (!callback)
        {
            ax::AudioEngine::setFinishCallback(id, {});
            return;
        }
        ax::AudioEngine::setFinishCallback(id, [callback = std::move(callback)](int audioId, std::string_view) {
            callback(audioId);
        });
    }
};

AudioBackend& engineBackend()
{
    static EngineAudioBackend backend;
    return backend;
}
}  // namespace

AudioManager* AudioManager::s_instance = nullptr;

AudioManager::AudioManager() : AudioManager(engineBackend()) {}

AudioManager::AudioManager(AudioBackend& backend) : m_backend(backend)
{
    m_musicEnabled = m_backend.loadPreference("audio.musicEnabled", true);
    m_effectsEnabled = m_backend.loadPreference("audio.effectsEnabled", true);
}

AudioManager::~AudioManager()
{
    clearBGM();
    while (!m_audioIdToFile.empty())
        stopSFX(m_audioIdToFile.begin()->first);
}

AudioManager* AudioManager::getInstance()
{
    if (!s_instance)
    {
        s_instance = new AudioManager();
    }
    return s_instance;
}

void AudioManager::destroyInstance()
{
    delete s_instance;
    s_instance = nullptr;
}

void AudioManager::playBGM(std::string_view path)
{
    m_bgmOwner = {};
    startBGM(path, true, 1.0f);
}

void AudioManager::playBGM(int32_t soundId)
{
    m_bgmOwner = {};
    startConfiguredBGM(soundId);
}

void AudioManager::startConfiguredBGM(int32_t soundId)
{
    if (soundId == 0)
    {
        clearBGM();
        return;
    }
    const auto* row = mugen::conf::Config::instance().find<mugen::conf::ResSoundConfig>(soundId);
    if (!row || row->fileName.empty())
    {
        AXLOGW("AudioManager: invalid BGM res_sound {}", soundId);
        clearBGM();
        return;
    }
    startBGM(row->fileName, row->loop != 0, row->volume.toFloatForRender());
}

AudioManager::BgmOwnership AudioManager::claimMapBGM(int32_t soundId)
{
    m_bgmOwner = {++m_nextBgmGeneration};
    startConfiguredBGM(soundId);
    return m_bgmOwner;
}

void AudioManager::releaseMapBGM(BgmOwnership ownership)
{
    if (ownership.generation != 0 && ownership.generation == m_bgmOwner.generation)
        stopBGM();
}

void AudioManager::startBGM(std::string_view path, bool loop, float volume)
{
    const auto resolved = resolvePath(path);
    if (resolved.empty())
    {
        clearBGM();
        return;
    }
    m_bgmVolume = volume;
    if (m_bgmPath == resolved && m_backend.valid(m_bgmId))
    {
        m_backend.setLoop(m_bgmId, loop);
        applyBGMPause();
        return;
    }
    clearBGM();
    m_bgmId = m_backend.play(resolved, loop, m_musicEnabled && !m_bgmPaused && !m_backgrounded ? volume : 0.0f);
    // 启动失败不得把相同路径永久标为已播放；异步解码失败由 valid 核对。
    if (m_bgmId == -1)
        return;
    m_bgmPath = resolved;
    m_backend.onFinish(m_bgmId, [this](int id) {
        if (m_bgmId == id)
        {
            // 非循环曲目自然结束仍属于当前地图，直到下一次提交或拥有者释放。
            m_bgmId = -1;
            m_bgmPath.clear();
        }
    });
    applyBGMPause();
}

void AudioManager::stopBGM()
{
    m_bgmOwner = {};
    clearBGM();
}

void AudioManager::clearBGM()
{
    if (m_bgmId != -1)
    {
        m_backend.onFinish(m_bgmId, {});
        m_backend.stop(m_bgmId);
        m_bgmId = -1;
    }
    m_bgmPath.clear();
}

void AudioManager::pauseBGM()
{
    m_bgmPaused = true;
    applyBGMPause();
}

void AudioManager::resumeBGM()
{
    m_bgmPaused = false;
    applyBGMPause();
}

void AudioManager::applyBGMPause()
{
    if (m_bgmId != -1)
    {
        // 异步解码完成前引擎可能忽略 pause，零增益仍能保住暂停意图。
        m_backend.setVolume(m_bgmId, m_musicEnabled && !m_bgmPaused && !m_backgrounded ? m_bgmVolume : 0.0f);
        if (m_bgmPaused || m_backgrounded)
            m_backend.pause(m_bgmId);
        else
            m_backend.resume(m_bgmId);
    }
}

void AudioManager::setMusicEnabled(bool enabled)
{
    m_musicEnabled = enabled;
    m_backend.savePreference("audio.musicEnabled", enabled);
    applyBGMPause();
}

void AudioManager::setEffectsEnabled(bool enabled)
{
    m_effectsEnabled = enabled;
    m_backend.savePreference("audio.effectsEnabled", enabled);
    for (const auto& [id, volume] : m_effectVolumes)
        m_backend.setVolume(id, enabled && !m_backgrounded ? volume : 0.0f);
}

void AudioManager::setApplicationBackgrounded(bool backgrounded)
{
    if (m_backgrounded == backgrounded)
        return;
    m_backgrounded = backgrounded;
    applyBGMPause();
    for (const auto& [id, volume] : m_effectVolumes)
    {
        m_backend.setVolume(id, m_effectsEnabled && !backgrounded ? volume : 0.0f);
        if (backgrounded)
            m_backend.pause(id);
        else
            m_backend.resume(id);
    }
}

int AudioManager::playSFX(std::string_view path, bool loop, float volume)
{
    if (!m_effectsEnabled || m_backgrounded)
        return -1;
    const std::string resolvedPath = resolvePath(path);
    if (resolvedPath.empty())
    {
        return -1;
    }
    if (!canPlayFile(resolvedPath))
    {
        return -1;
    }

    const int audioId = m_backend.play(resolvedPath, loop, volume);
    if (audioId == -1)
    {
        return -1;
    }

    retainAudio(audioId, resolvedPath, volume);
    m_backend.onFinish(audioId, [this](int id) { releaseAudio(id); });
    return audioId;
}

int AudioManager::playSound(int32_t soundId)
{
    if (soundId <= 0)
    {
        return -1;
    }
    const auto* row = mugen::conf::Config::instance().find<mugen::conf::ResSoundConfig>(soundId);
    if (!row)
    {
        if (m_missingSoundWarned.insert(soundId).second)
            AXLOGW("AudioManager: res_sound {} not found", soundId);
        return -1;
    }
    if (row->fileName.empty())
    {
        return -1;
    }
    return playSFX(row->fileName, row->loop != 0, row->volume.toFloatForRender());
}

void AudioManager::stopSFX(int id)
{
    if (id != -1)
    {
        releaseAudio(id);
        m_backend.onFinish(id, {});
        m_backend.stop(id);
    }
}

void AudioManager::setSFXLoop(int audioId, bool loop)
{
    if (audioId != -1)
        m_backend.setLoop(audioId, loop);
}

void AudioManager::playUISFX(std::string_view path, float volumeScale)
{
    playSFX(path, false, volumeScale);
}

std::string AudioManager::resolvePath(std::string_view path) const
{
    if (path.empty())
    {
        return {};
    }

    if (path.starts_with("ui://"))
    {
        auto item = UIPackage::getItemByURL(path);
        if (!item)
            return {};
        return item->file;
    }
    return std::string(path);
}

bool AudioManager::canPlayFile(const std::string& resolvedPath) const
{
    const auto it = m_filePlayCounts.find(resolvedPath);
    if (it == m_filePlayCounts.end())
        return true;
    return it->second < kMaxSameFileInstances;
}

void AudioManager::retainAudio(int audioId, const std::string& resolvedPath, float volume)
{
    m_audioIdToFile[audioId] = resolvedPath;
    m_effectVolumes[audioId] = volume;
    ++m_filePlayCounts[resolvedPath];
}

void AudioManager::releaseAudio(int audioId)
{
    m_effectVolumes.erase(audioId);
    const auto it = m_audioIdToFile.find(audioId);
    if (it == m_audioIdToFile.end())
        return;
    const auto countIt = m_filePlayCounts.find(it->second);
    if (countIt != m_filePlayCounts.end())
    {
        --countIt->second;
        if (countIt->second <= 0)
            m_filePlayCounts.erase(countIt);
    }
    m_audioIdToFile.erase(it);
}

}  // namespace game
