// Core service "cubays.exp.arrange" v1 (sdk/include/cubays/service_arrange.h): the table, positions, and reading parts and
// notes. Editing: service_arrange_edit.cpp. The calls into Cubase: service_arrange_host.cpp.
#include <windows.h>
#include <algorithm>
#include "cubase.h"
#include "kept_walk.h"
#include "log.h"
#include "model.h"
#include "runtime.h"
#include "service_abi_logic.h"
#include "service_arrange_internal.h"
#include "service_logic.h"

namespace cucu::service::arrange {

State g_arr;

// ------------------------------------------------------------------ what an id or a handle names now
Verdict findProject(const std::string& mod, Project& out)
{
    model::trackList(mod, nullptr, 0);           // from here on the core follows the track list and the project for this mod
    out.iface = activeProject();
    if (!out.iface) return refuse(CU_ARR_NO_PROJECT, -1, "no project is active");
    out.id = model::projectSerial();
    if (!out.id) return refuse(CU_ARR_BUSY, -1, "Cubase is just changing the active project");
    if (g_arr.project != out.id) {
        g_arr.ids.clear();
        dropAllKept();
        g_arr.project = out.id;
    }
    return {};
}

Verdict findTrack(CuTrack t, TrackRef& out)
{
    void* project = activeProject();
    const void* event = model::eventOfTrack(t);
    if (event && project)
        for (void* object : allTracks(project))
            if (eventOfObject(object) == event && handleOf(object) == t) {
                out = { t, eventOfObject(object), object, kindOfTrack(eventOfObject(object)) };
                return {};
            }
    return refuse(CU_ARR_GONE, -1, "the track is not in the active project");
}

Verdict findPartTrack(CuTrack t, TrackRef& out)
{
    if (Verdict v = findTrack(t, out); !v.ok()) return v;
    if (void* own = midiTrackOf(out.object)) out = { t, eventOfObject(own), own, kindOfTrack(eventOfObject(own)) };
    return holdsParts(out.kind) ? Verdict{} : refuse(CU_ARR_WRONG_KIND, -1, "this kind of track has no MIDI parts");
}

CuTrack handleOf(void* track) { return model::trackOfEvent(eventOfObject(track), trackOf(eventOfObject(track))); }

bool holdsParts(tracks::Kind k)
{
    return k == tracks::Kind::Midi || k == tracks::Kind::Instrument || k == tracks::Kind::Sampler || k == tracks::Kind::Drum;
}

Verdict findPart(CuArrPartId id, PartRef& out)
{
    void* object = g_arr.ids.objectOf(id);
    auto isOn = [&](void* track) {
        const std::vector<void*> events = childrenOf(track);
        return std::find(events.begin(), events.end(), object) != events.end();
    };
    bool found = false;
    if (object && isPart(object)) {
        const CuTrack last = g_arr.ids.hint(id);
        found = last && findPartTrack(last, out.track).ok() && isOn(out.track.object);
        if (!found)                              // it was moved to another track, or it is gone: one look at each track
            for (void* track : allTracks(activeProject()))
                if (holdsParts(kindOfTrack(eventOfObject(track))) && isOn(track)) {
                    void* stack = stackOfMidiTrack(track);
                    found = findPartTrack(handleOf(stack ? stack : track), out.track).ok();
                    break;
                }
    }
    if (!found) return refuse(CU_ARR_GONE, -1, "the part is not in the active project");
    g_arr.ids.setHint(id, out.track.handle);
    out.object = object;
    return {};
}

uint64_t giveId(void* object) { return g_arr.ids.idOf(object); }

void dropIds(const std::vector<uint64_t>& ids)
{
    for (uint64_t id : ids) g_arr.ids.drop(id);
}

int readingFault(const char* what)
{
    CU_LOGE("cubays.exp.arrange: Cubase faulted in %s", what);
    return CU_ARR_FAULT;
}

namespace {

template <class F> int position(CuArrPosition* out, F&& at)
{
    if (!abi::sizeOk(out, sizeof(CuArrPosition))) return CU_ARR_BAD_ARG;
    return reading("a position", [&](const Project& project) {
        CubaseTimeMap map(project.iface);
        CuArrPosition pos{};
        const int status = at(map, pos);
        if (status == CU_ARR_OK) abi::copyOut(out, pos);
        return status;
    });
}

int svcPosAtPpq(double ppq, CuArrPosition* out)
{
    return position(out, [&](TimeMap& map, CuArrPosition& pos) { return atPpq(map, ppq, pos); });
}
int svcPosAtBar(int32_t bar, double beat, CuArrPosition* out)
{
    return position(out, [&](TimeMap& map, CuArrPosition& pos) { return atBar(map, bar, beat, pos); });
}
int svcPosAtSeconds(double seconds, CuArrPosition* out)
{
    return position(out, [&](TimeMap& map, CuArrPosition& pos) { return atSeconds(map, seconds, pos); });
}

int svcProjectInfo(CuArrProject* out)
{
    if (!abi::sizeOk(out, sizeof(CuArrProject))) return CU_ARR_BAD_ARG;
    return reading("projectInfo", [&](const Project& project) {
        CuArrProject info{};
        info.flags = (playing() ? CU_ARR_PLAYING : 0) | (recording() ? CU_ARR_RECORDING_ON : 0) |
                     (tempoFixed(project.iface) ? CU_ARR_TEMPO_FIXED : 0);
        info.projectId = project.id;
        info.firstBar = CubaseTimeMap(project.iface).firstBar();
        info.lengthPpq = projectEndPpq(project.iface);
        info.lengthSeconds = projectEndSeconds(project.iface);
        abi::copyOut(out, info);
        return CU_ARR_OK;
    });
}

int svcPartList(CuTrack track, CuArrPartId* out, int cap)
{
    if (cap < 0) return CU_ARR_BAD_ARG;
    return reading("partList", [&](const Project& project) -> int {
        TrackRef t;
        if (Verdict v = findPartTrack(track, t); !v.ok()) return v.status;
        const Ref list = contextFor(project.iface, t.object);
        CubaseTimeMap map(project.iface);
        std::vector<std::pair<double, void*>> parts;
        for (void* object : childrenOf(t.object))
            if (isPart(object)) parts.emplace_back(spanOf(map, object, list.p).start, object);
        std::stable_sort(parts.begin(), parts.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (size_t i = 0; out && i < parts.size() && i < static_cast<size_t>(cap); ++i) {
            out[i] = giveId(parts[i].second);
            g_arr.ids.setHint(out[i], track);
        }
        return static_cast<int>(parts.size());
    });
}

int svcPartInfo(CuArrPartId id, CuArrPart* out)
{
    if (!abi::sizeOk(out, sizeof(CuArrPart))) return CU_ARR_BAD_ARG;
    return reading("partInfo", [&](const Project& project) -> int {
        PartRef part;
        if (Verdict v = findPart(id, part); !v.ok()) return v.status;
        const Ref list = contextFor(project.iface, part.track.object);
        CubaseTimeMap map(project.iface);
        const Span span = spanOf(map, part.object, list.p);
        const std::vector<void*> events = childrenOf(part.object);
        CuArrPart info{};
        info.flags = (isLocked(part.object) ? CU_ARR_PART_LOCKED : 0) | (isMuted(part.object) ? CU_ARR_PART_MUTED : 0) |
                     (isSelected(part.object) ? CU_ARR_PART_SELECTED : 0);
        info.track = part.track.handle;
        info.startPpq = span.start;
        info.endPpq = span.end;
        info.noteCount = static_cast<int32_t>(std::count_if(events.begin(), events.end(), isNote));
        abi::copyUtf8Z(info.nameUtf8, sizeof info.nameUtf8, nameOf(part.object));
        abi::copyOut(out, info);
        return CU_ARR_OK;
    });
}

int svcNoteList(CuArrPartId id, CuArrNote* out, int cap)
{
    if (cap < 0) return CU_ARR_BAD_ARG;
    return reading("noteList", [&](const Project& project) -> int {
        PartRef part;
        if (Verdict v = findPart(id, part); !v.ok()) return v.status;
        std::vector<void*> objects = childrenOf(part.object);
        std::erase_if(objects, [](void* o) { return !isNote(o); });
        if (!out) return static_cast<int>(objects.size());
        const Ref list = contextFor(project.iface, part.object);
        CubaseTimeMap map(project.iface);
        std::vector<std::pair<CuArrNote, void*>> notes;
        notes.reserve(objects.size());
        for (void* object : objects) {
            CuArrNote n{};
            readNote(map, object, list.p, n);
            notes.emplace_back(n, object);
        }
        std::stable_sort(notes.begin(), notes.end(), [](const auto& a, const auto& b) { return a.first.startPpq < b.first.startPpq; });
        for (size_t i = 0; i < notes.size() && i < static_cast<size_t>(cap); ++i) {
            out[i] = notes[i].first;
            out[i].id = giveId(notes[i].second);
        }
        return static_cast<int>(notes.size());
    });
}

int svcSelectedParts(CuArrPartId* out, int cap)
{
    if (cap < 0) return CU_ARR_BAD_ARG;
    return reading("selectedParts", [&](const Project& project) {
        int count = 0;
        for (void* track : allTracks(project.iface)) {
            if (!holdsParts(kindOfTrack(eventOfObject(track)))) continue;
            for (void* object : childrenOf(track)) {
                if (!isPart(object) || !isSelected(object)) continue;
                if (out && count < cap) {
                    void* stack = stackOfMidiTrack(track);
                    out[count] = giveId(object);
                    g_arr.ids.setHint(out[count], handleOf(stack ? stack : track));
                }
                ++count;
            }
        }
        return count;
    });
}

int svcVersionList(CuTrack track, CuArrVersion* out, int cap)
{
    if (cap < 0) return CU_ARR_BAD_ARG;
    return reading("versionList", [&](const Project&) -> int {
        TrackRef t;
        if (const Verdict v = findTrack(track, t); !v.ok()) return v.status;
        const int32_t count = versionCount(t.object);
        if (count < 1) return CU_ARR_WRONG_KIND;
        const int32_t active = activeVersion(t.object);
        for (int32_t i = 0; out && i < count && i < cap; ++i) {
            CuArrVersion v{};
            std::string name = "v1";                     // as Cubase calls the first one when a second one is made
            v.active = i == active;
            if (count > 1 && !readVersion(t.object, i, name, v.id)) return CU_ARR_FAILED;
            abi::copyUtf8Z(v.nameUtf8, sizeof v.nameUtf8, name);
            out[i] = v;
        }
        return count;
    });
}

int svcReadTogether(void (*fn)(void*), void* ctx)
{
    if (!onUiThread() || !fn) return CU_ARR_BAD_ARG;
    kept::together(fn, ctx);
    return CU_ARR_OK;
}

const CuArrangeApi kApi = {
    CU_ARRANGE_API_VERSION, sizeof(CuArrangeApi), 0, 0,
    svcProjectInfo, svcPosAtPpq, svcPosAtBar, svcPosAtSeconds,
    svcPartList, svcPartInfo, svcNoteList,
    editCan, editBegin, editTrackCreate, editTrackRename, editTrackDelete, editPartCreate, editPartDelete,
    editNotesAdd, editNotesChange, editNotesDelete, editCommit, editAbort, editLastError, editRowState, editRowUndo,
    contentOfPart, contentOfTrack,
    editPartChange, editPartCopy, editTrackMove, editTrackColor, svcSelectedParts,
    svcVersionList, editVersionCreate, editVersionSwitch, editVersionDelete,
    listControllers, editControllersAdd, editControllersReplace, editControllersDelete,
    printOfPart, printOfTrack,
    keepPart, editPartRestore, dropKept, editRowList, editRowsUndo, editTrackPlace, listAllTracks, svcReadTogether,
    editPartCut, editPartsGlue, editPartRepeat, editVersionRename, editRowsUndoAll, editPartCopyShared,
};

const void* initArrange(std::string& why) { return resolveHost(why) ? &kApi : nullptr; }

void onArrangeModDisconnect(const std::string& modId, bool)
{
    editForget(modId);
    dropKeptOf(modId);
}

void onArrangeShutdown() { g_arr.ids.clear(); }

} // namespace
} // namespace cucu::service::arrange

namespace cucu::service {

extern const Desc kArrangeService = {
    CU_SVC_ARRANGE_NAME, CU_ARRANGE_API_VERSION, true, arrange::initArrange, arrange::onArrangeModDisconnect, arrange::leaveKept,
    arrange::onArrangeShutdown, nullptr,
};

} // namespace cucu::service
