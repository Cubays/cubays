// cubays.exp.arrange: a part cut in two, several glued to one, one repeated. The cut and the glue are Cubase's own steps, for audio
// events too (cubays.exp.audio); they need no selection and no tool.
#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include "cubase.h"
#include "hooks.h"
#include "service_arrange_edit_internal.h"
#include "symbols.h"

namespace cucu::service::arrange {

// ------------------------------------------------------------------ Cubase
namespace {

struct Slots {
    int32_t glue, edit, project, contextIface, preparerSize, splitSize, listHead;
} S;

constexpr SlotNeed<Slots> kNeeds[] = {
    { &Slots::glue, "MEditMethods.vslot.glue", ".?AVMMidiTrackEditMethods@Steinberg@@", 0, "MEditMethods::glue" },
    { &Slots::glue, "MEditMethods.vslot.glue", ".?AVMInstrumentTrackEditMethods@Steinberg@@", 0, "MEditMethods::glue" },
    { &Slots::glue, "MEditMethods.vslot.glue", ".?AVMSamplerTrackEditMethods@Steinberg@@", 0, "MEditMethods::glue" },
    { &Slots::glue, "MEditMethods.vslot.glue", ".?AVMDrumTrackEditMethods@DrumTrack@Steinberg@@", 0, "MEditMethods::glue" },
    { &Slots::glue, "MEditMethods.vslot.glue", ".?AVMAudioEditMethods@Steinberg@@", 0, "MEditMethods::glue" },
};
uintptr_t g_listVtable = 0;

void* mainOf(void* context) { return static_cast<char*>(context) - S.contextIface; }

// CmLinkedList of events, which it does not own.
class EventList {
public:
    explicit EventList(const std::vector<void*>& objects)
    {
        sym::fn<void*(__fastcall*)(void*)>("CmLinkedList::baseCtor")(room_.data());     // of the base class, as every caller in Cubase finishes it itself
        room_[0] = reinterpret_cast<void*>(g_listVtable);
        auto** ends = reinterpret_cast<void**>(reinterpret_cast<char*>(room_.data()) + S.listHead);
        ends[0] = ends[1] = nullptr;
        for (void* object : objects) sym::fn<void(__fastcall*)(void*, void*)>("CmLinkedList::append")(room_.data(), eventOfObject(object));
    }
    ~EventList() { sym::fn<void(__fastcall*)(void*)>("CmLinkedList::dtor")(room_.data()); }
    EventList(const EventList&) = delete;
    EventList& operator=(const EventList&) = delete;
    void* get() { return room_.data(); }
private:
    std::array<void*, 16> room_{};        // more than it needs
};

} // namespace

namespace {

Apart g_cut, g_glue;

bool resolveCut(std::string& why)
{
    const char* const symbols[] = { "Cubase::operatorNew", "PProjectEdit::addCommand", "MSplitCommand::ctor" };
    if (!sym::allResolved(symbols, std::size(symbols), why)) { why = "missing symbols: " + why; return false; }
    return requireOff("PProjectEdit.iface", S.edit, why) && requireOff("MEditContext.iface", S.contextIface, why) && requireOff("MSplitCommand.size", S.splitSize, why);
}

bool resolveGlue(std::string& why)
{
    const char* const symbols[] = { "PProjectEdit::steps", "MCommandPreparer::ctor", "MCommandPreparer::dtor", "MContext::editMethods", "MEditMethods::glue",
                                    "CmLinkedList::baseCtor", "CmLinkedList::append", "CmLinkedList::dtor" };
    if (!sym::allResolved(symbols, std::size(symbols), why)) { why = "missing symbols: " + why; return false; }
    if (!requireOff("PProjectEdit.iface", S.edit, why) || !requireOff("MRoot.projectIface", S.project, why) || !requireOff("MEditContext.iface", S.contextIface, why) ||
        !requireOff("MCommandPreparer.size", S.preparerSize, why) || !requireOff("CmLinkedList.head", S.listHead, why)) return false;
    g_listVtable = hooks::vtablesOf(std::vector<std::pair<std::string, uint32_t>>{ { ".?AVCmLinkedList@Steinberg@@", 0u } }).front();
    return checkVtable(g_listVtable, 0, "CmLinkedList", why) && resolveSlots(S, kNeeds, why);
}

} // namespace

void resolvePieces()
{
    g_cut.look(resolveCut);
    g_glue.look(resolveGlue);
}
Verdict canCut() { return g_cut.check(); }
Verdict canGlue() { return g_glue.check(); }

Preparer::Preparer(ProjectEdit& step, void* project) : room_(static_cast<size_t>(S.preparerSize) / sizeof(std::max_align_t) + 1)
{
    void* steps = sym::fn<void*(__fastcall*)(void*, uint8_t)>("PProjectEdit::steps")(static_cast<char*>(step.iface()) - S.edit, 1);
    sym::fn<void*(__fastcall*)(void*, void*, void*, uint8_t)>("MCommandPreparer::ctor")(get(), static_cast<char*>(project) - S.project, steps, 0);
}
Preparer::~Preparer() { sym::fn<void(__fastcall*)(void*)>("MCommandPreparer::dtor")(get()); }

void addCut(ProjectEdit& step, void* trackContext, void* object, double seconds)
{
    void* memory = sym::fn<void*(__fastcall*)(size_t)>("Cubase::operatorNew")(static_cast<size_t>(S.splitSize));
    void* command = sym::fn<void*(__fastcall*)(void*, void*, void*, double)>("MSplitCommand::ctor")(memory, eventOfObject(object), mainOf(trackContext), seconds);
    sym::fn<void(__fastcall*)(void*, void*)>("PProjectEdit::addCommand")(static_cast<char*>(step.iface()) - S.edit, command);
}

bool addGlue(ProjectEdit& step, void* project, void* trackContext, const std::vector<void*>& objects)
{
    void* methods = sym::fn<void*(__fastcall*)(void*)>("MContext::editMethods")(mainOf(trackContext));
    if (!methods) return false;
    EventList list(objects);
    Preparer preparer(step, project);
    return cb::vcall<uint8_t>(methods, S.glue, preparer.get(), list.get(), mainOf(trackContext), static_cast<uint8_t>(0)) != 0;
}

// ------------------------------------------------------------------ the functions
int editPartCut(const CuHost* self, CuArrPartId id, double ppq, CuArrPartId* beforeOut, CuArrPartId* afterOut)
{
    if (beforeOut) *beforeOut = 0;
    if (afterOut) *afterOut = 0;
    return editing(self, [&](const Project& project, Edits::Edit& e) -> Verdict {
        PartRef part;
        if (Verdict v = canCut(); !v.ok()) return v;
        if (!std::isfinite(ppq)) return refuse(CU_ARR_BAD_ARG, -1, "the position is not a number");
        if (Verdict v = findOpenPart(id, part); !v.ok()) return v;
        void* track = part.track.object;
        const Ref list = contextFor(project.iface, track);
        if (!list) return cubaseRefused("open the track");
        CubaseTimeMap map(project.iface);
        const Span is = spanOf(map, part.object, list.p);
        if (Verdict v = checkCut(is, ppq); !v.ok()) return v;

        const std::vector<void*> was = childrenOf(track);
        ProjectEdit step;
        if (!step) return cubaseRefused("cut the part");
        addCut(step, list.p, part.object, map.toSeconds(ppq * kTicks));
        step.commit(project.iface);
        const std::vector<void*> now = childrenOf(track);
        void *before = nullptr, *after = nullptr;
        for (void* object : now) {
            if (std::find(was.begin(), was.end(), object) != was.end()) continue;
            const Span span = spanOf(map, object, list.p);
            if (sameSpan(span, { is.start, ppq })) before = object;
            if (sameSpan(span, { ppq, is.end })) after = object;
        }
        if (!before || !after || now.size() != was.size() + 1) return cubaseRefused("cut the part");
        const uint64_t ids[] = { idOfNew(e, before), idOfNew(e, after) };
        for (uint64_t made : ids) g_arr.ids.setHint(made, part.track.handle);
        if (beforeOut) *beforeOut = ids[0];
        if (afterOut) *afterOut = ids[1];
        return {};
    });
}

Verdict glue(const Project& project, void* track, std::vector<void*> objects, void*& made)
{
    if (Verdict v = canGlue(); !v.ok()) return v;
    const Ref list = contextFor(project.iface, track);
    if (!list) return cubaseRefused("open the track");
    CubaseTimeMap map(project.iface);
    const auto startOf = [&](void* object) { return spanOf(map, object, list.p).start; };
    std::stable_sort(objects.begin(), objects.end(), [&](void* a, void* b) { return startOf(a) < startOf(b); });
    const std::vector<void*> was = childrenOf(track);
    ProjectEdit step;
    if (!step || !addGlue(step, project.iface, list.p, objects)) return cubaseRefused("glue them");
    step.commit(project.iface);
    const std::vector<void*> now = childrenOf(track);
    made = nullptr;
    for (void* object : now)
        if (std::find(was.begin(), was.end(), object) == was.end()) made = object;
    return made && now.size() == was.size() - objects.size() + 1 ? Verdict{} : cubaseRefused("glue them");
}

int editPartsGlue(const CuHost* self, const CuArrPartId* ids, int count, CuArrPartId* out)
{
    if (out) *out = 0;
    return editing(self, [&](const Project& project, Edits::Edit& e) -> Verdict {
        if (!ids || count < 2 || count > CU_ARR_PIECES_MAX) return refuse(CU_ARR_BAD_ARG, -1, "one call takes 2 to %d parts", CU_ARR_PIECES_MAX);
        if (const int twice = firstDuplicate({ ids, ids + count }); twice >= 0) return refuse(CU_ARR_BAD_ARG, twice, "the same part is named twice");
        std::vector<void*> parts;
        TrackRef track;
        for (int i = 0; i < count; ++i) {
            PartRef part;
            if (Verdict v = findOpenPart(ids[i], part); !v.ok()) return refuse(v.status, i, "%s", v.text.c_str());
            if (i && part.track.object != track.object) return refuse(CU_ARR_WRONG_KIND, i, "the part is on another track");
            track = part.track;
            parts.push_back(part.object);
        }
        void* made = nullptr;
        if (Verdict v = glue(project, track.object, std::move(parts), made); !v.ok()) return v;
        const uint64_t id = idOfNew(e, made);
        g_arr.ids.setHint(id, track.handle);
        if (out) *out = id;
        return {};
    });
}

int editPartRepeat(const CuHost* self, CuArrPartId id, int times, double everyPpq, int shared, CuArrPartId* idsOut)
{
    if (idsOut && times > 0 && times <= CU_ARR_PIECES_MAX) std::fill_n(idsOut, times, CuArrPartId{});
    return editing(self, [&](const Project& project, Edits::Edit& e) -> Verdict {
        PartRef part;
        if (Verdict v = findPart(id, part); !v.ok()) return v;
        if (Verdict v = checkLocks(part.track, nullptr); !v.ok()) return v;
        const Ref list = contextFor(project.iface, part.track.object);
        if (!list) return cubaseRefused("open the track");
        CubaseTimeMap map(project.iface);
        const Span source = spanOf(map, part.object, list.p);
        const double every = everyPpq == 0 ? source.end - source.start : everyPpq;
        if (Verdict v = checkRepeat(source, times, every, projectEndPpq(project.iface)); !v.ok()) return v;

        ProjectEdit step;
        std::vector<void*> made;
        for (int i = 1; i <= times; ++i) {
            Ref copy = copyOfPart(map, part.object, list.p, source.start + i * every, shared != 0);
            made.push_back(copy.p);
            if (!copy || !step || !step.insert(list.p, copy)) return cubaseRefused("repeat the part", i - 1);
        }
        step.commit(project.iface);
        const std::vector<void*> now = childrenOf(part.track.object);
        for (int i = 0; i < times; ++i) {
            const Span span{ source.start + (i + 1) * every, source.end + (i + 1) * every };
            if (std::find(now.begin(), now.end(), made[i]) == now.end()) return cubaseRefused("add the copy to the track", i);
            if (!sameSpan(spanOf(map, made[i], list.p), span)) return cubaseRefused("keep the length of the part in the copy", i);
            if ((contentOf(made[i]) == contentOf(part.object)) != (shared != 0)) return cubaseRefused(shared ? "share the content of the part" : "give the copy content of its own", i);
        }
        for (int i = 0; i < times; ++i) {
            const uint64_t copy = idOfNew(e, made[i]);
            g_arr.ids.setHint(copy, part.track.handle);
            if (idsOut) idsOut[i] = copy;
        }
        return {};
    });
}

} // namespace cucu::service::arrange
