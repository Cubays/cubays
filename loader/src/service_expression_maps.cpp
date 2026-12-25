// cubays.exp.expression: expression maps and articulations, inside an edit of cubays.exp.arrange. What a direction over a range
// changes: service_expression_logic.h (planDirection).
#include <windows.h>
#include "service_abi_logic.h"
#include "service_expression_internal.h"
#include "undo.h"
#include "undo_logic.h"

namespace cucu::service::expression {

using arrange::cubaseRefused;
using arrange::kTicks;

void describeMap(void* map, CuExprMap& out)
{
    out = {};
    out.articulations = static_cast<int32_t>(articulationsOf(map).size());
    out.slots = slotCount(map);
    abi::copyUtf8Z(out.nameUtf8, sizeof out.nameUtf8, nameOfMap(map));
}

Verdict findMap(const char* utf8, void*& out)
{
    for (void* map : mapsOf()) {
        CuExprMap is;
        describeMap(map, is);                                // compared as a mod gets it: a very long name is cut
        if (!std::strcmp(is.nameUtf8, utf8)) { out = map; return {}; }
    }
    return refuse(CU_EXPR_NO_MAP, -1, "the project has no expression map \"%s\"", utf8);
}

Verdict findMapOf(const TrackRef& track, void*& out)
{
    void* own = midiTrackOf(track);
    if (!own) return refuse(CU_ARR_WRONG_KIND, -1, "this kind of track has no expression map");
    out = mapOfTrack(own);
    return out ? Verdict{} : refuse(CU_EXPR_NO_MAP, -1, "the track has no expression map");
}

std::vector<logic::OtherPart> otherParts(void* project, CubaseTimeMap& map, const PartRef& part, const std::vector<Articulation>& all)
{
    std::vector<logic::OtherPart> others;
    bool behind = false;
    for (void* object : arrange::childrenOf(part.track.object)) {
        if (object == part.object) { behind = true; continue; }
        if (!arrange::isPart(object)) continue;
        logic::OtherPart& p = others.emplace_back();
        p.behind = behind;
        p.muted = arrange::isMuted(object);
        for (const DirectionEvent& d : directionsIn(map, object, List(project, object), all)) p.has.push_back(d.is);
    }
    return others;
}

// ------------------------------------------------------------------ the map of a track
namespace {

// Cubase gives a track another map without a step in its Edit History; this is one. It holds a reference on both maps.
struct MapSwitch { void* project; void* track; void* before; void* after; };

void switchMap(const MapSwitch& s, void* from, void* to)
{
    const std::vector<void*> tracks = arrange::allTracks(s.project);
    if (std::find(tracks.begin(), tracks.end(), s.track) == tracks.end()) return;
    TrackRef t;
    t.object = s.track;
    t.event = arrange::eventOfObject(s.track);
    const std::vector<void*> maps = mapsOf();
    if (to && std::find(maps.begin(), maps.end(), to) == maps.end()) return;
    void* own = midiTrackOf(t);
    if (own && mapOfTrack(own) == from) setMapOfTrack(own, to);         // the user has chosen another one since: his stays
}
int undoMap(void* data, size_t) { const auto& s = *static_cast<const MapSwitch*>(data); switchMap(s, s.after, s.before); return 0; }
int redoMap(void* data, size_t) { const auto& s = *static_cast<const MapSwitch*>(data); switchMap(s, s.before, s.after); return 0; }
void freeMap(void* data, size_t)
{
    const auto& s = *static_cast<const MapSwitch*>(data);
    if (s.before) arrange::release(s.before);
    if (s.after) arrange::release(s.after);
}

} // namespace

int editMapSet(const CuHost* self, CuTrack track, const char* mapUtf8)
{
    return arrange::editStep(self, [&](const Project& project) -> Verdict {
        TrackRef t;
        void* map = nullptr;
        if (Verdict v = arrange::findPartTrack(track, t); !v.ok()) return v;
        void* own = midiTrackOf(t);
        if (!own) return refuse(CU_ARR_WRONG_KIND, -1, "this kind of track has no expression map");
        if (Verdict v = arrange::checkLocks(t, nullptr); !v.ok()) return v;
        if (mapUtf8)
            if (Verdict v = findMap(mapUtf8, map); !v.ok()) return v;
        void* const before = mapOfTrack(own);
        if (before == map) return {};
        if (before) addRef(before);
        if (map) addRef(map);
        const MapSwitch step{ project.iface, t.object, before, map };
        setMapOfTrack(own, map);
        const bool set = mapOfTrack(own) == map;
        if (set && undo::push(self, nullptr, &step, sizeof step, undoMap, redoMap, freeMap) == CU_UNDO_OK) return {};
        if (set) setMapOfTrack(own, before);
        freeMap(const_cast<MapSwitch*>(&step), sizeof step);
        return cubaseRefused("give the track the expression map");
    });
}

int editMapLoad(const CuHost* self, const char* pathUtf8, CuExprMap* out)
{
    return arrange::editStep(self, [&](const Project& project) -> Verdict {
        std::u16string path;
        if (out && !abi::sizeOk(out, sizeof(CuExprMap))) return refuse(CU_ARR_BAD_ARG, -1, "no place for the map");
        if (!arrange::textOk(pathUtf8, path)) return refuse(CU_ARR_BAD_ARG, -1, "no path of a file");
        std::replace(path.begin(), path.end(), u'/', u'\\');
        const Ref read = mapFromFile(path);
        if (!read) return refuse(CU_EXPR_NOT_A_MAP, -1, "\"%s\" is no expression map that can be read", pathUtf8);
        void* map = sameMap(read.p);
        if (!map) {
            map = read.p;
            Commands step;
            if (!step) return cubaseRefused("edit the project");
            addMap(step, map);
            step.commit(project.iface);
            const std::vector<void*> maps = mapsOf();
            if (std::find(maps.begin(), maps.end(), map) == maps.end()) return cubaseRefused("add the expression map to the project");
        }
        if (out) {
            CuExprMap full;
            describeMap(map, full);
            abi::copyOut(out, full);
        }
        return {};
    });
}

// ------------------------------------------------------------------ articulations of notes
namespace {

// A part that is open for the edit, with the map of its track.
struct Target {
    PartRef part;
    std::vector<Articulation> articulations;
    const Articulation* at(int32_t number) const { return number >= 0 && static_cast<size_t>(number) < articulations.size() ? &articulations[static_cast<size_t>(number)] : nullptr; }
    bool hasGroup(int32_t group) const { return std::any_of(articulations.begin(), articulations.end(), [&](const Articulation& a) { return a.group == group; }); }
};
Verdict findTarget(CuArrPartId id, Target& out)
{
    void* map = nullptr;
    if (Verdict v = arrange::findOpenPart(id, out.part); !v.ok()) return v;
    if (Verdict v = findMapOf(out.part.track, map); !v.ok()) return v;
    out.articulations = articulationsOf(map);
    return {};
}

// On each note: `what` in place of those of its group, or null: those of `group` go (below 0: all).
Verdict writeMarks(const Project& project, const Target& t, const CuArrNoteId* ids, int count, const Articulation* what, int32_t group)
{
    std::vector<void*> notes;
    if (Verdict v = arrange::findNotes(t.part.object, std::vector<uint64_t>(ids, ids + count), notes); !v.ok()) return v;
    const List list(project.iface, t.part.object);
    Commands step;
    if (!list || !step) return cubaseRefused("open the part");
    const auto meant = [&](const Mark& m) { return what ? m.of->group == what->group : group < 0 || m.of->group == group; };
    for (void* object : notes) {
        void* note = arrange::eventOfObject(object);
        bool there = !what;
        std::vector<void*> gone;
        for (const Mark& m : marksOn(note, t.articulations, true)) {
            if (!meant(m)) continue;
            if (what && m.of == what && !there) there = true;
            else gone.push_back(m.attribute);
        }
        if (!there && gone.empty()) addMark(step, note, list, *what);
        else if (!there) replaceMark(step, note, list, gone.front(), *what), gone.erase(gone.begin());
        for (void* attribute : gone) removeMark(step, note, list, attribute);
    }
    step.commit(project.iface);
    for (size_t i = 0; i < notes.size(); ++i) {
        std::vector<Mark> marks = marksOn(arrange::eventOfObject(notes[i]), t.articulations, true);
        marks.erase(std::remove_if(marks.begin(), marks.end(), [&](const Mark& m) { return !meant(m); }), marks.end());
        const bool right = what ? marks.size() == 1 && marks.front().of == what : marks.empty();
        if (!right) return cubaseRefused(what ? "set the articulation" : "take the articulation away", static_cast<int>(i));
    }
    return {};
}

} // namespace

int editArticulationSet(const CuHost* self, CuArrPartId part, const CuArrNoteId* notes, int count, int32_t number)
{
    return arrange::editStep(self, [&](const Project& project) -> Verdict {
        Target t;
        if (!arrange::countOk(notes, count)) return refuse(CU_ARR_BAD_ARG, -1, "one call takes 0 to %d notes", CU_ARR_NOTES_MAX);
        if (Verdict v = findTarget(part, t); !v.ok()) return v;
        const Articulation* what = t.at(number);
        if (!what) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the map of the track has no articulation %d", number);
        if (what->direction) return refuse(CU_EXPR_OTHER_SORT, -1, "\"%s\" is a direction: directionSet", what->name.c_str());
        return count ? writeMarks(project, t, notes, count, what, what->group) : Verdict{};
    });
}

int editArticulationClear(const CuHost* self, CuArrPartId part, const CuArrNoteId* notes, int count, int32_t group)
{
    return arrange::editStep(self, [&](const Project& project) -> Verdict {
        Target t;
        if (!arrange::countOk(notes, count)) return refuse(CU_ARR_BAD_ARG, -1, "one call takes 0 to %d notes", CU_ARR_NOTES_MAX);
        if (Verdict v = findTarget(part, t); !v.ok()) return v;
        if (group >= 0 && !t.hasGroup(group)) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the map of the track has no group %d", group);
        return count ? writeMarks(project, t, notes, count, nullptr, group) : Verdict{};
    });
}

// ------------------------------------------------------------------ directions
namespace {

// `what` null: none of `group`.
Verdict writeDirection(const Project& project, const Target& t, const Articulation* what, int32_t group, double from, double to)
{
    CubaseTimeMap map(project.iface);
    const Ref onTrack = arrange::contextFor(project.iface, t.part.track.object);
    const List list(project.iface, t.part.object);
    if (!onTrack || !list) return cubaseRefused("open the part");
    if (!std::isfinite(from) || !std::isfinite(to)) return refuse(CU_ARR_BAD_ARG, -1, "a position is no number");
    const arrange::Span span = arrange::spanOf(map, t.part.object, onTrack.p);
    if (to <= from + arrange::kEps || from < span.start - arrange::kEps || to > span.end + arrange::kEps)
        return refuse(CU_ARR_OUT_OF_RANGE, -1, "%.3f to %.3f is not in the part (%.3f to %.3f)", from, to, span.start, span.end);
    to = logic::endInPart(to, span.end);
    if (to <= from + arrange::kEps) return refuse(CU_ARR_OUT_OF_RANGE, -1, "nothing of the part is left behind %.3f", from);

    const std::vector<DirectionEvent> there = directionsIn(map, t.part.object, list, t.articulations);
    std::vector<logic::Direction> now;
    for (const DirectionEvent& d : there) now.push_back(d.is);
    const std::vector<logic::OtherPart> others = otherParts(project.iface, map, t.part, t.articulations);
    const logic::DirectionPlan plan = logic::planDirection(now, others, group, what ? what->number : logic::kNone, from, to);
    if (plan.blocked) return refuse(CU_ARR_FAILED, -1, "a direction at %.3f in a later part of the track, maybe hidden before its start, counts here too and has to go there first", plan.blocked->ppq);
    if (plan.gone.empty() && plan.made.empty()) return {};

    Commands step;
    if (!step) return cubaseRefused("edit the part");
    for (size_t i : plan.gone) {
        if (arrange::isLocked(there[i].object)) return refuse(CU_ARR_LOCKED, -1, "the direction at %.3f is locked", there[i].is.ppq);
        step.remove(arrange::eventOfObject(there[i].object), list.node());
    }
    for (const logic::Direction& d : plan.made) {
        const double at = list.positionAt(map.toSeconds(d.ppq * kTicks));
        step.insert(newDirection(t.at(d.number), d.group, list.inSeconds() ? at : arrange::snapTicks(at)), list.node());
    }
    step.commit(project.iface);

    // It holds in the range, and what held at its end still does.
    now.clear();
    for (const DirectionEvent& d : directionsIn(map, t.part.object, list, t.articulations)) now.push_back(d.is);
    const auto is = [&](const logic::Direction& d) {
        return std::any_of(now.begin(), now.end(), [&](const logic::Direction& n) { return n.number == d.number && n.group == d.group && std::fabs(n.ppq - d.ppq) <= 1e-3; });
    };
    if (now.size() != there.size() - plan.gone.size() + plan.made.size() || !std::all_of(plan.made.begin(), plan.made.end(), is)) return cubaseRefused("write the direction");
    return {};
}

} // namespace

int editDirectionSet(const CuHost* self, CuArrPartId part, int32_t number, double fromPpq, double toPpq)
{
    return arrange::editStep(self, [&](const Project& project) -> Verdict {
        Target t;
        if (Verdict v = findTarget(part, t); !v.ok()) return v;
        const Articulation* what = t.at(number);
        if (!what) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the map of the track has no articulation %d", number);
        if (!what->direction) return refuse(CU_EXPR_OTHER_SORT, -1, "\"%s\" belongs to single notes: articulationSet", what->name.c_str());
        return writeDirection(project, t, what, what->group, fromPpq, toPpq);
    });
}

int editDirectionClear(const CuHost* self, CuArrPartId part, int32_t group, double fromPpq, double toPpq)
{
    return arrange::editStep(self, [&](const Project& project) -> Verdict {
        Target t;
        if (Verdict v = findTarget(part, t); !v.ok()) return v;
        if (!t.hasGroup(group)) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the map of the track has no group %d", group);
        return writeDirection(project, t, nullptr, group, fromPpq, toPpq);
    });
}

} // namespace cucu::service::expression
