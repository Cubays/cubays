// Core service "cubays.exp.audio" v1 (sdk/include/cubays/service_audio.h): the table, and reading audio events. Editing:
// service_audio_edit.cpp. The calls into Cubase: service_audio_host.cpp. What an event is as numbers: service_audio_logic.h.
#include <algorithm>
#include "service_logic.h"
#include "service_abi_logic.h"
#include "service_audio_internal.h"
#include "symbols.h"

namespace cucu::service::audio {

using arrange::g_arr;

Verdict findAudioTrack(CuTrack track, TrackRef& out)
{
    if (Verdict v = arrange::findTrack(track, out); !v.ok()) return v;
    return out.kind == tracks::Kind::Audio ? Verdict{} : refuse(CU_ARR_WRONG_KIND, -1, "this kind of track has no audio events");
}

Verdict findEvent(CuAudioEventId id, Place& out)
{
    void* object = g_arr.ids.objectOf(id);
    out = {};
    // On the track itself, or in one of its audio parts.
    auto isOn = [&](void* track) {
        const std::vector<void*> events = arrange::childrenOf(track);
        if (std::find(events.begin(), events.end(), object) != events.end()) { out.part = nullptr; return true; }
        for (void* part : events) {
            if (kindOf(part) != CU_AUDIO_PART) continue;
            const std::vector<void*> inside = arrange::childrenOf(part);
            if (std::find(inside.begin(), inside.end(), object) != inside.end()) { out.part = part; return true; }
        }
        return false;
    };
    bool found = false;
    if (object && kindOf(object)) {
        const CuTrack last = g_arr.ids.hint(id);
        found = last && findAudioTrack(last, out.track).ok() && isOn(out.track.object);
        if (!found)                              // it was moved to another track, or it is gone: one look at each track
            for (void* track : arrange::allTracks(arrange::activeProject()))
                if (arrange::kindOfTrack(arrange::eventOfObject(track)) == tracks::Kind::Audio && isOn(track)) {
                    found = arrange::findTrack(arrange::handleOf(track), out.track).ok();
                    break;
                }
    }
    if (!found) return refuse(CU_ARR_GONE, -1, "the audio event is not in the active project");
    g_arr.ids.setHint(id, out.track.handle);
    out.object = object;
    return {};
}

namespace {

uint64_t idOn(void* object, CuTrack track)
{
    const uint64_t id = arrange::giveId(object);
    g_arr.ids.setHint(id, track);
    return id;
}

// `beside`: every event of the list it is in.
void describe(CubaseTimeMap& map, double projectEnd, const Context& c, const std::vector<void*>& beside, CuTrack track, void* part, void* object, CuAudioEvent& out)
{
    const auto ppq = [&](double seconds) { return arrange::snapTicks(map.toTicks(seconds)) / arrange::kTicks; };
    const auto idBeside = [&](void* other) {                       // a mark on an event that is not there any more is none
        return other && std::find(beside.begin(), beside.end(), other) != beside.end() ? idOn(other, track) : 0;
    };
    out = {};
    out.kind = kindOf(object);
    out.id = idOn(object, track);
    out.part = part ? idOn(part, track) : 0;
    out.track = track;
    const arrange::Span span = arrange::spanOf(map, object, c.iface());
    out.startPpq = span.start;
    out.endPpq = span.end;
    out.startSeconds = startSeconds(object, c);
    out.endSeconds = endSeconds(object, c);
    out.flags = (arrange::isMuted(object) ? CU_AUDIO_MUTED : 0) | (arrange::isSelected(object) ? CU_AUDIO_SELECTED : 0) | (arrange::isLocked(object) ? CU_AUDIO_LOCKED : 0);
    if (out.kind == CU_AUDIO_PART) {
        abi::copyUtf8Z(out.nameUtf8, sizeof out.nameUtf8, arrange::nameOf(object));
        for (void* inside : arrange::childrenOf(object)) out.eventCount += kindOf(inside) != 0;
        return;
    }
    const logic::Event e = readEvent(object, c);
    void* clip = clipOf(object);
    const bool musical = clip && inMusicalMode(clip);
    if (musical) out.flags |= CU_AUDIO_MUSICAL;
    const std::string own = ownName(object);
    if (!own.empty()) out.flags |= CU_AUDIO_OWN_NAME;
    abi::copyUtf8Z(out.nameUtf8, sizeof out.nameUtf8, !own.empty() ? own : clip ? readClip(clip).name : std::string());
    if (hasVolumeCurve(object)) out.flags |= CU_AUDIO_VOLUME_CURVE;
    out.earliestPpq = musical ? out.startPpq : ppq(e.earliest());
    out.latestPpq = musical ? out.endPpq : ppq(std::max(e.end, std::min(e.latest(), projectEnd)));
    out.offsetSeconds = e.offset;
    out.gainDb = logic::dbOfGain(e.gain);
    out.fadeInSeconds = e.fadeIn;
    out.fadeOutSeconds = e.fadeOut;
    out.fadeInPpq = e.fadeIn > 0 ? ppq(e.start + e.fadeIn) - out.startPpq : 0;
    out.fadeOutPpq = e.fadeOut > 0 ? out.endPpq - ppq(e.end - e.fadeOut) : 0;
    out.crossfadeBefore = idBeside(crossfadedBefore(object));
    out.crossfadeAfter = idBeside(crossfadedAfter(object));
    out.semitones = logic::semitonesOf(e.pitch);
    out.stretch = e.stretch;
}

int svcEventList(CuTrack track, CuAudioEventId part, CuAudioEvent* out, int cap)
{
    if (cap < 0 || (out && cap && !abi::sizeOk(out, sizeof(CuAudioEvent)))) return CU_ARR_BAD_ARG;
    return arrange::reading("eventList", [&](const Project& project) -> int {
        Place at;
        if (Verdict v = part ? findEvent(part, at) : findAudioTrack(track, at.track); !v.ok()) return v.status;
        if (part && kindOf(at.object) != CU_AUDIO_PART) return CU_ARR_WRONG_KIND;
        void* holder = part ? at.object : at.track.object;
        const Context c(project.iface, holder);
        if (!c) return CU_ARR_FAILED;
        CubaseTimeMap map(project.iface);
        const double projectEnd = arrange::projectEndSeconds(project.iface);
        const std::vector<void*> events = eventsOf(holder, c);
        // The size the mod's struct has, for all of them.
        const uint32_t size = out && cap ? out->structSize : 0;
        for (size_t i = 0; size && i < events.size() && i < static_cast<size_t>(cap); ++i) {
            CuAudioEvent full;
            describe(map, projectEnd, c, events, at.track.handle, part ? at.object : nullptr, events[i], full);
            auto* place = reinterpret_cast<CuAudioEvent*>(reinterpret_cast<char*>(out) + i * size);
            place->structSize = size;
            abi::copyOut(place, full);
        }
        return static_cast<int>(events.size());
    });
}

int svcEventInfo(CuAudioEventId event, CuAudioEvent* out)
{
    if (!abi::sizeOk(out, sizeof(CuAudioEvent))) return CU_ARR_BAD_ARG;
    return arrange::reading("eventInfo", [&](const Project& project) -> int {
        Place at;
        if (Verdict v = findEvent(event, at); !v.ok()) return v.status;
        void* holder = at.part ? at.part : at.track.object;
        const Context c(project.iface, holder);
        if (!c) return CU_ARR_FAILED;
        CubaseTimeMap map(project.iface);
        CuAudioEvent full;
        describe(map, arrange::projectEndSeconds(project.iface), c, arrange::childrenOf(holder), at.track.handle, at.part, at.object, full);
        abi::copyOut(out, full);
        return CU_ARR_OK;
    });
}

int svcSelectedList(CuAudioEventId* out, int cap)
{
    if (cap < 0) return CU_ARR_BAD_ARG;
    return arrange::reading("selectedList", [&](const Project& project) -> int {
        int n = 0;
        for (void* track : arrange::allTracks(project.iface)) {
            if (arrange::kindOfTrack(arrange::eventOfObject(track)) != tracks::Kind::Audio) continue;
            const Context c(project.iface, track);
            for (void* object : c ? eventsOf(track, c) : std::vector<void*>{}) {
                if (!arrange::isSelected(object)) continue;
                if (out && n < cap) out[n] = idOn(object, arrange::handleOf(track));
                ++n;
            }
        }
        return n;
    });
}

int svcClipInfo(CuAudioEventId event, CuAudioClip* out)
{
    if (!abi::sizeOk(out, offsetof(CuAudioClip, numerator))) return CU_ARR_BAD_ARG;
    return arrange::reading("clipInfo", [&](const Project&) -> int {
        Place at;
        if (Verdict v = findEvent(event, at); !v.ok()) return v.status;
        if (kindOf(at.object) != CU_AUDIO_EVENT) return CU_ARR_WRONG_KIND;
        void* clip = clipOf(at.object);
        if (!clip) return CU_ARR_FAILED;
        const Clip is = readClip(clip);
        CuAudioClip full{};
        const logic::Definition as = definitionOf(clip);
        full.flags = (inMusicalMode(clip) ? CU_AUDIO_CLIP_MUSICAL : 0) | (as.sliced ? CU_AUDIO_CLIP_SLICED : 0);
        full.frames = is.frames;
        full.sampleRate = is.sampleRate;
        full.lengthSeconds = is.sampleRate > 0 ? static_cast<double>(is.frames) / is.sampleRate : 0;
        full.bpm = is.bpm;
        full.uses = is.uses;
        full.numerator = as.numerator;
        full.denominator = as.denominator;
        full.bars = as.bars;
        full.beats = as.beats;
        abi::copyUtf8Z(full.nameUtf8, sizeof full.nameUtf8, is.name);
        if (is.file.size() < sizeof full.fileUtf8) abi::copyUtf8Z(full.fileUtf8, sizeof full.fileUtf8, is.file);
        abi::copyOut(out, full);
        return CU_ARR_OK;
    });
}

int svcClipEvents(CuAudioEventId event, CuAudioEventId* out, int cap)
{
    if (cap < 0) return CU_ARR_BAD_ARG;
    return arrange::reading("clipEvents", [&](const Project& project) -> int {
        Place at;
        if (Verdict v = findEvent(event, at); !v.ok()) return v.status;
        void* const clip = kindOf(at.object) == CU_AUDIO_EVENT ? clipOf(at.object) : nullptr;
        if (!clip) return CU_ARR_WRONG_KIND;
        int n = 0;
        const auto look = [&](void* object, CuTrack track) {
            if (kindOf(object) != CU_AUDIO_EVENT || clipOf(object) != clip) return;
            if (out && n < cap) out[n] = idOn(object, track);
            ++n;
        };
        for (void* track : arrange::allTracks(project.iface)) {
            if (arrange::kindOfTrack(arrange::eventOfObject(track)) != tracks::Kind::Audio) continue;
            const Context c(project.iface, track);
            for (void* object : c ? eventsOf(track, c) : std::vector<void*>{}) {
                look(object, arrange::handleOf(track));
                if (kindOf(object) == CU_AUDIO_PART)
                    for (void* inside : arrange::childrenOf(object)) look(inside, arrange::handleOf(track));
            }
        }
        return n;
    });
}

int svcAutomationFollows()
{
    return arrange::reading("automationFollows", [](const Project&) { return followsEvents() ? 1 : 0; });
}

CuAudioApi g_api = {
    CU_AUDIO_API_VERSION, sizeof(CuAudioApi), 0, 0,
    svcEventList, svcEventInfo, svcSelectedList, svcClipInfo, svcAutomationFollows,
    editCut, editMove, editCopy, editToTrack, editDelete, editChange, editCrossfade, editStretch,
    keepEvent, editRestore, arrange::dropKept, editGlue, editRepeat, svcClipEvents, editClip,
    readVolumeCurve, readFadeShape, editVolumeCurve, editFadeShape,
    readProcesses, readProcessShape, readAlgorithm, runProcesses, dropProcesses, processState,
};

const void* initAudio(std::string& why)
{
    if (!sym::trusted()) { why = "symbol map not trusted"; return nullptr; }
    if (!arrange::resolveHost(why) || !resolveHost(why)) return nullptr;
    resolveClips();
    resolveCurves();
    resolveOffline();
    return &g_api;
}

} // namespace
} // namespace cucu::service::audio

namespace cucu::service {

extern const Desc kAudioService = {
    CU_SVC_AUDIO_NAME, CU_AUDIO_API_VERSION, true, audio::initAudio, nullptr, nullptr, nullptr, nullptr,
};

} // namespace cucu::service
