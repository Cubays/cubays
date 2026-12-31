// cubays.exp.audio: the functions that edit, inside the edit of cubays.exp.arrange the mod has open. Each one checks first, then
// writes and reads back: a refusal takes the whole edit back.
#include <algorithm>
#include <map>
#include "log.h"
#include "service_abi_logic.h"
#include "service_arrange_edit_internal.h"
#include "service_audio_internal.h"
#include "undo_logic.h"

namespace cucu::service::audio {

using arrange::cubaseRefused;
using arrange::editing;
using arrange::g_arr;
using Edit = arrange::Edits::Edit;

namespace {

constexpr size_t kMaxText = 4096;       // bytes of a name, as in cubays.exp.arrange

// An event an edit may touch: on the track itself, nothing locked.
Verdict findOpenEvent(CuAudioEventId id, Place& at, int item = -1)
{
    if (Verdict v = findEvent(id, at); !v.ok()) return refuse(v.status, item, "%s", v.text.c_str());
    if (at.part) return refuse(CU_AUDIO_IN_PART, item, "the event is in an audio part: only read in this version");
    if (arrange::isLocked(at.track.object)) return refuse(CU_ARR_LOCKED, item, "the track is locked or frozen");
    if (arrange::isLocked(at.object)) return refuse(CU_ARR_LOCKED, item, "the event is locked");
    return {};
}

} // namespace

// One that is no part, for what a part does not have.
Verdict findSoundEvent(CuAudioEventId id, Place& at)
{
    if (Verdict v = findOpenEvent(id, at); !v.ok()) return v;
    return kindOf(at.object) == CU_AUDIO_EVENT ? Verdict{} : refuse(CU_ARR_WRONG_KIND, -1, "not possible with an audio part");
}

namespace {

Verdict checkInside(double start, double end, double projectEnd, int item = -1)
{
    if (start >= -logic::kSameSeconds && end <= projectEnd + logic::kSameSeconds) return {};
    return refuse(CU_ARR_OUT_OF_RANGE, item, "the event would not be inside the project");
}

bool positionOk(double ppq) { return std::isfinite(ppq) && std::fabs(ppq) <= arrange::kMaxPpq; }

bool isInBars(void* object)
{
    void* const clip = kindOf(object) == CU_AUDIO_EVENT ? clipOf(object) : nullptr;
    return clip ? inMusicalMode(clip) : kindOf(object) == CU_AUDIO_PART;
}

// Before it is written: whether it is inside the project from `start` on. `c`: of the track it is on now, whose time base says what a
// part keeps, on the track it goes to as well.
Verdict checkFits(void* object, const Context& c, CubaseTimeMap& map, double start, const logic::Length& length, double projectEnd, int item = -1)
{
    const bool bars = isInBars(object) && (kindOf(object) == CU_AUDIO_EVENT || !isLinear(c));
    return checkInside(start, logic::endFrom(map, start, length, bars), projectEnd, item);
}

// Once it is written: the start as it was asked for, the length as it was, inside the project.
bool isAt(void* object, const Context& c, CubaseTimeMap& map, double start, const logic::Length& length, double projectEnd)
{
    const double is = startSeconds(object, c), end = endSeconds(object, c);
    return logic::sameSeconds(is, start) && logic::keepsLength(logic::lengthOf(map, is, end), length, isInBars(object)) && checkInside(is, end, projectEnd).ok();
}

// An audio track an edit may write to.
Verdict findOpenTrack(CuTrack track, TrackRef& to)
{
    if (Verdict v = findAudioTrack(track, to); !v.ok()) return v;
    return arrange::isLocked(to.object) ? refuse(CU_ARR_LOCKED, -1, "the track is locked or frozen") : Verdict{};
}

// A copy of `source`, which lasts `lasts` where it is, on the track of `from`, as a step of its own. onTop: above all that is on the track, else in the place in the stack `source` has.
Verdict insertCopy(const Project& project, Edit& e, void* source, const Context& from, const TrackRef& to, const Context& list, double start, const logic::Length& lasts, bool onTop, void*& made,
                   bool shared = false)
{
    CubaseTimeMap map(project.iface);
    const double projectEnd = arrange::projectEndSeconds(project.iface);
    if (Verdict v = checkFits(source, from, map, start, lasts, projectEnd); !v.ok()) return v;
    Ref copy = copyOf(source, list, start, shared);
    made = copy.p;
    if (made && onTop && !list.putOnTop(made)) return cubaseRefused("put the copy on top");
    EventEdit step(project.iface, list);
    if (!made || !step || !step.insert(copy)) return cubaseRefused("copy the event");
    step.commit();
    if (!arrange::isChild(to.object, made)) return cubaseRefused("add the copy to the track");
    if (!isAt(made, list, map, start, lasts, projectEnd)) return cubaseRefused("keep the place and the length of the copy");
    g_arr.ids.setHint(arrange::idOfNew(e, made), to.handle);
    return {};
}

Verdict copyTo(const Project& project, Edit& e, const Place& at, CuTrack track, double startPpq, CuAudioEventId* out)
{
    TrackRef to;
    if (!positionOk(startPpq)) return refuse(CU_ARR_BAD_ARG, -1, "the position is not a number, or no project has it");
    if (Verdict v = findOpenTrack(track, to); !v.ok()) return v;
    const Context from(project.iface, at.track.object), list(project.iface, to.object);
    if (!from || !list) return cubaseRefused("open the track");
    CubaseTimeMap map(project.iface);
    const logic::Length lasts = logic::lengthOf(map, startSeconds(at.object, from), endSeconds(at.object, from));
    void* made = nullptr;
    if (Verdict v = insertCopy(project, e, at.object, from, to, list, map.toSeconds(startPpq * arrange::kTicks), lasts, true, made); !v.ok()) return v;
    *out = arrange::giveId(made);
    return {};
}

Verdict change(const Project& project, const Place& at, const CuAudioChange& want, const std::u16string& name)
{
    constexpr uint32_t kOfPart = CU_AUDIO_START | CU_AUDIO_END | CU_AUDIO_MUTE | CU_AUDIO_NAME;
    const auto has = [&](uint32_t field) { return (want.fields & field) != 0; };
    const bool sound = kindOf(at.object) == CU_AUDIO_EVENT, edges = has(CU_AUDIO_START | CU_AUDIO_END);
    if (!sound && (want.fields & ~kOfPart)) return refuse(CU_ARR_WRONG_KIND, -1, "an audio part has no volume, fades or pitch");
    const Context c(project.iface, at.track.object);
    if (!c) return cubaseRefused("open the track");
    CubaseTimeMap map(project.iface);
    const auto seconds = [&](double ppq) { return map.toSeconds(ppq * arrange::kTicks); };
    const auto ppq = [&](double s) { return map.toTicks(s) / arrange::kTicks; };
    const double projectEnd = arrange::projectEndSeconds(project.iface);
    if ((has(CU_AUDIO_START) && !positionOk(want.startPpq)) || (has(CU_AUDIO_END) && !positionOk(want.endPpq)))
        return refuse(CU_ARR_BAD_ARG, -1, "a position is not a number, or no project has it");

    logic::Event now;
    if (sound) now = readEvent(at.object, c);
    else { now.start = startSeconds(at.object, c); now.end = endSeconds(at.object, c); now.offset = offsetSeconds(at.object, c); }
    logic::Event then = now;
    if (edges) {
        const double start = has(CU_AUDIO_START) ? seconds(want.startPpq) : now.start, end = has(CU_AUDIO_END) ? seconds(want.endPpq) : now.end;
        if (sound && inMusicalMode(clipOf(at.object))) return refuse(CU_AUDIO_MUSICAL_MODE, -1, "the clip is in Musical Mode");
        if (sound) {
            if (Verdict v = logic::trimmed(then, start, end, projectEnd); !v.ok()) return v;
        } else {
            if (end - start < logic::kMinSeconds) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the end is not after the start");
            if (Verdict v = checkInside(start, end, projectEnd); !v.ok()) return v;
            then.offset += start - then.start;              // what is in it stays where it is; a part can start before that
            then.start = start;
            then.end = end;
        }
    }
    const bool inPpq = has(CU_AUDIO_FADES_PPQ);
    if ((has(CU_AUDIO_FADE_IN) && !std::isfinite(want.fadeIn)) || (has(CU_AUDIO_FADE_OUT) && !std::isfinite(want.fadeOut)))
        return refuse(CU_ARR_BAD_ARG, -1, "the length of a fade is not a number");
    if ((has(CU_AUDIO_FADE_IN) && now.crossfadedIn) || (has(CU_AUDIO_FADE_OUT) && now.crossfadedOut))
        return refuse(CU_AUDIO_IN_CROSSFADE, -1, "the fade belongs to a crossfade: it is as long as the two events overlap");
    if (has(CU_AUDIO_FADE_IN)) then.fadeIn = inPpq ? seconds(ppq(then.start) + want.fadeIn) - then.start : want.fadeIn;
    if (has(CU_AUDIO_FADE_OUT)) then.fadeOut = inPpq ? then.end - seconds(ppq(then.end) - want.fadeOut) : want.fadeOut;
    if (has(CU_AUDIO_FADE_IN | CU_AUDIO_FADE_OUT))
        if (Verdict v = logic::checkFades(then.fadeIn, then.fadeOut, then.length()); !v.ok()) return v;
    if (has(CU_AUDIO_GAIN))
        if (Verdict v = logic::newGain(then.gain, want.gainDb, has(CU_AUDIO_GAIN_BY)); !v.ok()) return v;
    if (has(CU_AUDIO_PITCH))
        if (Verdict v = logic::newPitch(then.pitch, want.semitones, has(CU_AUDIO_PITCH_BY)); !v.ok()) return v;

    // Each edge alone, as a drag of it does: a crossfade at the other one stays. A step counts from the event as it is when it is made,
    // and no step may leave it without a length.
    const bool endFirst = then.start >= now.end;
    for (const bool ofEnd : { endFirst, !endFirst }) {
        if (ofEnd ? then.end == now.end : then.start == now.start) continue;
        EventEdit step(project.iface, c);
        if (!step) return cubaseRefused("trim the event");
        if (!ofEnd) step.trimStart(at.object, then.start);
        else if (!step.setEnd(at.object, then.end)) return cubaseRefused("trim the event");
        step.commit();
    }
    EventEdit step(project.iface, c);
    if (!step) return cubaseRefused("change the event");
    if (sound) {
        // Cubase keeps a fade in the unit of the track, where the same number can be another time: written again with the edges.
        // The ones of a crossfade are Cubase's.
        if ((then.fadeIn != now.fadeIn || edges) && !now.crossfadedIn && !step.setFadeIn(at.object, then.fadeIn)) return cubaseRefused("fade the event in");
        if ((then.fadeOut != now.fadeOut || edges) && !now.crossfadedOut && !step.setFadeOut(at.object, then.fadeOut)) return cubaseRefused("fade the event out");
        if (then.gain != now.gain && !step.setGain(at.object, then.gain)) return cubaseRefused("change the volume of the event");
        if (then.pitch != now.pitch) step.setPitch(at.object, then.pitch);
    }
    if (has(CU_AUDIO_NAME) && !(sound ? step.setOwnName(at.object, name) : step.setPartName(at.object, name))) return cubaseRefused("rename the event");
    if (has(CU_AUDIO_MUTE) && arrange::isMuted(at.object) != (want.muted != 0) && !step.setMuted(at.object, want.muted != 0)) return cubaseRefused("mute the event");
    step.commit();

    if (sound) {
        if (const char* what = logic::difference(readEvent(at.object, c), then)) {
            CU_LOGW("cubays.exp.audio: the %s reads back differently", what);
            return refuse(CU_ARR_FAILED, -1, "Cubase did not keep the %s of the event", what);
        }
    } else if (!logic::sameSeconds(startSeconds(at.object, c), then.start) || !logic::sameSeconds(endSeconds(at.object, c), then.end) ||
               !logic::sameSeconds(offsetSeconds(at.object, c), then.offset)) {
        return cubaseRefused("keep the new edges of the part");
    }
    if (has(CU_AUDIO_NAME) && (sound ? ownName(at.object) : arrange::nameOf(at.object)) != want.nameUtf8) return cubaseRefused("give the event this name");
    if (has(CU_AUDIO_MUTE) && arrange::isMuted(at.object) != (want.muted != 0)) return cubaseRefused("mute the event");
    return {};
}

} // namespace

int editCut(const CuHost* self, CuAudioEventId event, double ppq, CuAudioEventId* beforeOut, CuAudioEventId* afterOut)
{
    if (beforeOut) *beforeOut = 0;
    if (afterOut) *afterOut = 0;
    return editing(self, [&](const Project& project, Edit& e) -> Verdict {
        Place at;
        if (Verdict v = arrange::canCut(); !v.ok()) return v;
        if (!positionOk(ppq)) return refuse(CU_ARR_BAD_ARG, -1, "the position is not a number, or no project has it");
        if (Verdict v = findOpenEvent(event, at); !v.ok()) return v;
        const Context c(project.iface, at.track.object);
        if (!c) return cubaseRefused("open the track");
        CubaseTimeMap map(project.iface);
        const double seconds = map.toSeconds(ppq * arrange::kTicks);
        const bool sound = kindOf(at.object) == CU_AUDIO_EVENT;
        logic::Event is;
        is.start = startSeconds(at.object, c);
        is.end = endSeconds(at.object, c);
        double before = 0, after = 0;
        if (sound) {
            // Cubase loses one side of a cut inside of a crossfade.
            if (void* other = crossfadedBefore(at.object)) before = std::max(0.0, endSeconds(other, c) - is.start);
            if (void* other = crossfadedAfter(at.object)) after = std::max(0.0, is.end - startSeconds(other, c));
        }
        if (Verdict v = logic::checkCut(is, seconds, before, after); !v.ok()) return v;

        const std::vector<void*> was = eventsOf(at.track.object, c);
        EventEdit step(project.iface, c);
        if (!step) return cubaseRefused("cut the event");
        step.cut(at.object, seconds);
        step.commit();
        void *left = nullptr, *right = nullptr;
        const std::vector<void*> now = eventsOf(at.track.object, c);
        for (void* object : now) {
            if (std::find(was.begin(), was.end(), object) != was.end()) continue;
            const double start = startSeconds(object, c), end = endSeconds(object, c);
            if (logic::sameSeconds(start, is.start) && logic::sameSeconds(end, seconds)) left = object;
            if (logic::sameSeconds(start, seconds) && logic::sameSeconds(end, is.end)) right = object;
        }
        if (!left || !right || now.size() != was.size() + 1) return cubaseRefused("cut the event");
        const uint64_t ids[] = { arrange::idOfNew(e, left), arrange::idOfNew(e, right) };
        for (uint64_t id : ids) g_arr.ids.setHint(id, at.track.handle);
        if (beforeOut) *beforeOut = ids[0];
        if (afterOut) *afterOut = ids[1];
        return {};
    });
}

int editMove(const CuHost* self, const CuAudioEventId* events, int count, double byPpq)
{
    return editing(self, [&](const Project& project, Edit&) -> Verdict {
        if (count < 0 || count > CU_AUDIO_EVENTS_MAX || (count && !events)) return refuse(CU_ARR_BAD_ARG, -1, "one call takes 0 to %d events", CU_AUDIO_EVENTS_MAX);
        if (!positionOk(byPpq)) return refuse(CU_ARR_BAD_ARG, -1, "the distance is not a number, or no project is that long");
        if (const int twice = arrange::firstDuplicate({ events, events + count }); twice >= 0) return refuse(CU_ARR_BAD_ARG, twice, "the same event is named twice");
        struct Move { void* object; double start; logic::Length length; };
        std::map<void*, std::vector<Move>> onTrack;              // one list each
        CubaseTimeMap map(project.iface);
        const double projectEnd = arrange::projectEndSeconds(project.iface);
        for (int i = 0; i < count; ++i) {
            Place at;
            if (Verdict v = findOpenEvent(events[i], at, i); !v.ok()) return v;
            const Context c(project.iface, at.track.object);
            if (!c) return cubaseRefused("open the track", i);
            const double was = startSeconds(at.object, c);
            const logic::Length length = logic::lengthOf(map, was, endSeconds(at.object, c));
            const double to = map.toTicks(was) / arrange::kTicks + byPpq;
            if (to < -arrange::kEps) return refuse(CU_ARR_OUT_OF_RANGE, i, "the event would start before the project");
            const double start = map.toSeconds(std::max(0.0, to) * arrange::kTicks);
            if (Verdict v = checkFits(at.object, c, map, start, length, projectEnd, i); !v.ok()) return v;
            onTrack[at.track.object].push_back({ at.object, start, length });
        }
        if (byPpq == 0) return {};
        for (const auto& [track, moves] : onTrack) {
            const Context c(project.iface, track);
            EventEdit step(project.iface, c);
            if (!step) return cubaseRefused("open the track");
            for (const Move& m : moves)
                if (!step.setStart(m.object, m.start)) return cubaseRefused("move the event");
            step.commit();
            for (const Move& m : moves)
                if (!isAt(m.object, c, map, m.start, m.length, projectEnd)) return cubaseRefused("keep the new place of the event");
        }
        return {};
    });
}

int editCopy(const CuHost* self, CuAudioEventId event, CuTrack track, double startPpq, CuAudioEventId* out)
{
    if (out) *out = 0;
    return editing(self, [&](const Project& project, Edit& e) -> Verdict {
        Place at;
        if (!out) return refuse(CU_ARR_BAD_ARG, -1, "no place for the copy");
        if (Verdict v = findEvent(event, at); !v.ok()) return v;
        if (at.part) return refuse(CU_AUDIO_IN_PART, -1, "the event is in an audio part: only read in this version");
        return copyTo(project, e, at, track, startPpq, out);
    });
}

int editToTrack(const CuHost* self, CuAudioEventId event, CuTrack track, double startPpq, CuAudioEventId* out)
{
    if (out) *out = 0;
    return editing(self, [&](const Project& project, Edit& e) -> Verdict {
        Place at;
        CuAudioEventId made = 0;
        if (Verdict v = findOpenEvent(event, at); !v.ok()) return v;
        if (Verdict v = copyTo(project, e, at, track, startPpq, &made); !v.ok()) return v;
        const Context c(project.iface, at.track.object);
        EventEdit step(project.iface, c);
        if (!step || !step.remove(at.object)) return cubaseRefused("take the event off its track");
        step.commit();
        if (arrange::isChild(at.track.object, at.object)) return cubaseRefused("take the event off its track");
        if (out) *out = made;
        return {};
    });
}

int editDelete(const CuHost* self, const CuAudioEventId* events, int count)
{
    return editing(self, [&](const Project& project, Edit&) -> Verdict {
        if (count < 0 || count > CU_AUDIO_EVENTS_MAX || (count && !events)) return refuse(CU_ARR_BAD_ARG, -1, "one call takes 0 to %d events", CU_AUDIO_EVENTS_MAX);
        if (const int twice = arrange::firstDuplicate({ events, events + count }); twice >= 0) return refuse(CU_ARR_BAD_ARG, twice, "the same event is named twice");
        std::map<void*, std::vector<void*>> onTrack;
        for (int i = 0; i < count; ++i) {
            Place at;
            if (Verdict v = findOpenEvent(events[i], at, i); !v.ok()) return v;
            onTrack[at.track.object].push_back(at.object);
        }
        for (const auto& [track, objects] : onTrack) {
            const Context c(project.iface, track);
            EventEdit step(project.iface, c);
            if (!step) return cubaseRefused("open the track");
            for (void* object : objects)
                if (!step.remove(object)) return cubaseRefused("delete the event");
            step.commit();
            const std::vector<void*> left = arrange::childrenOf(track);
            for (void* object : objects)
                if (std::find(left.begin(), left.end(), object) != left.end()) return cubaseRefused("delete the event");
        }
        return {};
    });
}

int editChange(const CuHost* self, CuAudioEventId event, const CuAudioChange* wanted)
{
    return editing(self, [&](const Project& project, Edit&) -> Verdict {
        constexpr uint32_t kAll = CU_AUDIO_START | CU_AUDIO_END | CU_AUDIO_GAIN | CU_AUDIO_FADE_IN | CU_AUDIO_FADE_OUT | CU_AUDIO_PITCH | CU_AUDIO_MUTE |
                                  CU_AUDIO_NAME | CU_AUDIO_GAIN_BY | CU_AUDIO_PITCH_BY | CU_AUDIO_FADES_PPQ;
        CuAudioChange want{};
        std::u16string name;
        Place at;
        if (!abi::copyIn(wanted, sizeof(CuAudioChange), want)) return refuse(CU_ARR_BAD_ARG, -1, "nothing to change");
        if (want.fields & ~kAll) return refuse(CU_ARR_BAD_ARG, -1, "unknown fields 0x%x", want.fields & ~kAll);
        if ((want.fields & CU_AUDIO_NAME) && (!want.nameUtf8 || !undologic::utf8ToUtf16(want.nameUtf8, kMaxText, name))) return refuse(CU_ARR_BAD_ARG, -1, "the name is not UTF-8");
        if (Verdict v = findOpenEvent(event, at); !v.ok()) return v;
        return change(project, at, want, name);
    });
}

int editCrossfade(const CuHost* self, CuAudioEventId firstId, CuAudioEventId secondId, int on)
{
    return editing(self, [&](const Project& project, Edit&) -> Verdict {
        Place first, second;
        if (on != 0 && on != 1) return refuse(CU_ARR_BAD_ARG, -1, "on is 0 or 1");
        if (Verdict v = findSoundEvent(firstId, first); !v.ok()) return v;
        if (Verdict v = findSoundEvent(secondId, second); !v.ok()) return v;
        if (first.object == second.object || first.track.object != second.track.object) return refuse(CU_ARR_BAD_ARG, -1, "a crossfade needs two events of one track");
        const Context c(project.iface, first.track.object);
        if (!c) return cubaseRefused("open the track");
        if (!on) {
            if (crossfadedAfter(first.object) != second.object) return {};
            EventEdit step(project.iface, c);
            if (!step || !step.setCrossfade(first.object, nullptr)) return cubaseRefused("take the crossfade away");
            step.commit();
            return crossfadedAfter(first.object) ? cubaseRefused("take the crossfade away") : Verdict{};
        }
        double overlap = 0;
        if (Verdict v = logic::overlapOf(readEvent(first.object, c), readEvent(second.object, c), overlap); !v.ok()) return v;
        EventEdit fades(project.iface, c);
        if (!fades || !fades.setFadeOut(first.object, overlap) || !fades.setFadeIn(second.object, overlap)) return cubaseRefused("fade the events");
        fades.commit();
        EventEdit step(project.iface, c);
        if (!step || !step.setCrossfade(first.object, second.object)) return cubaseRefused("crossfade the events");
        step.commit();
        if (crossfadedAfter(first.object) != second.object || crossfadedBefore(second.object) != first.object) return cubaseRefused("crossfade the events");
        if (!logic::sameSeconds(readEvent(first.object, c).fadeOut, overlap) || !logic::sameSeconds(readEvent(second.object, c).fadeIn, overlap))
            return cubaseRefused("keep the length of the crossfade");
        return {};
    });
}

int editStretch(const CuHost* self, CuAudioEventId event, int how, double value)
{
    return editing(self, [&](const Project& project, Edit&) -> Verdict {
        Place at;
        if (how < CU_AUDIO_STRETCH_BY || how > CU_AUDIO_STRETCH_LENGTH) return refuse(CU_ARR_BAD_ARG, -1, "how is not a CuAudioStretch");
        if (!(value > 0) || !positionOk(value)) return refuse(CU_ARR_OUT_OF_RANGE, -1, "a stretch and a length are above 0");
        if (Verdict v = findSoundEvent(event, at); !v.ok()) return v;
        if (inMusicalMode(clipOf(at.object))) return refuse(CU_AUDIO_MUSICAL_MODE, -1, "the clip is in Musical Mode: Cubase itself stretches it to the tempo");
        const Context c(project.iface, at.track.object);
        if (!c) return cubaseRefused("open the track");
        const logic::Event now = readEvent(at.object, c);
        double wanted = value;
        if (how == CU_AUDIO_STRETCH_BY) wanted = now.stretch * value;
        if (how == CU_AUDIO_STRETCH_LENGTH) {
            CubaseTimeMap map(project.iface);
            wanted = now.stretch * (map.toSeconds(map.toTicks(now.start) + value * arrange::kTicks) - now.start) / now.length();
        }
        logic::Event then = now;
        if (Verdict v = logic::stretched(then, wanted, arrange::projectEndSeconds(project.iface)); !v.ok()) return v;
        if (logic::sameFactor(then.stretch, now.stretch)) return {};

        EventEdit step(project.iface, c);
        if (!step) return cubaseRefused("stretch the event");
        step.setStretch(at.object, then.stretch);
        if (!step.setEnd(at.object, then.end) || !step.setOffset(at.object, then.offset)) return cubaseRefused("stretch the event");
        step.scaleSnapPoint(at.object, then.stretch / now.stretch);
        step.commit();
        EventEdit fades(project.iface, c);
        if (!fades || (!now.crossfadedIn && !fades.setFadeIn(at.object, then.fadeIn)) || (!now.crossfadedOut && !fades.setFadeOut(at.object, then.fadeOut))) return cubaseRefused("keep the fades of the event");
        fades.commit();
        if (const char* what = logic::difference(readEvent(at.object, c), then)) return refuse(CU_ARR_FAILED, -1, "Cubase did not keep the %s of the event", what);
        return {};
    });
}

// ------------------------------------------------------------------ bringing an event back
// The copy holds its clip. For Cubase only an event in the project uses a clip, so meanwhile it can be taken out of the Pool as
// unused; Cubase puts it in again with the event, as it does when it undoes a deletion.
int keepEvent(const CuHost* self, CuAudioEventId event, CuAudioKept* out)
{
    std::string mod;
    if (out) *out = 0;
    if (!out || !arrange::caller(self, mod)) return CU_ARR_BAD_ARG;
    return arrange::reading("eventKeep", [&](const Project& project) -> int {
        Place at;
        if (Verdict v = findEvent(event, at); !v.ok()) return v.status;
        if (at.part) return CU_AUDIO_IN_PART;
        const Context c(project.iface, at.track.object);
        if (!c) return CU_ARR_FAILED;
        CubaseTimeMap map(project.iface);
        const double start = startSeconds(at.object, c), end = endSeconds(at.object, c);
        Ref copy = copyOf(at.object, c, start);
        if (!copy) return CU_ARR_FAILED;
        *out = arrange::keep({ mod, std::move(copy), event, 0, { map.toTicks(start) / arrange::kTicks, map.toTicks(end) / arrange::kTicks }, { start, end } });
        return CU_ARR_OK;
    });
}

int editRestore(const CuHost* self, CuAudioKept kept, CuTrack track, CuAudioEventId* out)
{
    if (out) *out = 0;
    return editing(self, [&](const Project& project, Edit& e) -> Verdict {
        std::string mod;
        TrackRef to;
        Place there;
        if (!out) return refuse(CU_ARR_BAD_ARG, -1, "no place for the event");
        arrange::Kept* const k = arrange::caller(self, mod) ? arrange::keptOf(mod, kept) : nullptr;
        if (!k || !kindOf(k->object.p)) return refuse(CU_ARR_GONE, -1, "this event is not kept any more");
        if (findEvent(k->of, there).ok() || (k->written && findEvent(k->written, there).ok())) return refuse(CU_AUDIO_STILL_THERE, -1, "the event is in the project");
        if (Verdict v = findOpenTrack(track, to); !v.ok()) return v;
        const Context list(project.iface, to.object);
        if (!list) return cubaseRefused("open the track");
        CubaseTimeMap map(project.iface);
        void* const source = k->object.p;
        const logic::Range read{ startSeconds(source, list), endSeconds(source, list) };
        double start = 0;
        if (!logic::placeOfKept(read, { k->seconds.start, k->seconds.end }, { map.toSeconds(k->ppq.start * arrange::kTicks), map.toSeconds(k->ppq.end * arrange::kTicks) }, start))
            return refuse(CU_ARR_FAILED, -1, "the track has another time base than the event was made for");
        void* made = nullptr;                                        // the kept one stays: this edit can be undone and made again
        if (Verdict v = insertCopy(project, e, source, list, to, list, start, logic::lengthOf(map, read.start, read.end), false, made); !v.ok()) return v;
        if (kindOf(made) == CU_AUDIO_EVENT) {
            logic::Event should = readEvent(source, list);
            should.start += start - read.start;
            should.end += start - read.start;
            if (const char* what = logic::difference(readEvent(made, list), should)) return refuse(CU_ARR_FAILED, -1, "Cubase did not keep the %s of the event", what);
        } else if (arrange::childrenOf(made).size() != arrange::childrenOf(source).size()) {
            return cubaseRefused("write every event of the part again");
        }
        *out = k->written = arrange::giveId(made);
        return {};
    });
}

int editGlue(const CuHost* self, const CuAudioEventId* events, int count, CuAudioEventId* out)
{
    if (out) *out = 0;
    return editing(self, [&](const Project& project, Edit& e) -> Verdict {
        if (!events || count < 2 || count > CU_ARR_PIECES_MAX) return refuse(CU_ARR_BAD_ARG, -1, "one call takes 2 to %d events", CU_ARR_PIECES_MAX);
        if (const int twice = arrange::firstDuplicate({ events, events + count }); twice >= 0) return refuse(CU_ARR_BAD_ARG, twice, "the same event is named twice");
        std::vector<void*> objects;
        TrackRef track;
        for (int i = 0; i < count; ++i) {
            Place at;
            if (Verdict v = findOpenEvent(events[i], at, i); !v.ok()) return v;
            if (i && at.track.object != track.object) return refuse(CU_ARR_WRONG_KIND, i, "the event is on another track");
            track = at.track;
            objects.push_back(at.object);
        }
        void* made = nullptr;
        if (Verdict v = arrange::glue(project, track.object, std::move(objects), made); !v.ok()) return v;
        const uint64_t id = arrange::idOfNew(e, made);
        g_arr.ids.setHint(id, track.handle);
        if (out) *out = id;
        return {};
    });
}

int editRepeat(const CuHost* self, CuAudioEventId event, int times, double everyPpq, int shared, CuAudioEventId* idsOut)
{
    if (idsOut && times > 0 && times <= CU_ARR_PIECES_MAX) std::fill_n(idsOut, times, CuAudioEventId{});
    return editing(self, [&](const Project& project, Edit& e) -> Verdict {
        Place at;
        if (times < 1 || times > CU_ARR_PIECES_MAX) return refuse(CU_ARR_BAD_ARG, -1, "%d copies: one call makes 1 to %d", times, CU_ARR_PIECES_MAX);
        if (!positionOk(everyPpq) || everyPpq < 0) return refuse(CU_ARR_BAD_ARG, -1, "the distance between the copies is below 0, or no number");
        if (Verdict v = findEvent(event, at); !v.ok()) return v;
        if (at.part) return refuse(CU_AUDIO_IN_PART, -1, "the event is in an audio part: only read in this version");
        if (arrange::isLocked(at.track.object)) return refuse(CU_ARR_LOCKED, -1, "the track is locked or frozen");
        const Context c(project.iface, at.track.object);
        if (!c) return cubaseRefused("open the track");
        CubaseTimeMap map(project.iface);
        const double start = startSeconds(at.object, c), end = endSeconds(at.object, c), ppq = map.toTicks(start) / arrange::kTicks;
        const logic::Length lasts = logic::lengthOf(map, start, end);
        const bool asPart = shared != 0 && kindOf(at.object) == CU_AUDIO_PART;
        double next = end;
        for (int i = 1; i <= times; ++i) {
            const double place = everyPpq > 0 ? map.toSeconds((ppq + i * everyPpq) * arrange::kTicks) : next;
            void* made = nullptr;
            if (Verdict v = insertCopy(project, e, at.object, c, at.track, c, place, lasts, true, made, asPart); !v.ok()) return refuse(v.status, i - 1, "%s", v.text.c_str());
            next = endSeconds(made, c);
            if (idsOut) idsOut[i - 1] = arrange::giveId(made);
        }
        return {};
    });
}

} // namespace cucu::service::audio
