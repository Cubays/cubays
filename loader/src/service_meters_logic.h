#pragma once
// What a watch of "cubays.exp.meters" makes of the levels Cubase writes into a meter: the highest of each side, and the stretches over
// 0 dB with their place. No Cubase, no Windows calls: loader/selftest/service_meters_selftest.cpp.
//
// A level is the highest sample since the last update, or what the meter has fallen to since (as set in the Preferences), whichever is
// higher. So a level that falls as fast as the meter does says nothing about the sound any more: an over ends with the last level that was
// more than that. A quieter over right after a louder one is hidden by the fall; the end is early by at most the time the meter
// needs from the peak down to 0 dB (+3 dB at 20 dB a second: 0.15 s), and nothing is lost while that is shorter than the gap between
// two stretches.
//
// The first updates after a jump still show the sound before it, after a stop some more of them. When a channel was over then, what they
// show goes to that stretch, and a new one begins, at the place of the jump, only with an over that lasts longer.
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>
#include <cubays/service_meters.h>

namespace cucu::service::meters {

inline constexpr int kSides = CU_METERS_MAX_SIDES;

// Which part of the song passed between two updates.
struct Step {
    int    run = 0;                  // a new one when playback starts, stops or jumps
    bool   playing = false;
    double from = 0, to = 0;         // seconds in the project
    double before = 0, now = 0;      // a clock, seconds: the update before, and this one
};

class Clock {
public:
    void restart() { step_ = {}; }
    const Step& at() const { return step_; }
    void step(double now, bool playing, double place)
    {
        const double ahead = place - step_.to;
        if (step_.run && ahead > 0 && ahead < now - step_.now + kEarly) playing = true;   // the cursor starts before Cubase says that it plays
        const double passed = playing ? now - step_.now : 0;
        const bool on = step_.run && playing == step_.playing && ahead > -kBack && std::fabs(ahead - passed) < kJump;
        step_ = { step_.run + !on, playing, on ? std::min(step_.to, place) : place, place, step_.now, now };
    }
private:
    static constexpr double kJump = 0.1;        // the cursor goes on in steps of a block of audio
    static constexpr double kBack = 0.005;
    static constexpr double kEarly = 0.01;
    Step step_;
};

struct Stretch {
    double from = 0, to = 0;
    float  highest = 0;
    int    overs = 1, run = 0;
    bool   playing = false;
    double first = 0, seen = 0;      // Step::now of its first and last over
};

// The levels of one update, linear, 1 = 0 dB.
struct Levels {
    int   sides = 0;
    std::array<float, kSides> level{};
    float loudest = 0, highest = 0;
    bool  clipped = false;
    int   position = 0;
    float fall = 0;                  // of the meter, in 1/s: ln 10 is 20 dB a second
    float limit = 1;                 // above it the lamp goes on
};

class Channel {
public:
    void update(const Levels& in, Step at)
    {
        sides_ = in.sides;
        if (at.run != run_) {
            run_ = at.run;
            began_ = at.to;
            updates_ = 0;
            Stretch* open = kept_.empty() ? nullptr : &kept_.back();
            const bool starts = open && at.playing && !open->playing && at.before - open->first < kStarts;   // the meter moves before the cursor
            if (starts) open->run = at.run, open->playing = true;
            for (Side& s : side_) s.before = !starts && s.live && s.last > in.limit;
        }
        ++updates_;
        float over = 0;
        for (int i = 0; i < std::min(in.sides, kSides); ++i) {
            Side& s = side_[i];
            const float level = in.level[i];
            const bool now = sound(s, level, in.fall, at.now);
            if (now) s.highest = std::max(s.highest, level);
            if (s.before) {
                if (level > 0 && (at.playing ? at.to - began_ <= kBefore || updates_ <= kBeforeUpdates : now)) {
                    if (now) kept_.back().highest = std::max(kept_.back().highest, level);
                    continue;
                }
                if (level > 0) at.from = began_;
                s.before = false;
            }
            if (now && level > in.limit) over = std::max(over, level);
        }
        if (over > 0) note(over, at);
    }
    int   sides() const { return sides_; }
    float highest(int side) const { return side_[side].highest; }
    int   stretches() const { return stretches_; }
    std::vector<Stretch> kept() const
    {
        std::vector<Stretch> all = kept_;
        if (all.size() > CU_METERS_MAX_OVERS) all.erase(lowest(all));
        return all;
    }

private:
    struct Side { float last = 0, highest = 0; double changed = 0, seen = 0; bool live = false, before = false, gap = false; };   // last: above 0

    // Whether the level is of the sound itself, not the fall of the meter after it.
    static bool sound(Side& s, float level, float fall, double now)
    {
        if (level <= 0) {                               // after a jump Cubase shows nothing for a moment, then the old fall goes on
            if (!s.seen) s.seen = now;
            s.gap = true;
            return s.live = false;
        }
        const double since = s.gap ? now - s.seen : std::min(now - s.seen, kStep);   // after a stall it goes on from where it was
        const bool first = !s.seen;
        s.seen = now;
        s.gap = false;
        if (level == s.last) {                          // nothing new in this update, or a tone whose peaks are all the same
            if (now - s.changed > kSame) s.live = true;
            return s.live;
        }
        s.live = !first && level > s.last * std::exp(-kSlower * fall * since);
        s.last = level;
        s.changed = now;
        return s.live;
    }
    template <class V> static auto lowest(V& all)
    {
        return std::min_element(all.begin(), all.end(), [](const Stretch& a, const Stretch& b) { return a.highest < b.highest; });
    }
    void note(float level, const Step& at)
    {
        Stretch* open = kept_.empty() ? nullptr : &kept_.back();
        // Without an over for how long: up to the update before. This one can be late, when the UI thread was busy.
        const double quiet = !open ? 0 : at.playing ? at.from - open->to : at.before - open->seen;
        if (open && open->run == at.run && quiet <= CU_METERS_GAP_SECONDS) {
            if (quiet > kApart) ++open->overs;
            open->to = at.to;
            open->highest = std::max(open->highest, level);
            open->seen = at.now;
            return;
        }
        if (kept_.size() > CU_METERS_MAX_OVERS) kept_.erase(lowest(kept_));
        kept_.push_back({ at.from, at.to, level, 1, at.run, at.playing, at.now, at.now });
        ++stretches_;
    }

    static constexpr double kSlower = 0.25;             // of the fall of the meter: two updates can lie closer together than what they show
    static constexpr double kStep = 0.05;
    static constexpr double kSame = 0.1;
    static constexpr double kBefore = 0.08;             // of the song
    static constexpr int    kBeforeUpdates = 4;         // they come slowly after the UI thread was busy
    static constexpr double kStarts = 0.1;
    static constexpr double kApart = 0.1;               // an update without new audio in it shows a fall too
    std::array<Side, kSides> side_{};
    int  sides_ = 0, stretches_ = 0, run_ = 0, updates_ = 0;
    double began_ = 0;
    std::vector<Stretch> kept_;                         // one more than are given: how high the last one gets is not known yet
};

} // namespace cucu::service::meters
