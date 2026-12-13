#include "doctest.h"
#include "mugen/avatar/data/MotionMap.h"

using namespace mugen;

TEST_CASE("Terminal clip sampling retains stored duration at completion")
{
    Motion motion;
    motion.duration = 33;
    MotionClip clip;
    clip.durationMs = 33;
    motion.clips.push_back(clip);
    for (int time : {0, 10, 32, 33, 99})
    {
        int local = -1;
        CHECK(motion.clipAt(time, &local) == &motion.clips[0]);
        CHECK(local == (time < 33 ? time : 33));
        CHECK(motion.clips[0].durationMs == 33);
        CHECK(motion.durationMs() == 33);
    }
}

TEST_CASE("Nonterminal clip sampling retains independent stored boundaries")
{
    Motion motion;
    motion.duration = 66;
    MotionClip first;
    first.durationMs = 33;
    MotionClip second;
    second.startMs = 33;
    second.durationMs = 33;
    motion.clips = {first, second};
    int local = -1;
    CHECK(motion.clipAt(32, &local) == &motion.clips[0]);
    CHECK(local == 32);
    CHECK(motion.clipAt(33, &local) == &motion.clips[1]);
    CHECK(local == 0);
    CHECK(motion.clipAt(66, &local) == &motion.clips[1]);
    CHECK(local == 33);
}

TEST_CASE("Terminal clip retains later timeline keys and events")
{
    CombatTimeline timeline;
    timeline.duration = 33;
    CombatTrack track;
    CombatKey key;
    key.timeMs = 10;
    key.hasBox = true;
    track.keys.push_back(key);
    timeline.tracks.push_back(track);
    timeline.events.push_back({12, "marker", "payload"});
    Motion motion;
    motion.duration = 33;
    MotionClip clip;
    clip.durationMs = 33;
    clip.timeline = &timeline;
    motion.clips.push_back(clip);
    std::vector<const DamageBox*> attack, damage;
    motion.boxesAt(33, attack, damage);
    REQUIRE(damage.size() == 1);
    CHECK(damage[0] == &timeline.tracks[0].keys[0].box);
    std::vector<const CombatEvent*> events;
    motion.eventsBetween(0, 33, events);
    REQUIRE(events.size() == 1);
    CHECK(events[0] == &timeline.events[0]);
    CHECK(motion.clips[0].durationMs == 33);
}
