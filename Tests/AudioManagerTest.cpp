#include "doctest/doctest.h"
#include "AudioTestBackend.h"
#include "core/audio/AudioManager.h"
#include "mugen/conf/ReflectedConfig.h"
#include "mugen/conf/tables/SoundTables.h"

TEST_SUITE("AudioManager")
{
    TEST_CASE("device preferences default on and load before first playback")
    {
        AudioTestBackend backend;
        {
            game::AudioManager audio(backend);
            CHECK(audio.musicEnabled());
            CHECK(audio.effectsEnabled());
            audio.setMusicEnabled(false);
            audio.setEffectsEnabled(false);
        }
        game::AudioManager restored(backend);
        CHECK_FALSE(restored.musicEnabled());
        CHECK_FALSE(restored.effectsEnabled());
        restored.playBGM("music.mp3");
        REQUIRE_EQ(backend.playing.size(), 1U);
        CHECK_EQ(backend.playing.begin()->second.volume, 0.0f);
        CHECK_EQ(restored.playSFX("effect.mp3"), -1);
        restored.playUISFX("effect.mp3");
        CHECK_EQ(backend.starts, 1);
    }

    TEST_CASE("toggles immediately apply original gains to independent music and effects")
    {
        AudioTestBackend backend;
        game::AudioManager audio(backend);
        audio.playBGM("music.mp3");
        const int music = backend.nextId;
        const int effect = audio.playSFX("effect.mp3", true, 0.3f);
        REQUIRE_NE(effect, -1);
        for (int i = 0; i < 5; ++i)
        {
            audio.setEffectsEnabled(false);
            CHECK_EQ(backend.playing.at(effect).volume, 0.0f);
            CHECK_EQ(backend.playing.at(music).volume, 1.0f);
            CHECK_EQ(audio.playSFX("new.mp3"), -1);
            audio.setMusicEnabled(false);
            CHECK_EQ(backend.playing.at(music).volume, 0.0f);
            audio.setEffectsEnabled(true);
            CHECK_EQ(backend.playing.at(effect).volume, doctest::Approx(0.3f));
            CHECK_EQ(backend.playing.at(music).volume, 0.0f);
            audio.setMusicEnabled(true);
            CHECK_EQ(backend.playing.at(music).volume, 1.0f);
        }
        CHECK_EQ(backend.starts, 2);
        backend.finish(effect);
        audio.setEffectsEnabled(false);
        audio.setEffectsEnabled(true);
        const int replayed = audio.playSFX("effect.mp3");
        CHECK_EQ(replayed, backend.nextId);
    }

    TEST_CASE("BGM failed synchronous and asynchronous starts allow the same path to retry")
    {
        AudioTestBackend backend;
        game::AudioManager audio(backend);
        backend.failNext = true;
        audio.playBGM("music.mp3");
        CHECK(backend.playing.empty());
        audio.playBGM("music.mp3");
        REQUIRE_EQ(backend.playing.size(), 1U);
        const int first = backend.nextId;
        audio.playBGM("music.mp3");
        CHECK_EQ(backend.starts, 2);
        // 解码失败可能没有完成通知，但后端已不再拥有该句柄。
        backend.playing.erase(first);
        audio.playBGM("music.mp3");
        CHECK_EQ(backend.starts, 3);
        backend.finish(backend.nextId);
        audio.playBGM("music.mp3");
        CHECK_EQ(backend.starts, 4);
        audio.stopBGM();
        audio.playBGM("music.mp3");
        CHECK_EQ(backend.starts, 5);
    }

    TEST_CASE("foreground and preference changes preserve deliberate BGM pause")
    {
        AudioTestBackend backend;
        game::AudioManager audio(backend);
        audio.playBGM("music.mp3");
        const int music = backend.nextId;
        const int effect = audio.playSFX("effect.mp3", true, 0.4f);
        audio.pauseBGM();
        audio.setApplicationBackgrounded(true);
        audio.setMusicEnabled(false);
        audio.setMusicEnabled(true);
        audio.setApplicationBackgrounded(false);
        CHECK(backend.playing.at(music).paused);
        CHECK_EQ(backend.playing.at(music).volume, 0.0f);
        CHECK_FALSE(backend.playing.at(effect).paused);
        audio.setApplicationBackgrounded(true);
        audio.resumeBGM();
        CHECK(backend.playing.at(music).paused);
        audio.setApplicationBackgrounded(false);
        CHECK_FALSE(backend.playing.at(music).paused);
        CHECK_EQ(backend.playing.at(music).volume, 1.0f);
    }

    TEST_CASE("config BGM and map handoff preserve authored gain loop and newer ownership")
    {
        auto& config = mugen::conf::Config::instance();
        REQUIRE((config.loaded() || config.load("/mugen/config/config.bin")));
        const auto& row = config.get<mugen::conf::ResSoundConfig>(1002);
        AudioTestBackend backend;
        game::AudioManager audio(backend);
        const auto oldOwner = audio.claimMapBGM(row.id);
        const int music = backend.nextId;
        REQUIRE_EQ(backend.playing.size(), 1U);
        CHECK_EQ(backend.playing.at(music).path, row.fileName);
        CHECK_EQ(backend.playing.at(music).loop, row.loop != 0);
        CHECK_EQ(backend.playing.at(music).volume, row.volume.toFloatForRender());
        audio.playBGM(row.fileName);
        CHECK_EQ(backend.starts, 1);
        CHECK_EQ(backend.playing.at(music).volume, 1.0f);
        audio.playBGM(row.id);
        CHECK_EQ(backend.starts, 1);
        CHECK_EQ(backend.playing.at(music).volume, row.volume.toFloatForRender());
        const auto currentOwner = audio.claimMapBGM(row.id);
        for (int i = 0; i < 5; ++i)
        {
            audio.setMusicEnabled(false);
            CHECK_EQ(backend.playing.at(music).volume, 0.0f);
            audio.setMusicEnabled(true);
            CHECK_EQ(backend.playing.at(music).volume, row.volume.toFloatForRender());
        }
        const auto newOwner = audio.claimMapBGM(row.id);
        audio.releaseMapBGM(oldOwner);
        audio.releaseMapBGM(currentOwner);
        CHECK_EQ(backend.starts, 1);
        CHECK(backend.playing.contains(music));
        const auto silentOwner = audio.claimMapBGM(0);
        CHECK(backend.playing.empty());
        audio.releaseMapBGM(newOwner);
        audio.playBGM("login.mp3");
        audio.releaseMapBGM(silentOwner);
        CHECK_EQ(backend.playing.size(), 1U);
    }

    TEST_CASE("destruction detaches callbacks and stops all owned sounds")
    {
        AudioTestBackend backend;
        {
            game::AudioManager audio(backend);
            audio.playBGM("music.mp3");
            audio.playSFX("effect.mp3", true);
        }
        CHECK(backend.playing.empty());
        CHECK_EQ(backend.stopped.size(), 2U);
    }
}
