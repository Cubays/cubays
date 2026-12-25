#pragma once
// Pure part of the core service cubays.exp.time: what a call may ask for, the tempo and the time signatures of the song after it, and
// whether an edit moved what it should have. No Cubase, no Windows calls; exercised by loader/selftest/service_time_selftest.cpp.
#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <cubays/service_time.h>
#include "service_arrange_logic.h"
#include "service_global_logic.h"

namespace cucu::service::time::logic {

using arrange::logic::Span;
using arrange::logic::Verdict;
using arrange::logic::refuse;

constexpr double kTick = 1 / arrange::logic::kTicks;     // the shortest stretch, and how near a border is no side of it

// A stretch of the project.
inline Verdict checkStretch(const Span& s, double projectEnd)
{
    if (!std::isfinite(s.start) || !std::isfinite(s.end)) return refuse(CU_ARR_BAD_ARG, -1, "a position is not a number");
    if (s.end - s.start < kTick - arrange::logic::kEps) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the stretch %.3f to %.3f has no length", s.start, s.end);
    if (s.start < -arrange::logic::kEps) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the stretch starts at %.3f, before the project", s.start);
    if (s.end > projectEnd + arrange::logic::kEps)
        return refuse(CU_ARR_OUT_OF_RANGE, -1, "the stretch ends at %.3f, after the end of the project (%.3f)", s.end, projectEnd);
    return {};
}

// A place where `length` of time is put in or laid over. Behind the end of the project there is nothing to move.
inline Verdict checkPlace(double at, double length, double projectEnd)
{
    if (!std::isfinite(at) || !std::isfinite(length)) return refuse(CU_ARR_BAD_ARG, -1, "a position or a length is not a number");
    if (at < -arrange::logic::kEps || at > projectEnd + arrange::logic::kEps)
        return refuse(CU_ARR_OUT_OF_RANGE, -1, "the place %.3f is not in the project (0 to %.3f)", at, projectEnd);
    if (length < kTick - arrange::logic::kEps) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the length %.5f is under one tick", length);
    if (at + length > arrange::logic::kMaxPpq) return refuse(CU_ARR_OUT_OF_RANGE, -1, "no project is that long");
    return {};
}

// ------------------------------------------------------------------ time signatures
// Cubase keeps them as numbers of bars and moves them by the bars the old song has between two places, which is another length where
// the signature changes on the way. So the list is worked out here: every change stays with the music it stood at.
using global::logic::Signatures;
using global::logic::Tempo;
struct Meter { double ppq = 0; int num = 4, den = 4; };       // from the start of a bar on
using Meters = std::vector<Meter>;                            // by position, the first one at 0

inline double barLength(const Meter& m) { return m.num * 4.0 / m.den; }
inline bool   sameMeter(const Meter& a, const Meter& b) { return a.num == b.num && a.den == b.den; }
inline Meters metersOf(const Signatures& all)
{
    Meters out;
    for (size_t i = 0; i < all.size(); ++i)
        out.push_back({ i ? out[i - 1].ppq + static_cast<double>(all[i].bar - all[i - 1].bar) * barLength(out[i - 1]) : 0, all[i].num, all[i].den });
    return out;
}
inline Meter meterAt(const Meters& all, double ppq)
{
    Meter is;
    for (const Meter& m : all) if (m.ppq < ppq + kTick) is = m;
    return is;
}
// Refused when one would not stand at the start of a bar.
inline Verdict signaturesOf(const Meters& all, Signatures& out)
{
    Signatures now;
    for (size_t i = 0; i < all.size(); ++i) {
        const double bars = i ? (all[i].ppq - all[i - 1].ppq) / barLength(all[i - 1]) : 0;
        if (std::fabs(bars - std::round(bars)) * (i ? barLength(all[i - 1]) : 0) > kTick)
            return refuse(CU_ARR_OUT_OF_RANGE, -1, "the change to %d/%d would come at %.3f, inside a bar of %d/%d: use whole bars (%g quarter notes each there)",
                          all[i].num, all[i].den, all[i].ppq, all[i - 1].num, all[i - 1].den, barLength(all[i - 1]));
        now.push_back({ i ? now.back().bar + std::llround(bars) : 0, all[i].num, all[i].den });
    }
    out = std::move(now);
    return {};
}
inline void addMeter(Meters& to, const Meter& m)              // one that says what holds already is left out
{
    if (to.empty() || !sameMeter(to.back(), m)) to.push_back(m);
}

// A change at the place itself moves with what is behind it: the new time has the signature before it. The first one of the song stays.
inline Meters metersAfterInsert(const Meters& old, double at, double length)
{
    Meters now;
    for (const Meter& m : old) now.push_back({ now.empty() || m.ppq < at - kTick ? m.ppq : m.ppq + length, m.num, m.den });
    return now;
}
inline Meters metersAfterRemove(const Meters& old, const Span& out)
{
    Meters now;
    for (const Meter& m : old) if (m.ppq < out.start - kTick) now.push_back(m);
    const Meter behind = meterAt(old, out.end);
    addMeter(now, { now.empty() ? 0 : out.start, behind.num, behind.den });
    for (const Meter& m : old) if (m.ppq > out.end + kTick) now.push_back({ m.ppq - (out.end - out.start), m.num, m.den });
    return now;
}
// `now`: the song the copy is laid on, which ends at `songEnd`; `source`: of the song `old`.
inline Meters metersAfterCopy(const Meters& old, const Meters& now, const Span& source, double at, double songEnd)
{
    const double end = at + source.end - source.start;
    Meters all;
    for (const Meter& m : now) if (m.ppq < at - kTick) all.push_back(m);
    const Meter first = meterAt(old, source.start), behind = meterAt(now, end);
    addMeter(all, { all.empty() ? 0 : at, first.num, first.den });
    for (const Meter& m : old)
        if (m.ppq > source.start + kTick && m.ppq < source.end - kTick) addMeter(all, { at + m.ppq - source.start, m.num, m.den });
    if (end < songEnd - kTick) addMeter(all, { end, behind.num, behind.den });
    for (const Meter& m : now) if (m.ppq > end + kTick) all.push_back(m);
    return all;
}

// ------------------------------------------------------------------ tempo
// `now`: `old` after Cubase put time in at `at`. A ramp that ended at the place ends there again: where another one began there, Cubase
// takes its end back with the new time and leaves a jump, and the bars before the place would last longer.
inline Tempo keepRamp(const Tempo& old, Tempo now, double at)
{
    using global::logic::kSame;
    if (at <= kSame) return now;               // nothing lies before the first point, whatever its type says
    const auto isThere = [&](const auto& p) { return std::fabs(p.ppq - at) <= kSame; };
    const auto was = std::find_if(old.begin(), old.end(), isThere);
    if (was == old.end() || !was->ramp) return now;
    const auto is = std::find_if(now.begin(), now.end(), isThere);
    if (is == now.end()) now.insert(std::find_if(now.begin(), now.end(), [&](const auto& p) { return p.ppq > at; }), { at, was->bpm, true });
    else if (!is->ramp) *is = { is->ppq, was->bpm, true };
    return now;
}

// Where time was taken out, Cubase leaves the end of a ramp and the jump behind it at nearly the same position. Here with the tick between
// them that everything else that writes the tempo leaves there.
inline Tempo apart(const Tempo& all)
{
    using global::logic::kSame;
    Tempo out;
    for (const auto& p : all) {
        if (out.size() > 1 && p.ppq < out.back().ppq + 2 * kSame) {
            out.back().ppq = p.ppq - global::logic::kTick;
            if (out.back().ppq < out[out.size() - 2].ppq + 2 * kSame) out.pop_back();          // no room: a ramp shorter than a tick
        }
        out.push_back(p);
    }
    return out;
}

// The points of a stretch of `old` for the same length from `at` on: what global::logic::writeTempo takes with After::Keep.
inline Tempo tempoOfCopy(const Tempo& old, const Span& source, double at)
{
    using global::logic::kSame;
    Tempo out{ { at, tempoAt(old, source.start), false } };
    for (const auto& p : old) {
        if (p.ppq <= source.start + kSame) continue;
        if (p.ppq < source.end - kSame) out.push_back({ at + p.ppq - source.start, p.bpm, p.ramp });
        else {
            if (p.ramp) out.push_back({ at + source.end - source.start, tempoAt(old, source.end), true });      // the ramp that crosses the border
            break;
        }
    }
    return out;
}

// ------------------------------------------------------------------ parts and audio events
// A part or an audio event on its track, before or after an edit.
struct Placed { const void* object = nullptr; Span span; bool locked = false; };

// Each one that starts at the place or behind it starts later. Null: so it is, else one that does not. An event a rounding puts
// just across the place is cut there, so near it one may also be gone. `by`: how much later, 0: not looked at, as on a single track with
// linear time base, where it is another number of quarter notes when the tempo changes.
inline const Placed* leftByInsert(const std::vector<Placed>& before, const std::vector<Placed>& after, double at, double by)
{
    std::unordered_map<const void*, double> now;
    for (const Placed& p : after) now[p.object] = p.span.start;
    for (const Placed& p : before) {
        if (p.span.start < at - arrange::logic::kEps) continue;
        const auto found = now.find(p.object);
        if (found == now.end() ? p.span.start >= at + kTick : found->second <= p.span.start + arrange::logic::kEps) return &p;
        if (by > 0 && found != now.end() && std::fabs(found->second - p.span.start - by) > kTick) return &p;
    }
    return nullptr;
}

// Each one that reaches into the stretch is gone (cut, it is another object), each one behind it starts earlier, `exact`: by its length; a
// locked one stays.
inline const Placed* leftByRemove(const std::vector<Placed>& before, const std::vector<Placed>& after, const Span& out, bool exact)
{
    std::unordered_map<const void*, double> now;
    for (const Placed& p : after) now[p.object] = p.span.start;
    for (const Placed& p : before) {
        if (p.locked) continue;
        const auto found = now.find(p.object);
        const bool there = found != now.end();
        if (p.span.start >= out.end - arrange::logic::kEps) {
            if (there ? found->second >= p.span.start - arrange::logic::kEps : p.span.start >= out.end + kTick) return &p;
            if (exact && there && std::fabs(p.span.start - found->second - (out.end - out.start)) > kTick) return &p;
        } else if (there && p.span.end > out.start + kTick && p.span.start < out.end - kTick) {
            return &p;
        }
    }
    return nullptr;
}

// The first one of `was` that has no copy; `was`: the track before anything was done, `before`: just before the copy was laid there.
// What reaches over a border of the source is cut there. `exact`: the copy has the same length, which is so where the tempo is the same;
// else something new on the track is enough.
inline const Placed* leftByCopy(const std::vector<Placed>& was, const std::vector<Placed>& before, const std::vector<Placed>& after, const Span& source, double at, bool exact)
{
    std::unordered_set<const void*> there;
    for (const Placed& p : before) there.insert(p.object);
    std::vector<Placed> made;
    for (const Placed& p : after) if (!there.count(p.object)) made.push_back(p);
    for (const Placed& p : was) {
        const double start = std::max(p.span.start, source.start), end = std::min(p.span.end, source.end);
        if (end - start < 2 * kTick) continue;
        const auto isCopy = [&](const Placed& m) {
            return !exact || (std::fabs(m.span.start - (at + start - source.start)) <= kTick && std::fabs(m.span.end - (at + end - source.start)) <= kTick);
        };
        if (std::none_of(made.begin(), made.end(), isCopy)) return &p;
    }
    return nullptr;
}

// The first locked one an insert would have to move or cut.
inline const Placed* lockedInTheWay(const std::vector<Placed>& on, double at)
{
    for (const Placed& p : on)
        if (p.locked && p.span.end > at + arrange::logic::kEps) return &p;
    return nullptr;
}

} // namespace cucu::service::time::logic
