// Core service "cubays.exp.expression" v1 (sdk/include/cubays/service_expression.h): the table, and what only reads. Editing:
// service_expression_edit.cpp (Note Expression), service_expression_maps.cpp (maps and articulations). The calls into Cubase:
// service_expression_host.cpp, service_expression_maps_host.cpp.
#include <windows.h>
#include <algorithm>
#include "service_abi_logic.h"
#include "service_expression_internal.h"
#include "service_logic.h"
#include "symbols.h"

namespace cucu::service::expression {

using arrange::g_arr;

namespace {

// `out` with room for `cap`, each of the size the mod's struct has: the i-th one gets `full`.
template <class T> bool listOk(const T* out, int cap) { return cap >= 0 && (!out || !cap || abi::sizeOk(out, sizeof(T))); }
template <class T> void listOut(T* out, int cap, uint32_t size, size_t i, const T& full)
{
    if (!out || i >= static_cast<size_t>(cap)) return;
    auto* place = reinterpret_cast<T*>(reinterpret_cast<char*>(out) + i * size);
    place->structSize = size;
    abi::copyOut(place, full);
}
template <class T> uint32_t sizeOf(const T* out, int cap) { return out && cap ? out->structSize : 0; }

Verdict findMidiTrack(CuTrack track, void*& out)
{
    TrackRef t;
    if (Verdict v = arrange::findPartTrack(track, t); !v.ok()) return v;
    out = midiTrackOf(t);
    return out ? Verdict{} : refuse(CU_ARR_WRONG_KIND, -1, "this kind of track has no expression");
}

// A note as it is read: with its part, and in quarter notes.
struct Note {
    PartRef   part;
    CuArrNote is{};
    void*     event = nullptr;
};
Verdict findNote(const Project& project, CubaseTimeMap& map, CuArrPartId partId, CuArrNoteId id, Note& out)
{
    if (Verdict v = arrange::findPart(partId, out.part); !v.ok()) return v;
    void* object = g_arr.ids.objectOf(id);
    if (!object || !arrange::isChild(out.part.object, object) || !arrange::isNote(object)) return refuse(CU_ARR_GONE, -1, "the note is not in the part");
    const List list(project.iface, out.part.object);
    if (!list) return refuse(CU_ARR_FAILED, -1, "Cubase did not open the part");
    arrange::readNote(map, object, list.iface(), out.is);
    out.event = arrange::eventOfObject(object);
    return {};
}

int svcExpressionList(CuTrack track, CuExprInfo* out, int cap)
{
    if (!listOk(out, cap)) return CU_ARR_BAD_ARG;
    return arrange::reading("expressionList", [&](const Project&) -> int {
        void* own = nullptr;
        if (const Verdict v = findMidiTrack(track, own); !v.ok()) return v.status;
        const std::vector<CuExprInfo> all = offered(own);
        const uint32_t size = sizeOf(out, cap);
        for (size_t i = 0; i < all.size(); ++i) listOut(out, cap, size, i, all[i]);
        return static_cast<int>(all.size());
    });
}

std::vector<CuExprUsed> curvesOf(void* note)
{
    std::vector<CuExprUsed> all;
    for (const PointEvent& p : readPoints(pointsOf(note))) {
        auto it = std::find_if(all.begin(), all.end(), [&](const CuExprUsed& u) { return logic::sameKey(u.key, p.key); });
        if (it == all.end()) it = all.insert(all.end(), CuExprUsed{ p.key, 0, p.position == 0 });
        it->oneShot = ++it->points == 1 && it->oneShot;
    }
    return all;
}

int svcNoteInfo(CuArrPartId part, CuArrNoteId id, CuExprNote* out)
{
    if (!abi::sizeOk(out, sizeof(CuExprNote))) return CU_ARR_BAD_ARG;
    return arrange::reading("noteInfo", [&](const Project& project) -> int {
        CubaseTimeMap map(project.iface);
        Note note;
        if (const Verdict v = findNote(project, map, part, id, note); !v.ok()) return v.status;
        const List list(project.iface, note.part.object);
        CuExprNote full{};
        full.expressions = static_cast<int32_t>(curvesOf(note.event).size());
        full.lengthPpq = note.is.lengthPpq;
        full.releasePpq = logic::Distance(map, note.is.startPpq + note.is.lengthPpq, list.inSeconds()).ppqOf(releaseOf(note.event));
        abi::copyOut(out, full);
        return CU_ARR_OK;
    });
}

int svcCurveList(CuArrPartId part, CuArrNoteId id, CuExprUsed* out, int cap)
{
    if (cap < 0) return CU_ARR_BAD_ARG;
    return arrange::reading("curveList", [&](const Project& project) -> int {
        CubaseTimeMap map(project.iface);
        Note note;
        if (const Verdict v = findNote(project, map, part, id, note); !v.ok()) return v.status;
        const std::vector<CuExprUsed> all = curvesOf(note.event);
        for (size_t i = 0; out && i < all.size() && i < static_cast<size_t>(cap); ++i) out[i] = all[i];
        return static_cast<int>(all.size());
    });
}

int svcCurveGet(CuArrPartId part, CuArrNoteId id, const CuExprKey* key, CuExprPoint* out, int cap)
{
    if (cap < 0 || !logic::checkKey(key).ok()) return CU_ARR_BAD_ARG;
    return arrange::reading("curveGet", [&](const Project& project) -> int {
        CubaseTimeMap map(project.iface);
        Note note;
        if (const Verdict v = findNote(project, map, part, id, note); !v.ok()) return v.status;
        void* points = pointsOf(note.event);
        if (!points) return 0;
        const logic::Distance fromStart(map, note.is.startPpq, inSeconds(points));
        int n = 0;
        for (const PointEvent& p : readPoints(points)) {
            if (!logic::sameKey(p.key, *key)) continue;
            if (out && n < cap) out[n] = { fromStart.ppqOf(p.position), p.value, 0, 0 };
            ++n;
        }
        return n;
    });
}

// ------------------------------------------------------------------ maps
int svcMapList(CuExprMap* out, int cap)
{
    if (!listOk(out, cap)) return CU_ARR_BAD_ARG;
    return arrange::reading("mapList", [&](const Project&) -> int {
        const std::vector<void*> maps = mapsOf();
        const uint32_t size = sizeOf(out, cap);
        for (size_t i = 0; i < maps.size(); ++i) {
            CuExprMap full;
            describeMap(maps[i], full);
            listOut(out, cap, size, i, full);
        }
        return static_cast<int>(maps.size());
    });
}

int svcMapOfTrack(CuTrack track, CuExprMap* out)
{
    if (!abi::sizeOk(out, sizeof(CuExprMap))) return CU_ARR_BAD_ARG;
    return arrange::reading("mapOfTrack", [&](const Project&) -> int {
        void* own = nullptr;
        if (const Verdict v = findMidiTrack(track, own); !v.ok()) return v.status;
        void* map = mapOfTrack(own);
        if (!map) return CU_EXPR_NO_MAP;
        CuExprMap full;
        describeMap(map, full);
        abi::copyOut(out, full);
        return CU_ARR_OK;
    });
}

int svcArticulationList(const char* mapUtf8, CuExprArticulation* out, int cap)
{
    if (!mapUtf8 || !listOk(out, cap)) return CU_ARR_BAD_ARG;
    return arrange::reading("articulationList", [&](const Project&) -> int {
        void* map = nullptr;
        if (const Verdict v = findMap(mapUtf8, map); !v.ok()) return v.status;
        const std::vector<Articulation> all = articulationsOf(map);
        const uint32_t size = sizeOf(out, cap);
        for (size_t i = 0; i < all.size(); ++i) {
            CuExprArticulation full{};
            full.number = all[i].number;
            full.group = all[i].group;
            full.isDirection = all[i].direction;
            abi::copyUtf8Z(full.nameUtf8, sizeof full.nameUtf8, all[i].name);
            abi::copyUtf8Z(full.textUtf8, sizeof full.textUtf8, all[i].text);
            abi::copyUtf8Z(full.groupUtf8, sizeof full.groupUtf8, groupName(map, all[i].group));
            listOut(out, cap, size, i, full);
        }
        return static_cast<int>(all.size());
    });
}

int svcSlotList(const char* mapUtf8, CuExprSlot* out, int cap)
{
    if (!mapUtf8 || !listOk(out, cap)) return CU_ARR_BAD_ARG;
    return arrange::reading("slotList", [&](const Project&) -> int {
        void* map = nullptr;
        if (const Verdict v = findMap(mapUtf8, map); !v.ok()) return v.status;
        const int32_t count = slotCount(map);
        const uint32_t size = sizeOf(out, cap);
        for (int32_t i = 0; i < count && i < cap && out; ++i) {
            CuExprSlot full;
            readSlot(map, i, full);
            listOut(out, cap, size, static_cast<size_t>(i), full);
        }
        return count;
    });
}

// ------------------------------------------------------------------ articulations
int svcNoteArticulations(CuArrPartId part, CuArrNoteId id, int32_t* out, int cap)
{
    if (cap < 0) return CU_ARR_BAD_ARG;
    return arrange::reading("noteArticulations", [&](const Project& project) -> int {
        CubaseTimeMap time(project.iface);
        Note note;
        void* map = nullptr;
        if (const Verdict v = findNote(project, time, part, id, note); !v.ok()) return v.status;
        if (const Verdict v = findMapOf(note.part.track, map); !v.ok()) return v.status;
        const std::vector<Articulation> all = articulationsOf(map);
        const std::vector<Mark> marks = marksOn(note.event, all, true);
        for (size_t i = 0; out && i < marks.size() && i < static_cast<size_t>(cap); ++i) out[i] = marks[i].of->number;
        return static_cast<int>(marks.size());
    });
}

int svcDirectionList(CuArrPartId id, CuExprDirection* out, int cap)
{
    if (cap < 0) return CU_ARR_BAD_ARG;
    return arrange::reading("directionList", [&](const Project& project) -> int {
        PartRef part;
        void* map = nullptr;
        if (const Verdict v = arrange::findPart(id, part); !v.ok()) return v.status;
        if (const Verdict v = findMapOf(part.track, map); !v.ok()) return v.status;
        const List list(project.iface, part.object);
        if (!list) return CU_ARR_FAILED;
        CubaseTimeMap time(project.iface);
        const std::vector<Articulation> articulations = articulationsOf(map);
        const std::vector<DirectionEvent> all = directionsIn(time, part.object, list, articulations);
        for (size_t i = 0; out && i < all.size() && i < static_cast<size_t>(cap); ++i) out[i] = { all[i].is.ppq, all[i].is.number, all[i].is.group };
        return static_cast<int>(all.size());
    });
}

CuExpressionApi g_api = {
    CU_EXPRESSION_API_VERSION, sizeof(CuExpressionApi), 0, 0,
    svcExpressionList, svcNoteInfo, svcCurveList, svcCurveGet,
    svcMapList, svcMapOfTrack, svcArticulationList, svcSlotList, svcNoteArticulations, svcDirectionList,
    editCurveSet, editCurvesDelete, editReleaseSet,
    editMapLoad, editMapSet, editArticulationSet, editArticulationClear, editDirectionSet, editDirectionClear,
};

const void* initExpression(std::string& why)
{
    if (!sym::trusted()) { why = "symbol map not trusted"; return nullptr; }
    return arrange::resolveHost(why) && resolveHost(why) && resolveMaps(why) ? &g_api : nullptr;
}

} // namespace
} // namespace cucu::service::expression

namespace cucu::service {

extern const Desc kExpressionService = {
    CU_SVC_EXPRESSION_NAME, CU_EXPRESSION_API_VERSION, true, expression::initExpression, nullptr, nullptr, nullptr, nullptr,
};

} // namespace cucu::service
