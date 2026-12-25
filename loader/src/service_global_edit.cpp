// cubays.exp.global: what changes something. Everything but the two switches (Tempo track, arranger mode) is written inside the
// edit of cubays.exp.arrange that the mod has open. A list is read, service_global_logic.h says what it is to be, only what
// differs goes out and comes in, and the list is read again.
#include <algorithm>
#include <cmath>
#include "log.h"
#include "runtime.h"
#include "service_abi_logic.h"
#include "service_global_internal.h"
#include "undo.h"
#include "undo_logic.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

namespace cucu::service::global {

namespace {

Verdict cubaseRefused(const char* what, int item = -1) { return refuse(CU_ARR_FAILED, item, "Cubase refused to %s", what); }

const char* trackName(What what)
{
    switch (what) {
    case What::Tempo:     return "Tempo track";
    case What::Signature: return "Signature track";
    case What::Marker:    return "Marker track";
    case What::Chord:     return "Chord track";
    case What::Arranger:  return "Arranger track";
    }
    return "track";
}

// The track to write on; `made`: it is made when the project has none.
Verdict openList(const Project& project, What what, List& list, bool* made)
{
    list = listOf(project.iface, what);
    if (!list.object && made) {
        list = makeList(project.iface, what);
        *made = bool(list);
    }
    if (!list) return refuse(CU_ARR_FAILED, -1, "Cubase does not give the %s", trackName(what));
    if (arrange::isLocked(list.object)) return refuse(CU_ARR_LOCKED, -1, "the %s is locked", trackName(what));
    return {};
}

Verdict checkOut(const CuGlbWritten* out)
{
    return out && !abi::sizeOk(out, sizeof(CuGlbWritten)) ? refuse(CU_ARR_BAD_ARG, -1, "no place for what was written") : Verdict{};
}

// Takes the objects out that `c` names, puts new ones in, and the first one changes its value; one step of Cubase's.
template <class Make, class First>
Verdict carryOut(const Project& project, const List& list, const std::vector<void*>& objects, const logic::Changes& c, Make&& make, First&& first,
                 CuGlbWritten& written)
{
    for (size_t i : c.remove)
        if (arrange::isLocked(objects[i])) return refuse(CU_ARR_LOCKED, -1, "one of the events that have to go is locked");
    ProjectEdit step;
    if (!step) return cubaseRefused("open an edit");
    if (c.first && !first(step)) return cubaseRefused("change the first one");
    for (size_t i : c.remove)
        if (!step.remove(list.context.p, objects[i])) return cubaseRefused("take one out");
    for (size_t i : c.insert) {
        Ref object = make(i);
        if (!object || !step.insert(list.context.p, object)) return cubaseRefused("put a new one in");
    }
    step.commit(project.iface);
    written.removed = static_cast<int32_t>(c.remove.size()) + c.first;
    written.added = static_cast<int32_t>(c.insert.size()) + c.first;
    return {};
}

template <class T> Verdict readBack(const std::vector<T>& wanted, const std::vector<T>& read, What what)
{
    const int at = logic::differenceOf(wanted, read);
    if (at < 0) return {};
    CU_LOGW("cubays.exp.global: number %d of the %s reads back differently", at, trackName(what));
    return refuse(CU_ARR_FAILED, -1, "Cubase did not keep the %s as it was given", trackName(what));
}

bool textOk(const char* utf8, size_t max, std::u16string& out)
{
    return undologic::utf8ToUtf16(std::string(utf8, strnlen(utf8, max)).c_str(), max, out);
}

} // namespace

// ------------------------------------------------------------------ tempo
namespace {

Verdict writeTempoList(const Project& project, const List& list, const std::vector<void*>& objects, const logic::Tempo& old, const logic::Tempo& now, CuGlbWritten& written)
{
    const logic::Changes c = logic::changesOf(old, now);
    if (c.none()) return {};
    CubaseTimeMap map(project.iface);            // every new one is placed before the first change is done
    if (Verdict v = carryOut(project, list, objects, c, [&](size_t i) { return newTempo(map, list, now[i]); },
                             [&](const ProjectEdit& step) { return setTempo(step, list, objects[0], now[0].bpm); }, written); !v.ok()) return v;
    return readBack(now, tempoOf(eventsOf(list, What::Tempo)), What::Tempo);
}

} // namespace

Verdict writeTempo(const Project& project, double fromPpq, double toPpq, const std::vector<logic::TempoPoint>& points, logic::After after, CuGlbWritten& written)
{
    List list;
    if (Verdict v = openList(project, What::Tempo, list, nullptr); !v.ok()) return v;
    const std::vector<void*> objects = eventsOf(list, What::Tempo);
    const logic::Tempo old = tempoOf(objects);
    logic::Tempo now;
    if (Verdict v = logic::writeTempo(old, { fromPpq, toPpq, arrange::projectEndPpq(project.iface) }, points, after, tempoLimits(), now); !v.ok()) return v;
    return writeTempoList(project, list, objects, old, now, written);
}

Verdict writeAllTempo(const Project& project, const logic::Tempo& now)
{
    if (const List as = listOf(project.iface, What::Tempo); as && logic::changesOf(tempoOf(eventsOf(as, What::Tempo)), now).none()) return {};     // also when it is locked
    List list;
    if (Verdict v = openList(project, What::Tempo, list, nullptr); !v.ok()) return v;
    const std::vector<void*> objects = eventsOf(list, What::Tempo);
    CuGlbWritten written{};
    return writeTempoList(project, list, objects, tempoOf(objects), now, written);
}

int editTempoReplace(const CuHost* self, double fromPpq, double toPpq, const CuGlbTempoPoint* points, int count, int after, CuGlbWritten* out)
{
    return arrange::editStep(self, [&](const Project& project) -> Verdict {
        const auto what = logic::afterOf(after);
        if (count < 0 || (count && !points) || !what) return refuse(CU_ARR_BAD_ARG, -1, "no points, or after is not a CuGlbAfter");
        if (Verdict v = checkOut(out); !v.ok()) return v;
        std::vector<logic::TempoPoint> wanted;
        for (int i = 0; i < std::min(count, CU_GLB_POINTS_MAX + 1); ++i) wanted.push_back({ points[i].ppq, points[i].bpm, points[i].ramp != 0 });
        CuGlbWritten written{};
        const Verdict v = writeTempo(project, fromPpq, toPpq, wanted, *what, written);
        if (v.ok() && out) abi::copyOut(out, written);
        return v;
    });
}

namespace {

// The step is in the history of `project`, so that one is there when it is called; when an edit is taken back it need not be the active one.
struct TrackSwitch { void* project; bool on; };
int undoSwitch(void* data, size_t)
{
    const auto* step = static_cast<const TrackSwitch*>(data);
    setTrackOn(step->project, !step->on);
    return 0;
}
int redoSwitch(void* data, size_t)
{
    const auto* step = static_cast<const TrackSwitch*>(data);
    setTrackOn(step->project, step->on);
    return 0;
}

// A row of its own, or a part of the group that is open: then without the title. Not guarded: a fault here is one of a write (runtime.h).
bool switchTrack(const CuHost* self, void* project, bool on, const char* titleUtf8)
{
    const TrackSwitch step{ project, on };
    setTrackOn(project, on);
    if (undo::push(self, titleUtf8, &step, sizeof step, undoSwitch, redoSwitch, nullptr) == CU_UNDO_OK) return true;
    setTrackOn(project, !on);
    return false;
}

int switchTrackAlone(const CuHost* self, bool on, const char* titleUtf8)
{
    std::u16string title;
    if (!titleUtf8 || !undologic::utf8ToUtf16(titleUtf8, 4096, title) || title.empty()) return CU_ARR_BAD_ARG;
    if (const int no = arrange::editCan(self, 0); no != CU_ARR_OK) return no;
    bool now = false;
    const int read = arrange::reading("setTempoTrack", [&](const Project& project) { now = !arrange::tempoFixed(project.iface); return CU_ARR_OK; });
    if (read != CU_ARR_OK || now == on) return read;
    return switchTrack(self, arrange::activeProject(), on, titleUtf8) ? CU_ARR_OK : CU_ARR_FAILED;
}

} // namespace

int editSetTempoTrack(const CuHost* self, int on, const char* titleUtf8)
{
    if (!onUiThread()) return CU_ARR_BAD_ARG;
    return logic::inEditOrAlone([&] {
        return arrange::editStep(self, [&](const Project& project) -> Verdict {
            if (arrange::tempoFixed(project.iface) == (on == 0)) return {};
            return switchTrack(self, project.iface, on != 0, nullptr) ? Verdict{} : cubaseRefused("switch the Tempo track");
        });
    }, [&] { return switchTrackAlone(self, on != 0, titleUtf8); });
}

// ------------------------------------------------------------------ time signature
namespace {

Verdict writeSignatures(const Project& project, const List& list, const std::vector<void*>& objects, const logic::Signatures& old,
                        const logic::Signatures& now, CuGlbWritten& written)
{
    const logic::Changes c = logic::changesOf(old, now);
    if (c.none()) return {};
    CubaseTimeMap map(project.iface);
    if (Verdict v = carryOut(project, list, objects, c, [&](size_t i) { return newSignature(map, list, now[i]); },
                             [&](const ProjectEdit& step) { return setSignature(step, list, objects[0], now[0].num, now[0].den); }, written); !v.ok()) return v;
    return readBack(now, signaturesOf(eventsOf(list, What::Signature)), What::Signature);
}

} // namespace

Verdict writeAllSignatures(const Project& project, const logic::Signatures& now)
{
    if (const List as = listOf(project.iface, What::Signature); as && logic::changesOf(signaturesOf(eventsOf(as, What::Signature)), now).none()) return {};     // also when it is locked
    List list;
    if (Verdict v = openList(project, What::Signature, list, nullptr); !v.ok()) return v;
    const std::vector<void*> objects = eventsOf(list, What::Signature);
    CuGlbWritten written{};
    return writeSignatures(project, list, objects, signaturesOf(objects), now, written);
}

Verdict writeSignature(const Project& project, int32_t bar, int32_t bars, int num, int den, CuGlbWritten& written)
{
    List list;
    if (Verdict v = openList(project, What::Signature, list, nullptr); !v.ok()) return v;
    const std::vector<void*> objects = eventsOf(list, What::Signature);
    const logic::Signatures old = signaturesOf(objects);
    CubaseTimeMap map(project.iface);
    const int64_t at = static_cast<int64_t>(bar) - map.firstBar();
    logic::Signatures now;
    if (Verdict v = logic::writeSignature(old, at, bars, num, den, now); !v.ok()) return v;
    const double end = arrange::projectEndPpq(project.iface) * arrange::kTicks;
    if (map.barToTicks(at, 0, 0) >= end) return refuse(CU_ARR_OUT_OF_RANGE, -1, "bar %d is behind the end of the project", bar);
    if (bars && now.size() > 1 && now.back().bar == at + bars && map.barToTicks(at + bars, 0, 0) >= end) now.pop_back();   // nothing there to restore
    return writeSignatures(project, list, objects, old, now, written);
}

int editSignatureSet(const CuHost* self, int32_t bar, int32_t bars, int32_t numerator, int32_t denominator, CuGlbWritten* out)
{
    return arrange::editStep(self, [&](const Project& project) -> Verdict {
        if (Verdict v = checkOut(out); !v.ok()) return v;
        CuGlbWritten written{};
        const Verdict v = writeSignature(project, bar, bars, numerator, denominator, written);
        if (v.ok() && out) abi::copyOut(out, written);
        return v;
    });
}

int editSignatureRemove(const CuHost* self, int32_t bar)
{
    return arrange::editStep(self, [&](const Project& project) -> Verdict {
        List list;
        if (Verdict v = openList(project, What::Signature, list, nullptr); !v.ok()) return v;
        const std::vector<void*> objects = eventsOf(list, What::Signature);
        const logic::Signatures old = signaturesOf(objects);
        const int64_t at = static_cast<int64_t>(bar) - CubaseTimeMap(project.iface).firstBar();
        if (at == 0) return refuse(CU_ARR_BAD_ARG, -1, "the first time signature of a project can be changed, not removed");
        logic::Signatures now = old;
        const auto it = std::find_if(now.begin(), now.end(), [&](const logic::Signature& s) { return s.bar == at; });
        if (it == now.end()) return refuse(CU_ARR_GONE, -1, "no time signature begins at bar %d", bar);
        now.erase(it);
        CuGlbWritten written{};
        return writeSignatures(project, list, objects, old, now, written);
    });
}

// ------------------------------------------------------------------ markers and sections: events with a place and a name
namespace {

constexpr double kEps = arrange::kEps;

Verdict checkSpan(double start, double end, double projectEnd)
{
    return end > start ? arrange::checkPart({ start, end }, projectEnd)
         : start >= 0 && start <= projectEnd + kEps && end == start ? Verdict{}
         : refuse(CU_ARR_OUT_OF_RANGE, -1, "%.3f to %.3f is not a place in the project", start, end);
}

// Puts `object` in; it is there afterwards.
Verdict putIn(const Project& project, const List& list, Ref object, What what)
{
    void* const made = object.p;
    ProjectEdit step;
    if (!made || !step || !step.insert(list.context.p, object)) return cubaseRefused("put it in");
    step.commit(project.iface);
    const std::vector<void*> all = eventsOf(list, what);
    return std::find(all.begin(), all.end(), made) != all.end() ? Verdict{} : cubaseRefused("keep it");
}

Verdict takeOut(const Project& project, const List& list, void* object, What what)
{
    if (arrange::isLocked(object)) return refuse(CU_ARR_LOCKED, -1, "it is locked");
    ProjectEdit step;
    if (!step || !step.remove(list.context.p, object)) return cubaseRefused("take it out");
    step.commit(project.iface);
    const std::vector<void*> all = eventsOf(list, what);
    return std::find(all.begin(), all.end(), object) == all.end() ? Verdict{} : cubaseRefused("take it out");
}

// The end is counted from the start the event has then: a step of its own.
Verdict change(const Project& project, const List& list, void* object, const arrange::Span& to, bool hasEnd, const std::u16string* name)
{
    if (arrange::isLocked(object)) return refuse(CU_ARR_LOCKED, -1, "it is locked");
    CubaseTimeMap map(project.iface);
    const auto seconds = [&](double ppq) { return map.toSeconds(ppq * arrange::kTicks); };
    const arrange::Span was = arrange::spanOf(map, object, list.context.p);
    ProjectEdit step;
    if (!step) return cubaseRefused("open an edit");
    if (name && !step.setName(object, list.context.p, *name)) return cubaseRefused("give it this name");
    if (std::fabs(was.start - to.start) > kEps && !step.setStart(object, list.context.p, seconds(to.start))) return cubaseRefused("move it");
    step.commit(project.iface);
    if (hasEnd && std::fabs(arrange::spanOf(map, object, list.context.p).end - to.end) > kEps) {
        ProjectEdit second;
        if (!second || !second.setEnd(object, list.context.p, seconds(to.end))) return cubaseRefused("change its length");
        second.commit(project.iface);
    }
    const arrange::Span now = arrange::spanOf(map, object, list.context.p);
    const bool there = std::fabs(now.start - to.start) <= kEps && (!hasEnd || std::fabs(now.end - to.end) <= kEps);
    return there ? Verdict{} : cubaseRefused("keep its new place");
}

bool isCycle(const CuSongMarker& m) { return (m.flags & CU_SONG_MARKER_CYCLE) != 0; }

void* markerWith(const std::vector<void*>& all, bool cycle, int number)
{
    const auto it = std::find_if(all.begin(), all.end(), [&](void* o) { return isCycleMarker(o) == cycle && markerNumber(o) == number; });
    return it == all.end() ? nullptr : *it;
}

Verdict findMarker(const Project& project, const CuSongMarker* which, List& list, void*& object)
{
    if (!which) return refuse(CU_ARR_BAD_ARG, -1, "no marker");
    if (!listOf(project.iface, What::Marker).object) return refuse(CU_ARR_GONE, -1, "the project has no markers");
    if (Verdict v = openList(project, What::Marker, list, nullptr); !v.ok()) return v;
    CubaseTimeMap map(project.iface);
    for (void* o : eventsOf(list, What::Marker))
        if (isCycleMarker(o) == isCycle(*which) && markerNumber(o) == which->number &&
            std::fabs(arrange::spanOf(map, o, list.context.p).start - which->startPpq) <= logic::kTick) { object = o; return {}; }
    return refuse(CU_ARR_GONE, -1, "no marker %d is at %.3f", which->number, which->startPpq);
}

Verdict giveNumber(const Project& project, const List& list, void* object, int number)
{
    if (number <= 0 || markerNumber(object) == number || markerWith(eventsOf(list, What::Marker), isCycleMarker(object), number)) return {};
    ProjectEdit step;
    if (!step || !setMarkerNumber(step, list, object, number)) return cubaseRefused("give it this number");
    step.commit(project.iface);
    return markerNumber(object) == number ? Verdict{} : cubaseRefused("give it this number");
}

} // namespace

int editMarkerAdd(const CuHost* self, const CuSongMarker* m, int32_t* numberOut)
{
    if (numberOut) *numberOut = 0;
    return arrange::editStep(self, [&](const Project& project) -> Verdict {
        std::u16string name;
        if (!m || !textOk(m->nameUtf8, sizeof m->nameUtf8, name)) return refuse(CU_ARR_BAD_ARG, -1, "no marker, or its name is not UTF-8");
        const double end = isCycle(*m) ? m->endPpq : m->startPpq;
        if (isCycle(*m) && !(end > m->startPpq)) return refuse(CU_ARR_OUT_OF_RANGE, -1, "a cycle marker ends behind its start");
        if (Verdict v = checkSpan(m->startPpq, end, arrange::projectEndPpq(project.iface)); !v.ok()) return v;
        List list;
        bool made = false;
        if (Verdict v = openList(project, What::Marker, list, &made); !v.ok()) return v;
        CubaseTimeMap map(project.iface);
        Ref object = newMarker(map, list, isCycle(*m), m->startPpq, end, name);
        void* const marker = object.p;
        if (Verdict v = putIn(project, list, std::move(object), What::Marker); !v.ok()) return v;
        if (Verdict v = giveNumber(project, list, marker, m->number); !v.ok()) return v;
        if (numberOut) *numberOut = markerNumber(marker);
        return {};
    });
}

int editMarkerChange(const CuHost* self, const CuSongMarker* which, const CuSongMarker* to)
{
    return arrange::editStep(self, [&](const Project& project) -> Verdict {
        List list;
        void* object = nullptr;
        std::u16string name;
        if (Verdict v = findMarker(project, which, list, object); !v.ok()) return v;
        if (!to || !textOk(to->nameUtf8, sizeof to->nameUtf8, name)) return refuse(CU_ARR_BAD_ARG, -1, "nothing to change it to, or its name is not UTF-8");
        if (isCycle(*to) != isCycle(*which)) return refuse(CU_ARR_BAD_ARG, -1, "a marker cannot become a cycle marker or the other way round");
        const arrange::Span span{ to->startPpq, isCycle(*to) ? to->endPpq : to->startPpq };
        if (isCycle(*to) && !(span.end > span.start)) return refuse(CU_ARR_OUT_OF_RANGE, -1, "a cycle marker ends behind its start");
        if (Verdict v = checkSpan(span.start, span.end, arrange::projectEndPpq(project.iface)); !v.ok()) return v;
        const bool renamed = arrange::nameOf(object) != std::string(to->nameUtf8, strnlen(to->nameUtf8, sizeof to->nameUtf8));
        if (Verdict v = change(project, list, object, span, isCycle(*to), renamed ? &name : nullptr); !v.ok()) return v;
        return giveNumber(project, list, object, to->number);
    });
}

int editMarkerDelete(const CuHost* self, const CuSongMarker* which)
{
    return arrange::editStep(self, [&](const Project& project) -> Verdict {
        List list;
        void* object = nullptr;
        if (Verdict v = findMarker(project, which, list, object); !v.ok()) return v;
        return takeOut(project, list, object, What::Marker);
    });
}

int editSectionAdd(const CuHost* self, const CuGlbSection* section, int32_t* indexOut)
{
    if (indexOut) *indexOut = -1;
    return arrange::editStep(self, [&](const Project& project) -> Verdict {
        CuGlbSection want{};
        std::u16string name;
        if (!abi::copyIn(section, sizeof(CuGlbSection), want) || !textOk(want.nameUtf8, sizeof want.nameUtf8, name)) return refuse(CU_ARR_BAD_ARG, -1, "no section, or its name is not UTF-8");
        if (Verdict v = arrange::checkPart({ want.startPpq, want.endPpq }, arrange::projectEndPpq(project.iface)); !v.ok()) return v;
        List list;
        bool made = false;
        if (Verdict v = openList(project, What::Arranger, list, &made); !v.ok()) return v;
        CubaseTimeMap map(project.iface);
        Ref object = newSection(map, list, want.startPpq, want.endPpq, name);
        void* const event = object.p;
        if (Verdict v = putIn(project, list, std::move(object), What::Arranger); !v.ok()) return v;
        const std::vector<void*> all = eventsOf(list, What::Arranger);
        if (indexOut) *indexOut = static_cast<int32_t>(std::find(all.begin(), all.end(), event) - all.begin());
        return {};
    });
}

namespace {

Verdict findSection(const Project& project, int32_t index, List& list, void*& object)
{
    if (!listOf(project.iface, What::Arranger).object) return refuse(CU_ARR_GONE, -1, "the project has no Arranger track");
    if (Verdict v = openList(project, What::Arranger, list, nullptr); !v.ok()) return v;
    const std::vector<void*> all = eventsOf(list, What::Arranger);
    if (index < 0 || static_cast<size_t>(index) >= all.size()) return refuse(CU_ARR_GONE, -1, "there is no section %d", index);
    object = all[static_cast<size_t>(index)];
    return {};
}

} // namespace

int editSectionChange(const CuHost* self, int32_t index, uint32_t fields, const CuGlbSection* to)
{
    return arrange::editStep(self, [&](const Project& project) -> Verdict {
        constexpr uint32_t kAll = CU_GLB_SECTION_START | CU_GLB_SECTION_END | CU_GLB_SECTION_NAME;
        CuGlbSection want{};
        std::u16string name;
        if (!abi::copyIn(to, sizeof(CuGlbSection), want) || (fields & ~kAll)) return refuse(CU_ARR_BAD_ARG, -1, "nothing to change it to, or unknown fields");
        const bool renamed = (fields & CU_GLB_SECTION_NAME) != 0;
        if (renamed && (!textOk(want.nameUtf8, sizeof want.nameUtf8, name) || name.empty())) return refuse(CU_ARR_BAD_ARG, -1, "the name is empty or not UTF-8");
        List list;
        void* object = nullptr;
        if (Verdict v = findSection(project, index, list, object); !v.ok()) return v;
        CubaseTimeMap map(project.iface);
        const arrange::Span was = arrange::spanOf(map, object, list.context.p);
        arrange::Span span = was;
        if (fields & CU_GLB_SECTION_START) span = { want.startPpq, want.startPpq + (was.end - was.start) };
        if (fields & CU_GLB_SECTION_END) span.end = want.endPpq;
        if (Verdict v = arrange::checkPart(span, arrange::projectEndPpq(project.iface)); !v.ok()) return v;
        return change(project, list, object, span, true, renamed ? &name : nullptr);
    });
}

int editSectionDelete(const CuHost* self, int32_t index)
{
    return arrange::editStep(self, [&](const Project& project) -> Verdict {
        List list;
        void* object = nullptr;
        if (Verdict v = findSection(project, index, list, object); !v.ok()) return v;
        return takeOut(project, list, object, What::Arranger);
    });
}

int editSetArrangerMode(const CuHost* self, int on)
{
    std::string mod;
    if (!onUiThread() || !self || !liveHostId(self, mod)) return CU_ARR_BAD_ARG;
    int now = -1;
    const int read = arrange::reading("setArrangerMode", [&](const Project& project) -> int {
        const List list = listOf(project.iface, What::Arranger);
        if (!list) return CU_ARR_GONE;
        now = arrangerMode(list);
        return arrange::recording() ? CU_ARR_RECORDING : now < 0 ? CU_ARR_FAILED : CU_ARR_OK;
    });
    if (read != CU_ARR_OK || now == (on != 0)) return read;
    // Not guarded: a fault here is one of a write (runtime.h).
    return setArrangerMode(listOf(arrange::activeProject(), What::Arranger), on != 0) ? CU_ARR_OK : CU_ARR_FAILED;
}

// ------------------------------------------------------------------ chords
namespace {

// The notes of every track that follows the chords, to say afterwards which ones Cubase has changed.
struct Notes {
    void* track = nullptr;
    std::vector<CuArrNote> notes;
};
std::vector<Notes> followersOf(const Project& project)
{
    std::vector<Notes> all;
    CubaseTimeMap map(project.iface);
    for (void* track : arrange::allTracks(project.iface)) {
        if (followOf(track) <= CU_GLB_FOLLOW_OFF) continue;
        Notes n{ track, {} };
        for (void* part : arrange::childrenOf(track)) {
            if (!arrange::isPart(part)) continue;
            const Ref context = arrange::contextFor(project.iface, part);
            for (void* note : context ? arrange::childrenOf(part) : std::vector<void*>()) {
                if (!arrange::isNote(note)) continue;
                CuArrNote one{};
                arrange::readNote(map, note, context.p, one);
                n.notes.push_back(one);
            }
        }
        all.push_back(std::move(n));
    }
    return all;
}
bool sameNotes(const std::vector<CuArrNote>& a, const std::vector<CuArrNote>& b)
{
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const CuArrNote& x, const CuArrNote& y) {
        return x.flags == y.flags && arrange::sameNote(x, y, arrange::kAllNoteFields);
    });
}

} // namespace

int editChordsReplace(const CuHost* self, double fromPpq, double toPpq, const CuGlbChord* chords, int count, int after, CuGlbWritten* out)
{
    return arrange::editStep(self, [&](const Project& project) -> Verdict {
        const auto what = logic::afterOf(after);
        if (count < 0 || (count && !abi::sizeOk(chords, sizeof(CuGlbChord))) || !what) return refuse(CU_ARR_BAD_ARG, -1, "no chords, or after is not a CuGlbAfter");
        if (Verdict v = checkOut(out); !v.ok()) return v;
        logic::Chords wanted;
        for (int i = 0; i < std::min(count, CU_GLB_POINTS_MAX + 1); ++i) wanted.push_back({ chords[i].ppq, chords[i].root, chords[i].bass, chords[i].notes });
        const logic::Range range{ fromPpq, toPpq, arrange::projectEndPpq(project.iface) };
        CuGlbWritten written{};
        List list;
        bool made = false;
        if (!listOf(project.iface, What::Chord).object) {        // what is refused does not need a track first, and nothing to write none
            logic::Chords none;
            if (Verdict v = logic::writeChords({}, range, wanted, *what, none); !v.ok()) return v;
            if (none.empty()) { if (out) abi::copyOut(out, written); return {}; }
        }
        if (Verdict v = openList(project, What::Chord, list, &made); !v.ok()) return v;
        written.trackMade = made;
        CubaseTimeMap map(project.iface);
        const std::vector<void*> objects = eventsOf(list, What::Chord);
        const auto read = [&](const std::vector<void*>& events) {
            logic::Chords all;
            for (void* o : events) all.push_back(chordOf(map, list, o).chord);
            return all;
        };
        const logic::Chords old = read(objects);
        logic::Chords now;
        if (Verdict v = logic::writeChords(old, range, wanted, *what, now); !v.ok()) return v;
        const logic::Changes c = logic::changesOf(old, now);
        if (!c.none()) {
            const std::vector<Notes> before = followersOf(project);
            if (Verdict v = carryOut(project, list, objects, c, [&](size_t i) { return newChord(map, list, now[i]); },
                                     [](const ProjectEdit&) { return true; }, written); !v.ok()) return v;
            if (Verdict v = readBack(now, read(eventsOf(list, What::Chord)), What::Chord); !v.ok()) return v;
            const std::vector<Notes> since = followersOf(project);
            for (const Notes& n : before) {
                const auto it = std::find_if(since.begin(), since.end(), [&](const Notes& s) { return s.track == n.track; });
                if (it == since.end() || sameNotes(n.notes, it->notes)) continue;
                if (written.tracksChanged < CU_GLB_TRACKS_MAX) written.tracks[written.tracksChanged] = arrange::handleOf(n.track);
                ++written.tracksChanged;
            }
        }
        if (out) abi::copyOut(out, written);
        return {};
    });
}

} // namespace cucu::service::global
