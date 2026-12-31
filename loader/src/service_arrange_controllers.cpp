// cubays.exp.arrange: the controller events of MIDI parts (CC, pitch bend, aftertouch, poly pressure, program change), read
// and edited like notes. What may be written and what a range means: service_arrange_controllers_logic.h.
#include <windows.h>
#include <unordered_set>
#include "service_abi_logic.h"
#include "service_arrange_edit_internal.h"

namespace cucu::service::arrange {

namespace {

struct Found { CuArrController event; void* object; };

// The controllers of `part` in `range` (null: all), in the part's own order.
std::vector<Found> controllersOf(TimeMap& map, void* part, void* list, const CuArrControllerRange* range)
{
    std::vector<Found> all;
    for (void* object : childrenOf(part)) {
        Found f{ {}, object };
        if (readController(map, object, list, f.event) && (!range || isIn(*range, f.event))) all.push_back(f);
    }
    return all;
}

std::unordered_set<void*> eventsIn(void* part)
{
    const std::vector<void*> events = childrenOf(part);
    return { events.begin(), events.end() };
}

// Takes `gone` away and writes `events`, in one step. Everything is checked by now but the events themselves.
Verdict write(const Project& project, Edits::Edit& e, const PartRef& part, void* list, TimeMap& map, const std::unordered_set<void*>& gone,
              const CuArrController* events, int count, CuArrControllerId* idsOut)
{
    const double end = projectEndPpq(project.iface);
    for (int i = 0; i < count; ++i)
        if (Verdict v = checkController(events[i], end, i); !v.ok()) return v;
    if (!count && gone.empty()) return {};

    ProjectEdit step;
    if (!step) return cubaseRefused("edit the part");
    for (void* object : lastFirst(childrenOf(part.object), gone))
        if (!step.remove(list, object)) return cubaseRefused("take a controller away");
    std::vector<void*> added(static_cast<size_t>(count));
    for (int i : byPosition(events, count)) {            // Cubase looks for the place of each new event from the end of the part
        Ref event = newController(map, list, events[i]);
        added[i] = event.p;
        if (!event || !step.insert(list, event)) return cubaseRefused("create the controller", i);
    }
    step.commit(project.iface);

    const std::unordered_set<void*> there = eventsIn(part.object);
    for (void* object : gone)
        if (there.count(object)) return cubaseRefused("take a controller away");
    for (int i = 0; i < count; ++i)
        if (!there.count(added[i])) return cubaseRefused("add the controller to the part", i);
    for (int i = 0; idsOut && i < count; ++i) idsOut[i] = idOfNew(e, added[i]);
    return {};
}

} // namespace

int listControllers(CuArrPartId id, const CuArrControllerRange* range, CuArrController* out, int cap)
{
    CuArrControllerRange r{};
    if (cap < 0 || (range && !abi::copyIn(range, sizeof(CuArrControllerRange), r))) return CU_ARR_BAD_ARG;
    if (range && !checkRange(r).ok()) return CU_ARR_BAD_ARG;
    return reading("controllerList", [&](const Project& project) -> int {
        PartRef part;
        if (const Verdict v = findPart(id, part); !v.ok()) return v.status;
        const Ref list = contextFor(project.iface, part.object);
        CubaseTimeMap map(project.iface);
        std::vector<Found> all = controllersOf(map, part.object, list.p, range ? &r : nullptr);
        std::stable_sort(all.begin(), all.end(), [](const Found& a, const Found& b) { return a.event.positionPpq < b.event.positionPpq; });
        for (size_t i = 0; out && i < all.size() && i < static_cast<size_t>(cap); ++i) {
            out[i] = all[i].event;
            out[i].id = giveId(all[i].object);
        }
        return static_cast<int>(all.size());
    });
}

int editControllersAdd(const CuHost* self, CuArrPartId id, const CuArrController* events, int count, CuArrControllerId* idsOut)
{
    if (idsOut && countOk(events, count)) std::fill_n(idsOut, count, CuArrControllerId{});
    return editing(self, [&](const Project& project, Edits::Edit& e) -> Verdict {
        PartRef part;
        if (!countOk(events, count)) return refuse(CU_ARR_BAD_ARG, -1, "one call takes 0 to %d controllers", CU_ARR_CONTROLLERS_MAX);
        if (Verdict v = findOpenPart(id, part); !v.ok()) return v;
        const Ref list = contextFor(project.iface, part.object);
        if (!list) return cubaseRefused("open the part");
        CubaseTimeMap map(project.iface);
        return write(project, e, part, list.p, map, {}, events, count, idsOut);
    });
}

int editControllersReplace(const CuHost* self, CuArrPartId id, const CuArrControllerRange* range, const CuArrController* events,
                           int count, CuArrControllerId* idsOut)
{
    if (idsOut && countOk(events, count)) std::fill_n(idsOut, count, CuArrControllerId{});
    return editing(self, [&](const Project& project, Edits::Edit& e) -> Verdict {
        PartRef part;
        CuArrControllerRange r{};
        if (!countOk(events, count)) return refuse(CU_ARR_BAD_ARG, -1, "one call takes 0 to %d controllers", CU_ARR_CONTROLLERS_MAX);
        if (!abi::copyIn(range, sizeof(CuArrControllerRange), r)) return refuse(CU_ARR_BAD_ARG, -1, "no range to replace");
        if (Verdict v = checkRange(r); !v.ok()) return v;
        if (Verdict v = findOpenPart(id, part); !v.ok()) return v;
        const Ref list = contextFor(project.iface, part.object);
        if (!list) return cubaseRefused("open the part");
        CubaseTimeMap map(project.iface);
        std::unordered_set<void*> gone;
        for (const Found& f : controllersOf(map, part.object, list.p, &r)) {
            if (isLocked(f.object)) return refuse(CU_ARR_LOCKED, -1, "a controller at %.3f is locked", f.event.positionPpq);
            gone.insert(f.object);
        }
        return write(project, e, part, list.p, map, gone, events, count, idsOut);
    });
}

int editControllersDelete(const CuHost* self, CuArrPartId id, const CuArrControllerId* ids, int count)
{
    return editing(self, [&](const Project& project, Edits::Edit& e) -> Verdict {
        PartRef part;
        if (!countOk(ids, count)) return refuse(CU_ARR_BAD_ARG, -1, "one call takes 0 to %d controllers", CU_ARR_CONTROLLERS_MAX);
        if (Verdict v = findOpenPart(id, part); !v.ok()) return v;
        if (const int twice = firstDuplicate(std::vector<uint64_t>(ids, ids + count)); twice >= 0)
            return refuse(CU_ARR_BAD_ARG, twice, "the same controller is named twice");
        const std::unordered_set<void*> there = eventsIn(part.object);
        std::unordered_set<void*> gone;
        for (int i = 0; i < count; ++i) {
            void* object = g_arr.ids.objectOf(ids[i]);
            if (!object || !there.count(object) || !isController(object)) return refuse(CU_ARR_GONE, i, "the controller is not in the part");
            if (isLocked(object)) return refuse(CU_ARR_LOCKED, i, "the controller is locked");
            gone.insert(object);
        }
        const Ref list = contextFor(project.iface, part.object);
        if (!list) return cubaseRefused("open the part");
        CubaseTimeMap map(project.iface);
        return write(project, e, part, list.p, map, gone, nullptr, 0, nullptr);
    });
}

} // namespace cucu::service::arrange
