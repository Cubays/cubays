// cubays.exp.arrange: a part that is about to be deleted, kept as a copy that is in no project, to be written again when
// Cubase's own Undo cannot do it any more. Never the deleted object itself: a later Undo of the deletion brings that one back,
// and it would be in the track twice. The store holds what cubays.exp.audio keeps too.
#include <algorithm>
#include <map>
#include "service_arrange_edit_internal.h"

namespace cucu::service::arrange {

namespace {

std::map<uint64_t, Kept> g_kept;
uint64_t g_lastKept = 0;

int32_t notesIn(void* part)
{
    const std::vector<void*> events = childrenOf(part);
    return static_cast<int32_t>(std::count_if(events.begin(), events.end(), isNote));
}

} // namespace

uint64_t keep(Kept what)
{
    g_kept[++g_lastKept] = std::move(what);
    return g_lastKept;
}

Kept* keptOf(const std::string& mod, uint64_t id)
{
    const auto k = g_kept.find(id);
    return k == g_kept.end() || k->second.mod != mod ? nullptr : &k->second;
}

int keepPart(const CuHost* self, CuArrPartId id, CuArrKeptPart* out)
{
    std::string mod;
    if (out) *out = 0;
    if (!out || !caller(self, mod)) return CU_ARR_BAD_ARG;
    return reading("partKeep", [&](const Project& project) -> int {
        PartRef part;
        if (const Verdict v = findPart(id, part); !v.ok()) return v.status;
        const Ref list = contextFor(project.iface, part.track.object);
        CubaseTimeMap map(project.iface);
        Ref copy = list ? copyOfPart(map, part.object, list.p, spanOf(map, part.object, list.p).start) : Ref();
        if (!copy) return CU_ARR_FAILED;
        *out = keep({ mod, std::move(copy) });
        return CU_ARR_OK;
    });
}

int editPartRestore(const CuHost* self, CuArrKeptPart kept, CuTrack track, CuArrPartId* out)
{
    if (out) *out = 0;
    return editing(self, [&](const Project& project, Edits::Edit& e) -> Verdict {
        std::string mod;
        TrackRef t;
        if (!out) return refuse(CU_ARR_BAD_ARG, -1, "no place for the part");
        const Kept* const k = caller(self, mod) ? keptOf(mod, kept) : nullptr;
        if (!k || !isPart(k->object.p)) return refuse(CU_ARR_GONE, -1, "this part is not kept any more");
        if (const Verdict v = findPartTrack(track, t); !v.ok()) return v;
        if (const Verdict v = checkLocks(t, nullptr); !v.ok()) return v;
        void* source = k->object.p;
        if (const Verdict v = checkTimeBase(source, t.object); !v.ok()) return v;
        const Ref list = contextFor(project.iface, t.object);
        if (!list) return cubaseRefused("open the track");
        CubaseTimeMap map(project.iface);
        const Span span = spanOf(map, source, list.p);
        if (const Verdict v = checkPart(span, projectEndPpq(project.iface)); !v.ok()) return v;

        Ref copy = copyOfPart(map, source, list.p, span.start);      // the kept one stays: this edit can be undone and made again
        void* object = copy.p;
        ProjectEdit step;
        if (!object || !step || !step.insert(list.p, copy)) return cubaseRefused("write the part again");
        step.commit(project.iface);
        if (!isChild(t.object, object)) return cubaseRefused("add the part to the track");
        if (!sameSpan(spanOf(map, object, list.p), span)) return cubaseRefused("put the part where it was");
        if (notesIn(object) != notesIn(source)) return cubaseRefused("write every note of the part again");
        *out = idOfNew(e, object);
        g_arr.ids.setHint(*out, track);
        return {};
    });
}

int dropKept(const CuHost* self, uint64_t kept)
{
    std::string mod;
    if (!caller(self, mod)) return CU_ARR_BAD_ARG;
    if (!keptOf(mod, kept)) return CU_ARR_GONE;
    g_kept.erase(kept);
    return CU_ARR_OK;
}

void dropAllKept() { g_kept.clear(); }

void dropKeptOf(const std::string& mod)
{
    std::erase_if(g_kept, [&](const auto& k) { return k.second.mod == mod; });
}

void leaveKept()
{
    for (auto& [id, k] : g_kept) k.object.p = nullptr;
    g_kept.clear();
}

} // namespace cucu::service::arrange
