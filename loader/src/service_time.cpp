// Core service "cubays.exp.time": empty bars put in, bars taken out, bars copied, inside the edit of cubays.exp.arrange the mod has
// open. Each call checks first, lets Cubase make all its steps (service_time_host.cpp) and reads the tracks back: a refusal takes the
// whole edit back. The time signatures, and the tempo of a copy, are worked out here (service_time_logic.h) and written by
// cubays.exp.global: Cubase's own steps put them elsewhere when the song has more than one.
#include <algorithm>
#include <cmath>
#include <cubays/service_time.h>
#include "cubase.h"
#include "service_arrange_edit_internal.h"
#include "service_automation_internal.h"
#include "service_global_internal.h"
#include "service_logic.h"
#include "service_time_internal.h"
#include "symbols.h"

namespace cucu::service::time {

using arrange::cubaseRefused;
using arrange::editing;
using arrange::kTicks;
using Edit = arrange::Edits::Edit;

namespace {

// ------------------------------------------------------------------ which tracks
void addTracksOf(void* track, std::vector<void*>& out)
{
    if (arrange::isFolder(track)) {
        for (void* in : arrange::childrenOf(track)) addTracksOf(in, out);
    } else {
        out.push_back(track);
    }
}

bool isTempoOrSignature(void* event)
{
    const std::string cls = cb::className(event);
    return cls == "MTempoTrackEvent" || cls == "MSignatureTrackEvent";
}

Verdict findScope(const CuTrack* tracks, int count, Scope& scope)
{
    if (!tracks && !count) return {};
    if (!tracks || count < 1 || count > CU_TIME_TRACKS_MAX) return refuse(CU_ARR_BAD_ARG, -1, "one call takes 1 to %d tracks, or NULL and 0 for the whole song", CU_TIME_TRACKS_MAX);
    std::vector<uint64_t> handles;
    for (int i = 0; i < count; ++i) handles.push_back(reinterpret_cast<uintptr_t>(tracks[i]));
    if (const int twice = arrange::firstDuplicate(handles); twice >= 0) return refuse(CU_ARR_BAD_ARG, twice, "the same track is named twice");
    for (int i = 0; i < count; ++i) {
        arrange::TrackRef t;
        if (Verdict v = arrange::findTrack(tracks[i], t); !v.ok()) return refuse(v.status, i, "%s", v.text.c_str());
        if (isTempoOrSignature(t.event)) return refuse(CU_ARR_WRONG_KIND, i, "the tempo and the time signatures move only with the whole song");
        std::vector<void*> in;
        addTracksOf(t.object, in);
        for (void* track : in) {
            arrange::TrackRef one;
            one.object = track;
            if (!arrange::checkLocks(one, nullptr).ok()) return refuse(CU_ARR_LOCKED, i, "the track \"%s\" is locked or frozen", arrange::nameOf(track).c_str());
            if (std::find(scope.tracks.begin(), scope.tracks.end(), track) == scope.tracks.end()) scope.tracks.push_back(track);
        }
    }
    return scope.tracks.empty() ? refuse(CU_ARR_WRONG_KIND, 0, "there is no track in the folder") : Verdict{};
}

// ------------------------------------------------------------------ what is on them
struct OnTrack { void* track = nullptr; std::vector<logic::Placed> placed; };

// The parts and audio events of the active versions, of every track Cubase moves.
std::vector<OnTrack> placedOn(const Project& project, const Scope& scope)
{
    CubaseTimeMap map(project.iface);
    std::vector<OnTrack> all;
    for (void* track : scope.wholeSong() ? arrange::allTracks(project.iface) : scope.tracks) {
        arrange::TrackRef t;
        t.object = track;
        const tracks::Kind kind = arrange::kindOfTrack(arrange::eventOfObject(track));
        if ((!arrange::holdsParts(kind) && kind != tracks::Kind::Audio) || !arrange::checkLocks(t, nullptr).ok()) continue;
        const Ref list = arrange::contextFor(project.iface, track);
        if (!list) continue;
        OnTrack on{ track, {} };
        for (void* object : arrange::childrenOf(track)) on.placed.push_back({ object, arrange::spanOf(map, object, list.p), arrange::isLocked(object) });
        all.push_back(std::move(on));
    }
    return all;
}

// Cubase stopped at something: which track that is, when it is one with parts or audio.
Verdict refusedBy(const std::vector<OnTrack>& before, double from)
{
    for (const OnTrack& on : before)
        if (logic::lockedInTheWay(on.placed, from))
            return refuse(CU_ARR_LOCKED, -1, "a locked part or event is in the way on the track \"%s\"", arrange::nameOf(on.track).c_str());
    return refuse(CU_ARR_LOCKED, -1, "something behind the place is locked or being recorded: Cubase does not move the rest without it");
}

// `isLeft(before, after)`: the check of one track, null: all right.
template <class Check> Verdict readBack(const Project& project, const Scope& scope, const std::vector<OnTrack>& before, Check&& check)
{
    const std::vector<OnTrack> after = placedOn(project, scope);
    for (const OnTrack& was : before) {
        const auto now = std::find_if(after.begin(), after.end(), [&](const OnTrack& a) { return a.track == was.track; });
        if (now == after.end() || !check(was.placed, now->placed))
            return refuse(CU_ARR_FAILED, -1, "Cubase did not do it on the track \"%s\"", now == after.end() ? "?" : arrange::nameOf(was.track).c_str());
    }
    return {};
}

// ------------------------------------------------------------------ the three steps a call is made of
double secondsAt(const Project& project, double ppq) { return CubaseTimeMap(project.iface).toSeconds(ppq * kTicks); }

// What holds for the song, before anything is done.
struct Song {
    global::logic::Signatures signatures;
    logic::Meters meters;
    global::logic::Tempo tempo;                          // empty: one fixed tempo, or it is not looked at
};
Verdict readSong(const Project& project, Song& song)
{
    const global::List signatures = global::listOf(project.iface, global::What::Signature), tempo = global::listOf(project.iface, global::What::Tempo);
    if (!signatures || !tempo) return cubaseRefused("give the tempo and the time signatures");
    song.signatures = global::signaturesOf(global::eventsOf(signatures, global::What::Signature));
    song.meters = logic::metersOf(song.signatures);
    if (!arrange::tempoFixed(project.iface)) song.tempo = global::tempoOf(global::eventsOf(tempo, global::What::Tempo));
    return {};
}

// A track with linear time base keeps its seconds, so with the whole song everything behind new time has to go by the seconds the new
// time lasts now. Cubase moves it by those the same quarter notes lasted before, and another tempo written there moves nothing.
// [at, end) is empty; `moved`: the seconds it went by.
Verdict alignLinear(const Project& project, double at, double end, double moved)
{
    const double start = secondsAt(project, at), is = secondsAt(project, end) - start;
    if (std::fabs(is - moved) < 1e-9) return {};
    Scope linear;
    linear.linearOnly = true;
    ProjectEdit step;                                    // in the middle of the empty time, where no border of an event is near
    const double middle = start + std::min(is, moved) / 2;
    const bool done = is > moved ? addInsert(step, project.iface, linear, middle, is - moved) : addRemove(step, project.iface, linear, middle, moved - is);
    if (!done) return cubaseRefused("move the tracks with linear time base with the tempo");
    step.commit(project.iface);
    return {};
}

// `tempo`: of the song before, as in Song.
Verdict putIn(const Project& project, const Scope& scope, const global::logic::Tempo& tempo, double at, double length)
{
    const std::vector<OnTrack> before = placedOn(project, scope);
    const double start = secondsAt(project, at), lasts = secondsAt(project, at + length) - start;
    {
        ProjectEdit step;
        if (!addInsert(step, project.iface, scope, start, lasts)) return refusedBy(before, at);
        step.commit(project.iface);
    }
    if (scope.wholeSong()) {
        if (!tempo.empty()) {
            Song now;
            if (Verdict v = readSong(project, now); !v.ok()) return v;
            if (Verdict v = global::writeAllTempo(project, logic::keepRamp(tempo, now.tempo, at)); !v.ok()) return v;
        }
        if (Verdict v = alignLinear(project, at, at + length, lasts); !v.ok()) return v;
    }
    return readBack(project, scope, before, [&](const auto& was, const auto& now) { return !logic::leftByInsert(was, now, at, scope.wholeSong() ? length : 0); });
}

Verdict takeOut(const Project& project, const Scope& scope, const logic::Span& out)
{
    const std::vector<OnTrack> before = placedOn(project, scope);
    const double start = secondsAt(project, out.start);
    ProjectEdit step;
    if (!addRemove(step, project.iface, scope, start, secondsAt(project, out.end) - start)) return refusedBy(before, out.start);
    step.commit(project.iface);
    return readBack(project, scope, before, [&](const auto& was, const auto& now) { return !logic::leftByRemove(was, now, out, scope.wholeSong()); });
}

// Cubase plays and shows nothing behind the end of the project.
Verdict makeRoom(const Project& project, double end)
{
    if (end <= arrange::projectEndPpq(project.iface) + arrange::kEps) return {};
    ProjectEdit step;
    if (!step) return cubaseRefused("make the project longer");
    addLength(step, project.iface, secondsAt(project, end));
    step.commit(project.iface);
    return arrange::projectEndPpq(project.iface) >= end - logic::kTick ? Verdict{} : cubaseRefused("make the project longer");
}
double lastEnd(const Project& project, const Scope& scope)
{
    double last = 0;
    for (const OnTrack& on : placedOn(project, scope))
        for (const logic::Placed& p : on.placed) last = std::max(last, p.span.end);
    return last;
}

// The tempo of the source from `at` on, before the copy itself: Cubase cuts what it lays there by the tempo that is there. `empty`: the
// time there was just put in, and what is behind it stays with its bars.
Verdict bringTempo(const Project& project, const global::logic::Tempo& old, const logic::Span& source, double at, bool empty)
{
    const double end = at + source.end - source.start, lasted = secondsAt(project, end) - secondsAt(project, at);
    CuGlbWritten written{};
    Song now;
    if (Verdict v = readSong(project, now); !v.ok()) return v;
    if (Verdict v = global::writeAllTempo(project, logic::apart(now.tempo)); !v.ok()) return v;
    if (Verdict v = global::writeTempo(project, at, end, logic::tempoOfCopy(logic::apart(old), source, at), global::logic::After::Keep, written); !v.ok()) return v;
    return empty ? alignLinear(project, at, end, lasted) : Verdict{};
}

// ------------------------------------------------------------------ the service
int svcTimeInsert(const CuHost* self, double atPpq, double lengthPpq, const CuTrack* tracks, int count)
{
    return editing(self, [&](const Project& project, Edit&) -> Verdict {
        Scope scope;
        Song song;
        global::logic::Signatures signatures;
        const double at = std::max(0.0, atPpq);
        if (Verdict v = logic::checkPlace(atPpq, lengthPpq, arrange::projectEndPpq(project.iface)); !v.ok()) return v;
        if (Verdict v = findScope(tracks, count, scope); !v.ok()) return v;
        if (Verdict v = readSong(project, song); !v.ok()) return v;
        if (scope.wholeSong())
            if (Verdict v = logic::signaturesOf(logic::metersAfterInsert(song.meters, at, lengthPpq), signatures); !v.ok()) return v;
        if (Verdict v = putIn(project, scope, song.tempo, at, lengthPpq); !v.ok()) return v;
        if (scope.wholeSong())
            if (Verdict v = global::writeAllSignatures(project, signatures); !v.ok()) return v;
        return makeRoom(project, lastEnd(project, scope));
    });
}

int svcTimeRemove(const CuHost* self, double fromPpq, double toPpq, const CuTrack* tracks, int count)
{
    return editing(self, [&](const Project& project, Edit&) -> Verdict {
        Scope scope;
        Song song;
        global::logic::Signatures signatures;
        const logic::Span out{ std::max(0.0, fromPpq), toPpq };
        if (Verdict v = logic::checkStretch({ fromPpq, toPpq }, arrange::projectEndPpq(project.iface)); !v.ok()) return v;
        if (Verdict v = findScope(tracks, count, scope); !v.ok()) return v;
        if (Verdict v = readSong(project, song); !v.ok()) return v;
        if (scope.wholeSong())
            if (Verdict v = logic::signaturesOf(logic::metersAfterRemove(song.meters, out), signatures); !v.ok()) return v;
        if (Verdict v = takeOut(project, scope, out); !v.ok()) return v;
        return scope.wholeSong() ? global::writeAllSignatures(project, signatures) : Verdict{};
    });
}

int svcTimeCopy(const CuHost* self, double fromPpq, double toPpq, double atPpq, int how, const CuTrack* tracks, int count)
{
    return editing(self, [&](const Project& project, Edit&) -> Verdict {
        Scope scope;
        Song song;
        global::logic::Signatures signatures;
        const logic::Span source{ std::max(0.0, fromPpq), toPpq };
        const double projectEnd = arrange::projectEndPpq(project.iface), length = toPpq - source.start, at = std::max(0.0, atPpq);
        const bool insert = how == CU_TIME_INSERT;
        if (!insert && how != CU_TIME_OVER) return refuse(CU_ARR_BAD_ARG, -1, "%d is no CuTimeHow", how);
        if (Verdict v = logic::checkStretch({ fromPpq, toPpq }, projectEnd); !v.ok()) return v;
        if (Verdict v = logic::checkPlace(atPpq, length, projectEnd); !v.ok()) return v;
        if (Verdict v = findScope(tracks, count, scope); !v.ok()) return v;
        if (Verdict v = readSong(project, song); !v.ok()) return v;
        if (scope.wholeSong()) {
            const logic::Meters below = insert ? logic::metersAfterInsert(song.meters, at, length) : song.meters;
            if (Verdict v = logic::signaturesOf(logic::metersAfterCopy(song.meters, below, source, at, insert ? projectEnd + length : projectEnd), signatures); !v.ok()) return v;
        }

        // Taken first: what is put in may lie in the middle of it. Cubase's own Paste Time puts the time in track by track, into the
        // active versions only and past a refusal, so that is a step before.
        const std::vector<OnTrack> were = placedOn(project, scope);
        Stretch stretch;
        if (!stretch.take(project.iface, scope, secondsAt(project, source.start), secondsAt(project, source.end))) return cubaseRefused("copy the stretch");
        if (insert)
            if (Verdict v = putIn(project, scope, song.tempo, at, length); !v.ok()) return v;
        if (Verdict v = makeRoom(project, at + length); !v.ok()) return v;
        global::logic::Tempo tempo;
        if (scope.wholeSong() && !song.tempo.empty()) {
            Song now;
            if (Verdict v = bringTempo(project, song.tempo, source, at, insert); !v.ok()) return v;
            if (Verdict v = readSong(project, now); !v.ok()) return v;
            tempo = now.tempo;
        }
        ProjectEdit step;
        if (!stretch.layOver(step, project.iface, secondsAt(project, at))) return cubaseRefused("put the copy there");
        const std::vector<OnTrack> before = placedOn(project, scope);
        step.commit(project.iface);
        if (!tempo.empty())
            if (Verdict v = global::writeAllTempo(project, tempo); !v.ok()) return v;
        if (scope.wholeSong())
            if (Verdict v = global::writeAllSignatures(project, signatures); !v.ok()) return v;
        const std::vector<OnTrack> after = placedOn(project, scope);
        for (const OnTrack& was : were) {
            const auto on = [&](const std::vector<OnTrack>& all) { return std::find_if(all.begin(), all.end(), [&](const OnTrack& a) { return a.track == was.track; }); };
            const auto then = on(before), now = on(after);
            if (then == before.end() || now == after.end()) return refuse(CU_ARR_FAILED, -1, "a track is gone after the copy");
            if (const logic::Placed* left = logic::leftByCopy(was.placed, then->placed, now->placed, source, at, scope.wholeSong()))
                return refuse(CU_ARR_FAILED, -1, "Cubase did not copy all of what starts at %.3f on the track \"%s\"", left->span.start, arrange::nameOf(was.track).c_str());
        }
        return makeRoom(project, std::max(at + length, lastEnd(project, scope)));       // the end is kept in seconds, and the tempo may be another
    });
}

const CuTimeApi kApi = { CU_TIME_API_VERSION, sizeof(CuTimeApi), 0, 0, svcTimeInsert, svcTimeRemove, svcTimeCopy };

const void* initTime(std::string& why)
{
    if (!sym::trusted()) { why = "symbol map not trusted"; return nullptr; }
    return arrange::resolveHost(why) && automation::resolveHost(why) && global::resolveHost(why) && resolveHost(why) ? &kApi : nullptr;
}

} // namespace
} // namespace cucu::service::time

namespace cucu::service {

extern const Desc kTimeService = {
    CU_SVC_TIME_NAME, CU_TIME_API_VERSION, true, time::initTime, nullptr, nullptr, nullptr, nullptr,
};

} // namespace cucu::service
