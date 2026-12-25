// Project Edit History for mods (undo.h). Hook-free: every Cubase function is reached through its vtable or called as an
// unhooked helper; each accepted push is a CubaysUndoTarget (a GActionTarget whose vtables are clones kept in this DLL,
// which stays mapped for the process) inside a plain GAction(0, 0) that IUndoManager::addDoneAction records or absorbs.
// Pure parts (entry table, levels, decisions, .pdata spans, titles): undo_logic.cpp.
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <mutex>
#include <new>
#include <utility>
#include <vector>
#include "cubase.h"
#include "hooks.h"
#include "log.h"
#include "mixer_jobs.h"
#include "mods.h"
#include "runtime.h"
#include "symbols.h"
#include "undo.h"
#include "undo_logic.h"

namespace cucu {
int hostTableOwner(const CuHost* self, std::string* id, HMODULE* module);   // api.cpp
int modCallDepth();                                                         // runtime.cpp
}

namespace cucu::undo {

using namespace undologic;

namespace {

// ------------------------------------------------------------------ Cubase pieces (checked once, available())
struct Api {
    void* (__fastcall* opNew)(size_t) = nullptr;                                 // Cubase::operatorNew (throws on OOM)
    void* (__fastcall* actionCtor)(void*, const char*, const char*) = nullptr;   // GAction::ctor(this, category, name)
    void (__fastcall* addTarget)(void*, void*, char) = nullptr;                   // GAction::addTarget(action, IActionTarget*, addRef)
    void (__fastcall* setTitle)(void*, const char16_t*) = nullptr;               // GAction::setTitle(action, title)
    void* (__fastcall* targetCtor)(void*) = nullptr;                             // GActionTarget::ctor(this)
    void (__fastcall* targetDtor)(void*) = nullptr;                              // GActionTarget::dtor(this), no free
    void* (__fastcall* activeUndoManager)() = nullptr;                           // gActionGlobals + 0x08 (IUndoManager*)
    void (__fastcall* setActiveUndoManager)(void*) = nullptr;
    uint8_t (__fastcall* actionUndo)(void*) = nullptr;                           // GAction::undo (EditStep::undo)
    void* (__fastcall* sysScopeCtor)(void*) = nullptr;                           // ChangeFollower::CallScope<SystemCallScope>::ctor
    void* (__fastcall* sysScopeDtor)(void*, uint32_t) = nullptr;                 // vslot 1 scalar deleting dtor (flags 0 -> ~CallScope)
    uintptr_t vtTarget0 = 0, vtTarget10 = 0, vtIum = 0, vtGrouping = 0, vtSysScope = 0;
    int32_t rootImpl = -1, implUndoMgr = -1, mgrIum = -1, mgrRef = -1, mgrFlags = -1, mgrOpen = -1, mgrDepth = -1;
    int32_t actSize = -1, actTargets = -1, arrCount = -1, arrClear = -1, arrAt = -1, objAddRef = -1, objRelease = -1;
    int32_t iumAddRef = -1, iumRelease = -1, iumAddDone = -1, iumUndo = -1, iumRedo = -1, iumGrouping = -1;
    int32_t grpBegin = -1, grpEnd = -1;
    uintptr_t imageBase = 0;
    size_t imageSize = 0;
    uintptr_t vtBatch = 0;        // of the bracket around several undos; 0: left out
    int32_t iumBatch = -1, batchRun = -1;
    std::vector<Span> spans;      // .pdata chunks of GUndoManager::undo / redo and GAction::undo / redo
};
Api g_api;
int g_avail = -1;                 // -1 not checked yet, 0 off, 1 on (UI thread)

template <class T> T rd(const void* p, int32_t off)
{
    T v{};
    if (p) hooks::safeCopy((const char*)p + off, &v, sizeof v);
    return v;
}
template <class T> void wr(void* p, int32_t off, T v) { *reinterpret_cast<T*>((char*)p + off) = v; }

// ------------------------------------------------------------------ the entry object
constexpr uint32_t kMagic = 0x55444E55;   // live CubaysUndoTarget
constexpr uint32_t kDead = 0x44454144;    // its deleting dtor ran
struct Target {
    void* vt0;                    // +0x00 primary vtable (clone)
    volatile int32_t ref;         // +0x08 FObject refcount
    int32_t pad0;
    void* vt10;                   // +0x10 IActionTarget vtable (clone)
    int32_t state;                // +0x18 1 done, 2 undone, 4 failed
    int32_t pad1;
    uint64_t entry;               // undologic::Entry id
    uint32_t magic;
};
static_assert(offsetof(Target, vt10) == 0x10 && offsetof(Target, state) == 0x18 && offsetof(Target, entry) == 0x20,
              "CubaysUndoTarget: GActionTarget layout (0x20 bytes) first");

// The clones: COL word at [-1], Cubase's slots, then padding slots that log and return 0 (never called by Cubase 16).
constexpr int kVt0Slots = 29, kVt10Slots = 9, kPadSlots = 8;
constexpr int kSlotDeletingDtor = 4, kSlotClone = 24, kSlotDoIt = 25, kSlotUndoIt = 26, kSlotRedoIt = 27;
constexpr int kSlotPerform = 3, kSlotDescription = 5, kSlotMerge = 6;   // IActionTarget
void* g_vt0Mem[1 + kVt0Slots + kPadSlots];
void* g_vt10Mem[1 + kVt10Slots + kPadSlots];
void** const g_vt0 = g_vt0Mem + 1;
void** const g_vt10 = g_vt10Mem + 1;

// ------------------------------------------------------------------ state (entry table, per-mod open groups, shutdown)
struct ModState {
    void* ium = nullptr;          // the IUndoManager its open levels are on (one core reference while any is open)
    std::vector<undologic::Level> levels;
    int unloading = 0;            // unloadMod / disconnect running (they can nest)
};

struct UndoState {
    Table table{ CU_UNDO_DATA_MAX, CU_UNDO_MOD_TOTAL_MAX };   // g_undoMx (a target may go on another thread)
    std::map<std::string, ModState> mods;                      // UI thread; never erased (references stay valid)
    int openLevels = 0;           // every mod's, for the cheap boundary checks
    int inUndoRedo = 0;           // a mod's undoFn / redoFn runs
    int inFree = 0;               // a mod's freeFn runs
    bool closing = false;         // a force-close runs (its own Cubase / freeFn calls come back through the boundaries)
    bool sweepPosted = false;
    int ticker = 0;
    std::atomic<bool> shuttingDown{ false };   // past stopMods: targets are only deleted
};
// Never destroyed: a late deleting dtor (MRoot torn down past DLL_PROCESS_DETACH) must not find it gone.
UndoState* const g_st = new UndoState();
LoaderMutex g_undoMx;             // never held across callMod or a Cubase call

// ------------------------------------------------------------------ Cubase calls
char* mgrOf(void* ium) { return (char*)ium - g_api.mgrIum; }
bool iumValid(void* ium) { return ium && rd<uintptr_t>(ium, 0) == g_api.vtIum; }

// The active project's IUndoManager (MRoot -> MRoot::Impl -> +0xC0), checked to be a GUndoManager's.
void* activeIum()
{
    void* root = cb::activeRoot();
    if (!root) return nullptr;
    void* impl = rd<void*>(root, g_api.rootImpl);
    void* ium = rd<void*>(impl, g_api.implUndoMgr);
    return iumValid(ium) ? ium : nullptr;
}

void* groupingOf(void* ium)
{
    void* g = cb::vcall<void*>(ium, g_api.iumGrouping);
    return g && rd<uintptr_t>(g, 0) == g_api.vtGrouping ? g : nullptr;
}
void* openAction(void* ium) { return rd<void*>(mgrOf(ium), g_api.mgrOpen); }
int groupDepth(void* ium) { return rd<int32_t>(mgrOf(ium), g_api.mgrDepth); }
bool groupOpen(void* ium) { return openAction(ium) && groupDepth(ium) >= 1; }
void* targetsOf(void* action) { return (char*)action + g_api.actTargets; }
int targetCount(void* action) { return cb::vcall<int>(targetsOf(action), g_api.arrCount); }
void clearTargets(void* action) { cb::vcall<void>(targetsOf(action), g_api.arrClear); }
void* targetAt(void* action, int i)
{
    void** slot = cb::vcall<void**>(targetsOf(action), g_api.arrAt, i);
    return slot ? *slot : nullptr;
}
bool beginGroup(void* grp) { return cb::vcall<uint8_t>(grp, g_api.grpBegin) != 0; }
bool endGroup(void* grp, const char16_t* title) { return cb::vcall<uint8_t>(grp, g_api.grpEnd, title) != 0; }
void iumAddRef(void* ium) { cb::vcall<uint32_t>(ium, g_api.iumAddRef); }
void iumRelease(void* ium) { cb::vcall<uint32_t>(ium, g_api.iumRelease); }
void objAddRef(void* obj) { cb::vcall<uint32_t>(obj, g_api.objAddRef); }
void objRelease(void* obj) { cb::vcall<uint32_t>(obj, g_api.objRelease); }

// Cubase's operator new throws std::bad_alloc when out of memory: taken here (only that C++ exception), null instead.
__declspec(noinline) void* sehAlloc(size_t n)
{
    __try { return g_api.opNew(n); }
    __except (GetExceptionCode() == 0xE06D7363 ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) { return nullptr; }
}

// A fresh GAction(0, 0) holding our one reference; null when out of memory.
void* newAction()
{
    void* a = sehAlloc((size_t)g_api.actSize);
    return a ? g_api.actionCtor(a, nullptr, nullptr) : nullptr;
}

bool isOurs(void* iActionTarget) { return iActionTarget && rd<void*>(iActionTarget, 0) == (void*)g_vt10; }
Target* targetOf(void* iActionTarget) { return reinterpret_cast<Target*>((char*)iActionTarget - 0x10); }

// ------------------------------------------------------------------ mods
ModInfo* liveMod(const std::string& id, int gen, uintptr_t module)
{
    ModInfo* m = findMod(id);
    if (!m || !m->module || m->generation != gen || (uintptr_t)m->module != module) return nullptr;
    if (m->faulted || modStopped(m->module)) return nullptr;
    return m;
}

// The title a group is committed under when its own is missing or a boundary closes it: the mod's name.
std::u16string fallbackTitle(const std::string& id)
{
    std::u16string t;
    ModInfo* m = findMod(id);
    if (m && utf8ToUtf16(m->name.c_str(), 1024, t) && !t.empty()) return t;
    utf8ToUtf16(id.c_str(), 1024, t);
    return t;
}

// freeFn runs on the UI thread through callMod, only for a mod that is still this build
// and not faulted; the core copy is freed after it.
void runFree(const Payload& p)
{
    if (p.freeFn && liveMod(p.modId, p.modGen, p.modModule)) {
        auto fn = reinterpret_cast<CuUndoFreeFn>(p.freeFn);
        ++g_st->inFree;
        callMod(p.modId, "freeFn", [&] { fn(p.data, p.size); });
        --g_st->inFree;
    }
    if (p.copyBytes) std::free(p.data);
}

void drainPending(const std::string& modId)
{
    std::vector<Payload> v;
    {
        std::lock_guard<LoaderMutex> lk(g_undoMx);
        v = g_st->table.takePending(modId);
    }
    for (auto& p : v) runFree(p);
}

// An entry whose mod can never run it again (unloaded, reloaded, faulted): its payload goes without freeFn, and it
// answers Cubase with a no-op success from now on (tombstone).
void tombstone(uint64_t id)
{
    Payload p;
    bool had;
    {
        std::lock_guard<LoaderMutex> lk(g_undoMx);
        had = g_st->table.release(id, false, &p);
    }
    if (had && p.copyBytes) std::free(p.data);
}

// ------------------------------------------------------------------ re-entrancy
// One of Cubase's undo / redo functions on this thread's stack (hook-free: return addresses against their .pdata spans).
bool undoRedoOnStack()
{
    void* frames[256];
    USHORT n = RtlCaptureStackBackTrace(1, 256, frames, nullptr);
    uintptr_t lo = g_api.imageBase, hi = g_api.imageBase + g_api.imageSize;
    for (USHORT i = 0; i < n; ++i) {
        uintptr_t a = (uintptr_t)frames[i];
        if (a > lo && a <= hi && inSpans(g_api.spans, (uint32_t)(a - 1 - lo))) return true;   // a - 1: inside the call
    }
    return false;
}

int inProgressNow()
{
    if (g_st->inUndoRedo > 0) return 1;
    if (void* ium = activeIum())
        if (rd<uint32_t>(mgrOf(ium), g_api.mgrFlags) & 1) return 1;
    return undoRedoOnStack() ? 1 : 0;
}

struct Caller {
    std::string id;
    HMODULE module = nullptr;
    int gen = 0;
};

// The checks every undo* call starts with: availability, thread, who calls, and the re-entrancy refusals.
int checkCaller(const CuHost* self, Caller& c)
{
    if (g_avail != 1) return CU_UNDO_UNAVAILABLE;
    if (!onUiThread()) return CU_UNDO_THREAD;
    if (!self) return CU_UNDO_BAD_ARG;
    int t = hostTableOwner(self, &c.id, &c.module);
    if (t < 0) return CU_UNDO_BAD_ARG;
    if (t == 0) return CU_UNDO_REENTRANT;                 // a retired table: an unloaded build's
    ModInfo* m = findMod(c.id);
    if (!m || m->module != c.module || m->faulted || modStopped(c.module)) return CU_UNDO_REENTRANT;
    auto it = g_st->mods.find(c.id);
    if (it != g_st->mods.end() && it->second.unloading > 0) return CU_UNDO_REENTRANT;
    if (g_st->shuttingDown || g_st->inFree > 0 || inProgressNow()) return CU_UNDO_REENTRANT;
    c.gen = m->generation;
    return CU_UNDO_OK;
}

// ------------------------------------------------------------------ open levels (orphan & leak enforcement)
int coreRefs(void* ium)
{
    int n = 0;
    for (auto& [id, ms] : g_st->mods)
        if (ms.ium == ium && !ms.levels.empty()) ++n;
    return n;
}

bool orphanedNow(void* ium) { return orphaned(rd<int32_t>(mgrOf(ium), g_api.mgrRef), coreRefs(ium)); }

// N1: the project closed under an open group, only the core's references keep its manager. Its tree may hold Cubase
// commands whose destructors touch the freed MRoot: never closed, cleared or released (a deliberate leak). Cubase's
// fallback manager is moved off it, every mod's levels on it are dropped, and the core's entries in it are let go
// (freeFn for mods still running), since Cubase never destroys them now.
void orphan(void* ium, const char* why)
{
    CU_LOGE("Edit History: the project of an open group is gone (%s); its undo manager %p is kept as it is, never "
            "closed or released, so the commands in it never touch the closed project", why, ium);
    if (g_api.activeUndoManager() == ium) g_api.setActiveUndoManager(nullptr);
    for (auto& [id, ms] : g_st->mods) {
        if (ms.ium != ium) continue;
        if (!ms.levels.empty()) CU_LOGE("[%s] %zu Edit History group level(s) dropped with that project", id.c_str(), ms.levels.size());
        g_st->openLevels -= (int)ms.levels.size();
        ms.levels.clear();
        ms.ium = nullptr;
    }
    for (;;) {
        Payload p;
        {
            std::lock_guard<LoaderMutex> lk(g_undoMx);
            auto v = g_st->table.liveOfIum(ium);
            if (v.empty()) break;
            g_st->table.release(v.front(), true, &p);
        }
        runFree(p);
    }
}

// Takes the mod's innermost level off the books; the manager reference goes with the last one (finish()).
struct Popped {
    void* ium = nullptr;
    bool last = false;
};
Popped popLevel(ModState& ms)
{
    Popped p{ ms.ium, false };
    ms.levels.pop_back();
    --g_st->openLevels;
    if (ms.levels.empty()) {
        p.last = true;
        ms.ium = nullptr;
    }
    return p;
}
void finish(const Popped& p)
{
    if (!p.last || !p.ium) return;
    // The project may have closed while the level was being closed (a callback broke the rules): with only the core's
    // references left (this one counted too), releasing it would run GUndoManager's dtor on a dead project (N1).
    if (orphaned(rd<int32_t>(mgrOf(p.ium), g_api.mgrRef), coreRefs(p.ium) + 1)) {
        orphan(p.ium, "its project closed while a group level was being closed");
        return;
    }
    iumRelease(p.ium);
}

// Commits the mod's `n` innermost levels (endGroup with the mod's name: committing keeps the history order and the
// modified flag), logged as an error. Only Cubase depth levels the mod opened are closed, never an outer Cubase one.
void forceClose(const std::string& id, size_t n, const char* why)
{
    auto it = g_st->mods.find(id);
    if (it == g_st->mods.end() || !n) return;
    ModState& ms = it->second;
    bool was = g_st->closing;
    g_st->closing = true;
    size_t closed = 0;
    callCore("Edit History force-close", [&] {
        std::u16string title = fallbackTitle(id);
        while (closed < n && !ms.levels.empty()) {
            void* ium = ms.ium;
            if (!ium) {                                   // never: levels always come with their manager
                g_st->openLevels -= (int)ms.levels.size();
                ms.levels.clear();
                break;
            }
            if (orphanedNow(ium)) { orphan(ium, why); break; }
            Popped p = popLevel(ms);
            ++closed;
            void* grp = groupingOf(ium);
            if (grp && groupOpen(ium)) endGroup(grp, title.c_str());
            else CU_LOGE("[%s] Edit History: the group to close was already closed by someone else", id.c_str());
            finish(p);
        }
    });
    g_st->closing = was;
    if (closed)
        CU_LOGE("[%s] Edit History group left open: %zu level(s) committed under the mod's name (%s) - begin and end a "
                "group in the same mod call", id.c_str(), closed, why);
}

// The function a code address is in (start of its primary .pdata chunk) and its image; a leaf frame without unwind data:
// the address itself.
Frame frameAt(uintptr_t rip, uintptr_t sp)
{
    Frame f{ sp, rip, 0 };
    DWORD64 base = 0;
    PRUNTIME_FUNCTION rf = rip ? RtlLookupFunctionEntry(rip - 1, &base, nullptr) : nullptr;   // inside the call: its caller
    if (!rf) return f;
    f.image = (uintptr_t)base;
    RuntimeFunction r{ rf->BeginAddress, rf->EndAddress, rf->UnwindData };
    uint32_t root = chainRoot(r, [](void* ctx, uint32_t rva, void* out, size_t n) {
        return hooks::safeCopy((const void*)((uintptr_t)ctx + rva), out, n);
    }, (void*)(uintptr_t)base);
    f.fn = (uintptr_t)base + (root ? root : rf->BeginAddress);
    return f;
}

// The frames above the caller of walkFrames (innermost first): for each, its stack pointer at the call it is in.
// Every Rip here is a return address: its function is looked up at Rip - 1 (a call ending a .pdata chunk returns to
// the next one's first byte), the unwind itself runs at Rip. The walk stays inside this thread's stack and stops when
// the stack pointer does not grow.
__declspec(noinline) size_t walkFramesRaw(Frame* out, size_t max)
{
    CONTEXT ctx{};
    RtlCaptureContext(&ctx);
    ULONG_PTR low = 0, high = 0;
    GetCurrentThreadStackLimits(&low, &high);
    size_t n = 0;
    __try {
        for (int i = 0; i < 512 && n < max; ++i) {
            DWORD64 prevSp = ctx.Rsp;
            if (ctx.Rsp < low || ctx.Rsp + 8 > high) break;
            DWORD64 base = 0;
            PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(ctx.Rip - 1, &base, nullptr);
            if (rf) {
                void* hd = nullptr;
                DWORD64 est = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, rf, &ctx, &hd, &est, nullptr);
            } else {                                      // a leaf: the return address is on top
                ctx.Rip = *reinterpret_cast<const DWORD64*>(ctx.Rsp);
                ctx.Rsp += 8;
            }
            if (!ctx.Rip || ctx.Rsp <= prevSp || ctx.Rsp < low || ctx.Rsp > high) break;
            out[n++] = { (uintptr_t)ctx.Rsp, (uintptr_t)ctx.Rip, 0 };
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return n;
}
constexpr size_t kMaxFrames = 256;
size_t walkFrames(std::vector<Frame>& v)
{
    v.resize(kMaxFrames);
    size_t n = walkFramesRaw(v.data(), v.size());
    v.resize(n);
    for (Frame& f : v) f = frameAt(f.fn, f.sp);
    return n;
}

// The posted check, the UI tick and a project change: leaked levels are committed; one whose opener still runs (a
// nested message loop inside it) waits for a later tick.
void sweep(const char* orphanWhy, const char* leakWhy)
{
    if (!onUiThread() || !g_st->openLevels || g_st->closing || g_avail != 1 || g_st->shuttingDown) return;
    // A manager whose project is gone cannot be rescued by waiting for the opener: its levels go at once, so Cubase's
    // fallback manager stops pointing at it (also while the opener still pumps messages).
    std::vector<void*> dead;
    for (auto& [id, ms] : g_st->mods)
        if (!ms.levels.empty() && ms.ium && orphanedNow(ms.ium) &&
            std::find(dead.begin(), dead.end(), ms.ium) == dead.end())
            dead.push_back(ms.ium);
    for (void* ium : dead) orphan(ium, orphanWhy);
    if (!g_st->openLevels) return;
    int depth = modCallDepth();
    std::vector<Frame> frames;
    bool walked = false;
    std::vector<std::pair<std::string, size_t>> todo;
    for (auto& [id, ms] : g_st->mods) {
        size_t n = leakedTail(ms.levels, depth, [&](const undologic::Level& l) {
            if (!walked) { walkFrames(frames); walked = true; }
            return frameLive(l, frames.data(), frames.size());
        });
        if (n) todo.emplace_back(id, n);
    }
    for (auto& [id, n] : todo) forceClose(id, n, leakWhy);
}

void closeAll(const char* why)
{
    std::vector<std::pair<std::string, size_t>> todo;
    for (auto& [id, ms] : g_st->mods)
        if (!ms.levels.empty()) todo.emplace_back(id, ms.levels.size());
    for (auto& [id, n] : todo) forceClose(id, n, why);
}

void armChecks()
{
    if (!g_st->ticker)
        g_st->ticker = addTicker([] { sweep("UI tick", "UI tick: its opener returned"); }, "edit history group check");
    if (g_st->sweepPosted) return;
    g_st->sweepPosted = true;
    postToUi([] {                                         // a core task: never skipped for a faulted mod, never purged
        g_st->sweepPosted = false;
        sweep("posted check", "posted check: its opener returned");
    });
}

// ------------------------------------------------------------------ the entry's vtable slots
void destroyTarget(Target* t, uint32_t flags)
{
    g_api.targetDtor(t);
    if (flags & 1) delete t;
}

void* __fastcall tDeletingDtor(Target* t, uint32_t flags)
{
    if (!t || t->magic != kMagic) {
        if (!g_st->shuttingDown) CU_LOGE("Edit History: deleting dtor on %p that is not a live entry - ignored", (void*)t);
        return t;
    }
    t->magic = kDead;
    uint64_t id = t->entry;
    if (g_st->shuttingDown) {                             // past stopMods: no mod call, no log, no posted work
        destroyTarget(t, flags);
        return t;
    }
    if (!onUiThread()) {                                  // deferred free on the UI thread (off-thread dtor is unexpected)
        bool deferred = false;
        {
            std::lock_guard<LoaderMutex> lk(g_undoMx);
            Payload p;
            if (g_st->table.remove(id, &p) && p.work()) {
                g_st->table.defer(std::move(p));
                deferred = true;
            }
        }
        destroyTarget(t, flags);
        CU_LOGW("Edit History: entry %llu released off the UI thread (thread %lu); its free runs on the UI thread",
                (unsigned long long)id, GetCurrentThreadId());
        if (deferred) postToUi([] { drainPending(std::string()); });
        return t;
    }
    callCore("Edit History entry release", [&] {
        Payload p;
        bool had;
        {
            std::lock_guard<LoaderMutex> lk(g_undoMx);
            had = g_st->table.remove(id, &p);
        }
        if (had) runFree(p);
    });
    destroyTarget(t, flags);
    return t;
}

void* __fastcall tClone(Target*) { return nullptr; }

uint8_t __fastcall tDoIt(Target* t)
{
    if (!g_st->shuttingDown) CU_LOGW("Edit History: Cubase asked entry %p to do itself (already done; nothing run)", (void*)t);
    return 1;
}

// After the mod's callback: a step it recorded into the guard group is discarded, and the guard closed back to where it
// was without ever inserting a step (temporary native group guard).
void closeGuard(void* ium, void* grp, int depthBefore, const std::string& id)
{
    void* open = openAction(ium);
    if (open && targetCount(open) > 0) {
        CU_LOGE("[%s] recorded Edit History inside its undo / redo callback - discarded (the change it made stays without "
                "history)", id.c_str());
        clearTargets(open);
    }
    for (int guard = 0; guard < 256; ++guard) {
        void* o = openAction(ium);
        int depth = groupDepth(ium);
        if (!o || depth <= depthBefore) break;
        if (depth == 1 && targetCount(o) > 0) clearTargets(o);
        endGroup(grp, nullptr);
    }
}

// Runs fn(ctx) inside Cubase's ChangeFollower::CallScope<SystemCallScope> (0x18A9100 / scalar deleting dtor with
// flags 0 -> ~CallScope 0x189DFE0), matching MCommand::perform (0x2712CB0) and GDeviceChange::undo / redo (0x2CF9840 /
// 0x2CF8DD0). Pushes 1 onto MixerHistory::TrackedCallListener's suppression stack for the duration of the mod callback
// so mixer / plug-in changes made during undoFn / redoFn do not add spurious MixConsole History rows; __finally keeps
// the scope balanced even if an SEH exception unwinds past callMod. UI thread only (checked by perform).
__declspec(noinline) void inSystemCallScope(void (*fn)(void*), void* ctx)
{
    alignas(16) uint8_t storage[64]{};                    // CallScope<SystemCallScope> is 0x38 bytes (0x189F330)
    g_api.sysScopeCtor(storage);
    __try {
        fn(ctx);
    } __finally {
        g_api.sysScopeDtor(storage, 0);                   // flags 0: ~CallScope without operator delete
    }
}

uint8_t perform(Target* t, bool undo)
{
    uint64_t id = t->entry;
    Entry s;
    bool tomb = false, logTomb = false;
    {
        std::lock_guard<LoaderMutex> lk(g_undoMx);
        Entry* e = g_st->table.find(id);
        if (!e) return 1;
        if (!e->alive) {
            tomb = true;
            logTomb = !e->tombLogged;
            e->tombLogged = true;
            s.modId = e->modId;
        } else {
            s = *e;
        }
    }
    if (tomb) {
        if (logTomb)
            CU_LOGI("[%s] Edit History: %s of an entry whose mod is gone - nothing to run, the step goes on",
                    s.modId.c_str(), undo ? "undo" : "redo");
        return 1;
    }
    if (!onUiThread()) {
        CU_LOGE("[%s] Edit History: %s off the UI thread - refused, the step stays", s.modId.c_str(), undo ? "undo" : "redo");
        return 0;
    }
    if (!liveMod(s.modId, s.modGen, s.modModule)) {
        CU_LOGI("[%s] Edit History: %s of an entry whose mod was unloaded or stopped - nothing to run, the step goes on",
                s.modId.c_str(), undo ? "undo" : "redo");
        tombstone(id);
        return 1;
    }
    // The guard group: while the callback runs, anything recording into this manager lands in a throwaway group (a
    // push during redo would destroy the step being redone). Not when the manager has a group open already: that is
    // undoGroupAbort's rollback, whose own throwaway group takes such pushes.
    void* ium = iumValid(s.ownerIum) ? s.ownerIum : nullptr;
    void* grp = ium ? groupingOf(ium) : nullptr;
    bool guarded = false;
    int depthBefore = 0;
    if (grp && !openAction(ium)) {
        depthBefore = groupDepth(ium);
        guarded = beginGroup(grp) && openAction(ium);
    }
    auto fn = reinterpret_cast<CuUndoFn>(undo ? s.undoFn : s.redoFn);
    struct CallCtx {
        const std::string* modId;
        const char* what;
        CuUndoFn fn;
        void* data;
        size_t size;
        int rc;
        bool ran;
    } ctx{ &s.modId, undo ? "undoFn" : "redoFn", fn, s.data, s.size, 0, false };
    ++g_st->inUndoRedo;
    inSystemCallScope([](void* raw) {
        auto* c = static_cast<CallCtx*>(raw);
        c->ran = callMod(*c->modId, c->what, [&] { c->rc = c->fn(c->data, c->size); });
    }, &ctx);
    --g_st->inUndoRedo;
    if (guarded) closeGuard(ium, grp, depthBefore, s.modId);
    if (!ctx.ran) {                                       // faulted (or skipped): it can never succeed on a retry
        tombstone(id);
        return 1;
    }
    return ctx.rc == 0 ? 1 : 0;                           // non-zero: Cubase rolls the step back and retries next time
}

uint8_t __fastcall tUndoIt(Target* t) { return t && t->magic == kMagic ? (uint8_t)perform(t, true) : 1; }
uint8_t __fastcall tRedoIt(Target* t) { return t && t->magic == kMagic ? (uint8_t)perform(t, false) : 1; }

// Cubase calls the slots directly; a core fault in there is the core's (the entry goes on as a no-op).
uint8_t __fastcall slotUndoIt(Target* t)
{
    uint8_t r = 1;
    if (g_st->shuttingDown) return 1;
    callCore("Edit History undo", [&] { r = tUndoIt(t); });
    return r;
}
uint8_t __fastcall slotRedoIt(Target* t)
{
    uint8_t r = 1;
    if (g_st->shuttingDown) return 1;
    callCore("Edit History redo", [&] { r = tRedoIt(t); });
    return r;
}

template <int N> uintptr_t __fastcall padSlot(void* self)
{
    static std::atomic<bool> once{ false };
    if (!g_st->shuttingDown && !once.exchange(true))
        CU_LOGE("Edit History: Cubase called padding slot %d of entry %p (returns 0)", N, self);
    return 0;
}
template <int... I> void fillPad0(std::integer_sequence<int, I...>) { ((g_vt0[kVt0Slots + I] = (void*)&padSlot<kVt0Slots + I>), ...); }
template <int... I> void fillPad10(std::integer_sequence<int, I...>) { ((g_vt10[kVt10Slots + I] = (void*)&padSlot<100 + kVt10Slots + I>), ...); }

// A new entry object holding one reference, state 1 (done: addTarget copies it into the GAction, addDoneAction needs 1).
Target* newTarget(uint64_t entry)
{
    Target* t = new (std::nothrow) Target{};
    if (!t) return nullptr;
    g_api.targetCtor(t);
    if ((uintptr_t)t->vt0 != g_api.vtTarget0 || (uintptr_t)t->vt10 != g_api.vtTarget10 || t->ref != 1 || t->state != 0) {
        CU_LOGE("Edit History: GActionTarget::ctor left an unexpected object (ref %d, state %d)", (int)t->ref, t->state);
        g_api.targetDtor(t);
        delete t;
        return nullptr;
    }
    t->vt0 = g_vt0;
    t->vt10 = g_vt10;
    t->state = 1;
    t->entry = entry;
    t->magic = kMagic;
    return t;
}

// ------------------------------------------------------------------ start
bool rttiIs(uintptr_t vt, uint32_t colOffset, const char* name)
{
    uintptr_t col = 0;
    uint32_t c[6]{};
    if (!vt || !hooks::safeCopy((const void*)(vt - 8), &col, sizeof col) || !hooks::safeCopy((const void*)col, c, sizeof c))
        return false;
    if (c[0] != 1 || c[1] != colOffset) return false;
    char buf[128]{};
    size_t len = strlen(name);
    if (len + 1 > sizeof buf || !hooks::safeCopy((const void*)(g_api.imageBase + c[3] + 16), buf, len + 1)) return false;
    return !memcmp(buf, name, len + 1);
}

uintptr_t slotOf(uintptr_t vt, int slot)
{
    uintptr_t v = 0;
    hooks::safeCopy((const void*)(vt + 8 * (uintptr_t)slot), &v, sizeof v);
    return v;
}

bool readImage(void* ctx, uint32_t rva, void* out, size_t n)
{
    auto* api = static_cast<const Api*>(ctx);
    if ((size_t)rva + n > api->imageSize) return false;
    memcpy(out, (const void*)(api->imageBase + rva), n);
    return true;
}

bool init(std::string& why)
{
    if (!sym::trusted()) { why = "offsets not trusted: " + sym::trustNote(); return false; }
    static const char* const kSyms[] = {
        "Cubase::operatorNew", "GAction::ctor", "GAction::addCommand", "GAction::setTitle", "EditStep::undo", "EditStep::redo",
        "GActionTarget::ctor", "GActionTarget::dtor", "GActionTarget::vftable", "GActionTarget::vftableIActionTarget",
        "GUndoManager::vftableIUndoManager", "GUndoManager::vftableGrouping", "GUndoManager::addDoneAction",
        "GCommand::perform", "GActionGlobals::activeUndoManager", "GActionGlobals::setActiveUndoManager",
        "ChangeFollower::SystemCallScope::ctor", "ChangeFollower::SystemCallScope::vftable",
    };
    std::string missing;
    if (!sym::allResolved(kSyms, sizeof kSyms / sizeof *kSyms, missing)) { why = "unresolved: " + missing; return false; }
    Api& a = g_api;
    a.opNew = sym::fn<decltype(a.opNew)>("Cubase::operatorNew");
    a.actionCtor = sym::fn<decltype(a.actionCtor)>("GAction::ctor");
    a.addTarget = sym::fn<decltype(a.addTarget)>("GAction::addCommand");
    a.setTitle = sym::fn<decltype(a.setTitle)>("GAction::setTitle");
    a.targetCtor = sym::fn<decltype(a.targetCtor)>("GActionTarget::ctor");
    a.targetDtor = sym::fn<decltype(a.targetDtor)>("GActionTarget::dtor");
    a.activeUndoManager = sym::fn<decltype(a.activeUndoManager)>("GActionGlobals::activeUndoManager");
    a.setActiveUndoManager = sym::fn<decltype(a.setActiveUndoManager)>("GActionGlobals::setActiveUndoManager");
    a.actionUndo = sym::fn<decltype(a.actionUndo)>("EditStep::undo");
    a.sysScopeCtor = sym::fn<decltype(a.sysScopeCtor)>("ChangeFollower::SystemCallScope::ctor");
    a.vtTarget0 = sym::get("GActionTarget::vftable");
    a.vtTarget10 = sym::get("GActionTarget::vftableIActionTarget");
    a.vtIum = sym::get("GUndoManager::vftableIUndoManager");
    a.vtGrouping = sym::get("GUndoManager::vftableGrouping");
    a.vtSysScope = sym::get("ChangeFollower::SystemCallScope::vftable");
    struct { const char* name; int32_t* at; } offs[] = {
        { "MRoot.impl", &a.rootImpl }, { "MRootImpl.undoManager", &a.implUndoMgr }, { "GUndoManager.iundoManager", &a.mgrIum },
        { "GUndoManager.refcount", &a.mgrRef }, { "GUndoManager.flags", &a.mgrFlags }, { "GUndoManager.openAction", &a.mgrOpen },
        { "GUndoManager.groupDepth", &a.mgrDepth }, { "GAction.size", &a.actSize }, { "GAction.targets", &a.actTargets },
        { "TArray.vslot.count", &a.arrCount }, { "TArray.vslot.clear", &a.arrClear }, { "TArray.vslot.at", &a.arrAt },
        { "FObject.vslot.addRef", &a.objAddRef }, { "FObject.vslot.release", &a.objRelease },
        { "IUndoManager.vslot.addRef", &a.iumAddRef }, { "IUndoManager.vslot.release", &a.iumRelease },
        { "IUndoManager.vslot.addDoneAction", &a.iumAddDone }, { "IUndoManager.vslot.undo", &a.iumUndo },
        { "IUndoManager.vslot.redo", &a.iumRedo }, { "IUndoManager.vslot.grouping", &a.iumGrouping },
        { "IUndoGrouping.vslot.beginGroup", &a.grpBegin }, { "IUndoGrouping.vslot.endGroup", &a.grpEnd },
    };
    for (auto& o : offs) {
        *o.at = sym::off(o.name);
        if (*o.at < 0) { why = std::string("offset missing: ") + o.name; return false; }
    }
    a.imageBase = hooks::host().base;
    a.imageSize = hooks::host().size;

    // RTTI and shape of the vtables (no entry bytes of a function are read: mods hook some of them).
    const char* kTarget = ".?AVGActionTarget@Steinberg@@";
    const char* kMgr = ".?AVGUndoManager@Steinberg@@";
    if (!rttiIs(a.vtTarget0, 0, kTarget) || !rttiIs(a.vtTarget10, 0x10, kTarget)) { why = "GActionTarget vtables: RTTI differs"; return false; }
    if (hooks::vtableSlots(a.vtTarget0) != (size_t)kVt0Slots || hooks::vtableSlots(a.vtTarget10) != (size_t)kVt10Slots) {
        why = "GActionTarget vtables: slot count differs";
        return false;
    }
    // doIt / undoIt / redoIt are the abstract base's (one purecall), perform is GActionTarget::perform, and merge is the
    // same "false" as getDescription (no auto-merge of two pushes inside Cubase's 800 ms window).
    uintptr_t pure = slotOf(a.vtTarget0, kSlotDoIt);
    if (slotOf(a.vtTarget0, kSlotUndoIt) != pure || slotOf(a.vtTarget0, kSlotRedoIt) != pure ||
        slotOf(a.vtTarget10, kSlotPerform) != sym::get("GCommand::perform") ||
        slotOf(a.vtTarget10, kSlotMerge) != slotOf(a.vtTarget10, kSlotDescription)) {
        why = "GActionTarget vtables: slots differ";
        return false;
    }
    if (!rttiIs(a.vtIum, (uint32_t)a.mgrIum, kMgr) || !rttiIs(a.vtGrouping, 0x78, kMgr)) { why = "GUndoManager vtables: RTTI differs"; return false; }
    if (hooks::vtableSlots(a.vtIum) <= (size_t)a.iumGrouping || hooks::vtableSlots(a.vtGrouping) <= (size_t)a.grpEnd) {
        why = "GUndoManager vtables: too few slots";
        return false;
    }
    if (slotOf(a.vtIum, a.iumAddDone) != sym::get("GUndoManager::addDoneAction")) { why = "IUndoManager::addDoneAction slot differs"; return false; }
    const char* kSysScope = ".?AU?$CallScope@USystemCallScope@ChangeFollower@Steinberg@@$$V@ChangeFollower@Steinberg@@";
    if (!rttiIs(a.vtSysScope, 0, kSysScope) || hooks::vtableSlots(a.vtSysScope) != 2) {
        why = "ChangeFollower::SystemCallScope vtable differs";
        return false;
    }
    a.sysScopeDtor = reinterpret_cast<decltype(a.sysScopeDtor)>(slotOf(a.vtSysScope, 1));
    if (!a.sysScopeDtor) { why = "ChangeFollower::SystemCallScope dtor slot missing"; return false; }

    // Without it several rows are undone all the same, and Cubase's windows follow each one.
    a.vtBatch = sym::get("GUndoManager::vftableBatch");
    a.iumBatch = sym::off("IUndoManager.vslot.batch");
    a.batchRun = sym::off("IUndoBatch.vslot.run");
    if (!a.vtBatch || a.iumBatch < 0 || a.batchRun < 0 || hooks::vtableSlots(a.vtIum) <= (size_t)a.iumBatch ||
        hooks::vtableSlots(a.vtBatch) <= (size_t)a.batchRun || !rttiIs(a.vtBatch, (uint32_t)sym::off("GUndoManager.batch"), kMgr)) {
        CU_LOGW("Edit History: the bracket around several undos is not as expected on this build, left out");
        a.vtBatch = 0;
    }

    // .pdata chunks of Cubase's four undo / redo functions (GUndoManager::undo/redo and EditStep::undo/redo; each is split in three chained chunks).
    auto* nt = (const IMAGE_NT_HEADERS64*)(a.imageBase + ((const IMAGE_DOS_HEADER*)a.imageBase)->e_lfanew);
    const IMAGE_DATA_DIRECTORY& ex = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (!ex.VirtualAddress || ex.Size < sizeof(RuntimeFunction) || (size_t)ex.VirtualAddress + ex.Size > a.imageSize) {
        why = "no .pdata";
        return false;
    }
    uint32_t roots[4] = {
        (uint32_t)(slotOf(a.vtIum, a.iumUndo) - a.imageBase), (uint32_t)(slotOf(a.vtIum, a.iumRedo) - a.imageBase),
        (uint32_t)(sym::get("EditStep::undo") - a.imageBase), (uint32_t)(sym::get("EditStep::redo") - a.imageBase),
    };
    a.spans = collectSpans((const RuntimeFunction*)(a.imageBase + ex.VirtualAddress), ex.Size / sizeof(RuntimeFunction), roots,
                           4, &readImage, &a);
    for (uint32_t r : roots)
        if (!inSpans(a.spans, r)) { why = "no .pdata span for a Cubase undo / redo function"; return false; }

    // The cloned GActionTarget vtables: COL word, Cubase's slots, our overrides, padding.
    if (!hooks::safeCopy((const void*)(a.vtTarget0 - 8), g_vt0Mem, sizeof(void*) * (1 + kVt0Slots)) ||
        !hooks::safeCopy((const void*)(a.vtTarget10 - 8), g_vt10Mem, sizeof(void*) * (1 + kVt10Slots))) {
        why = "GActionTarget vtables unreadable";
        return false;
    }
    fillPad0(std::make_integer_sequence<int, kPadSlots>{});
    fillPad10(std::make_integer_sequence<int, kPadSlots>{});
    g_vt0[kSlotDeletingDtor] = (void*)&tDeletingDtor;
    g_vt0[kSlotClone] = (void*)&tClone;
    g_vt0[kSlotDoIt] = (void*)&tDoIt;
    g_vt0[kSlotUndoIt] = (void*)&slotUndoIt;
    g_vt0[kSlotRedoIt] = (void*)&slotRedoIt;
    return true;
}

// ------------------------------------------------------------------ groups
// undoGroupAbort's rollback: GAction::undo of the open group while the throwaway sits in its slot. A fault that unwinds
// through it (a Cubase command's undo; a mod callback's own fault is taken inside) puts the open group and the depth
// back first, so the outer guard's exit commits the group instead of leaving the throwaway open (the throwaway leaks).
__declspec(noinline) uint8_t undoInSwap(char* mgr, void* open, int32_t saved)
{
    uint8_t r = 0;
    __try {
        r = g_api.actionUndo(open);
    } __finally {
        if (AbnormalTermination()) {
            *reinterpret_cast<void**>(mgr + g_api.mgrOpen) = open;
            *reinterpret_cast<int32_t*>(mgr + g_api.mgrDepth) = saved;
        }
    }
    return r;
}

// The level being closed by undoGroupEnd / undoGroupAbort, checked against Cubase (orphan check first, then open-group check).
enum class Close { Ok, Orphan, Gone };
Close closable(ModState& ms)
{
    if (!ms.ium || orphanedNow(ms.ium)) return Close::Orphan;
    return groupOpen(ms.ium) ? Close::Ok : Close::Gone;
}

int closeGone(const std::string& id, ModState& ms)
{
    Popped p = popLevel(ms);
    CU_LOGE("[%s] Edit History: its open group was already closed by someone else", id.c_str());
    finish(p);
    return CU_UNDO_FAILED;
}

} // namespace

// ------------------------------------------------------------------ API
bool available()
{
    if (g_avail >= 0) return g_avail == 1;
    g_avail = 0;
    std::string why;
    if (!init(why)) {
        CU_LOGW("Edit History API off on this build (undoPush etc. are NULL): %s", why.c_str());
        return false;
    }
    g_avail = 1;
    CU_LOGI("Edit History API ready (%zu .pdata spans of Cubase's undo / redo functions)", g_api.spans.size());
    return true;
}

int inProgress()
{
    if (g_avail != 1 || !onUiThread()) return 0;
    return inProgressNow();
}

int push(const CuHost* self, const char* nameUtf8, const void* data, size_t size, CuUndoFn undoFn, CuUndoFn redoFn,
         CuUndoFreeFn freeFn)
{
    Caller c;
    if (int rc = checkCaller(self, c)) return rc;
    if (!undoFn || !redoFn || (!data && size) || (data && !size && !freeFn)) return CU_UNDO_BAD_ARG;
    if (size > CU_UNDO_DATA_MAX) return CU_UNDO_TOO_LARGE;
    {
        std::lock_guard<LoaderMutex> lk(g_undoMx);
        if (!g_st->table.fits(c.id, size)) return CU_UNDO_TOO_LARGE;
    }
    void* ium = activeIum();
    if (!ium) return CU_UNDO_NO_PROJECT;
    bool inGroup = openAction(ium) != nullptr;            // absorbed: the outermost endGroup titles the step
    if (!inGroup) forgetReplaced();                       // the new row frees the ones of Redo
    std::u16string title;
    if (!inGroup && (!nameUtf8 || !utf8ToUtf16(nameUtf8, 4096, title) || title.empty())) return CU_UNDO_BAD_ARG;

    Entry e;
    e.modId = c.id;
    e.modGen = c.gen;
    e.modModule = (uintptr_t)c.module;
    e.size = size;
    e.undoFn = (void*)undoFn;
    e.redoFn = (void*)redoFn;
    e.freeFn = (void*)freeFn;
    e.ownerIum = ium;
    if (size) {
        e.data = std::malloc(size);
        if (!e.data) return CU_UNDO_FAILED;
        memcpy(e.data, data, size);
        e.copyBytes = size;
    } else {
        e.data = const_cast<void*>(data);
    }
    uint64_t id;
    {
        std::lock_guard<LoaderMutex> lk(g_undoMx);
        id = g_st->table.add(e);
    }
    if (!id) { std::free(e.copyBytes ? e.data : nullptr); return CU_UNDO_TOO_LARGE; }
    Target* t = newTarget(id);
    void* action = t ? newAction() : nullptr;
    if (!action) {                                        // nothing reached Cubase: the entry goes, freeFn never runs
        Payload p;
        {
            std::lock_guard<LoaderMutex> lk(g_undoMx);
            g_st->table.disarm(id);
            g_st->table.remove(id, &p);
        }
        if (p.copyBytes) std::free(p.data);
        if (t) { t->magic = kDead; destroyTarget(t, 1); }
        return CU_UNDO_FAILED;
    }
    g_api.addTarget(action, &t->vt10, 0);                 // adopts the target's reference
    if (!inGroup) g_api.setTitle(action, title.c_str());
    uint8_t ok = cb::vcall<uint8_t>(ium, g_api.iumAddDone, action);
    if (!ok) {
        std::lock_guard<LoaderMutex> lk(g_undoMx);
        g_st->table.disarm(id);                           // released below with the action: no freeFn
    }
    objRelease(action);                                   // ours; Maximum Undo 0 frees the entry right here (freeFn)
    if (!ok) {
        CU_LOGE("[%s] Edit History: Cubase did not take the step (addDoneAction returned 0)", c.id.c_str());
        return CU_UNDO_FAILED;
    }
    return CU_UNDO_OK;
}

int groupBegin(const CuHost* self)
{
    Caller c;
    if (int rc = checkCaller(self, c)) return rc;
    void* ium = activeIum();
    if (!ium) return CU_UNDO_NO_PROJECT;
    ModState& ms = g_st->mods[c.id];
    if (!ms.levels.empty() && ms.ium != ium) {
        forceClose(c.id, ms.levels.size(), "a group began on another project");
        if (int rc = checkCaller(self, c)) return rc;     // a freeFn run by the close may have faulted
        ium = activeIum();
        if (!ium) return CU_UNDO_NO_PROJECT;
    }
    void* grp = groupingOf(ium);
    if (!grp) return CU_UNDO_FAILED;
    if (!openAction(ium)) forgetReplaced();               // the new row frees the ones of Redo
    if (!beginGroup(grp) || !openAction(ium)) {
        CU_LOGE("[%s] Edit History: Cubase did not open the group", c.id.c_str());
        return CU_UNDO_FAILED;
    }
    if (ms.levels.empty()) {
        iumAddRef(ium);                                   // the manager outlives a project closed under the group (N1)
        ms.ium = ium;
    }
    undologic::Level l;
    l.openedAtModDepth = modCallDepth();
    if (l.openedAtModDepth == 0) {                        // outside any mod call: the opener's frame decides (sweep)
        std::vector<Frame> frames;
        walkFrames(frames);
        if (!openerFrame(frames.data(), frames.size(), (uintptr_t)c.module, l))
            CU_LOGW("[%s] undoGroupBegin: its frame was not found on the stack (closed at the next check)", c.id.c_str());
    }
    ms.levels.push_back(l);
    ++g_st->openLevels;
    armChecks();
    return CU_UNDO_OK;
}

int groupEnd(const CuHost* self, const char* nameUtf8)
{
    Caller c;
    if (int rc = checkCaller(self, c)) return rc;
    auto it = g_st->mods.find(c.id);
    if (it == g_st->mods.end() || it->second.levels.empty()) return CU_UNDO_NO_GROUP;
    ModState& ms = it->second;
    switch (closable(ms)) {
    case Close::Orphan: orphan(ms.ium, "undoGroupEnd"); return CU_UNDO_NO_PROJECT;
    case Close::Gone: return closeGone(c.id, ms);
    case Close::Ok: break;
    }
    void* ium = ms.ium;
    void* open = openAction(ium);
    std::u16string title;
    bool nameOk = nameUtf8 && utf8ToUtf16(nameUtf8, 4096, title) && !title.empty();
    EndPlan plan = endPlan(groupDepth(ium), targetCount(open), nameOk);
    Popped p = popLevel(ms);
    void* grp = groupingOf(ium);
    int rc = CU_UNDO_OK;
    if (grp) {
        if (plan == EndPlan::Commit) {
            endGroup(grp, title.c_str());
        } else if (plan == EndPlan::CommitFallback) {
            CU_LOGE("[%s] undoGroupEnd without a valid title: committed under the mod's name", c.id.c_str());
            std::u16string fb = fallbackTitle(c.id);
            endGroup(grp, fb.c_str());
            rc = CU_UNDO_BAD_ARG;
        } else {
            endGroup(grp, nullptr);                       // inner end (Cubase drops the title) or an empty group
        }
    } else {
        rc = CU_UNDO_FAILED;
    }
    finish(p);
    return rc;
}

void forgetReplaced()
{
    if (auto forget = sym::fn<void(__fastcall*)()>("MReplaceCommand::forgetAll")) forget();
}

int groupAbort(const CuHost* self, int rollback)
{
    Caller c;
    if (int rc = checkCaller(self, c)) return rc;
    auto it = g_st->mods.find(c.id);
    if (it == g_st->mods.end() || it->second.levels.empty()) return CU_UNDO_NO_GROUP;
    ModState& ms = it->second;
    switch (closable(ms)) {
    case Close::Orphan: orphan(ms.ium, "undoGroupAbort"); return CU_UNDO_NO_PROJECT;
    case Close::Gone: return closeGone(c.id, ms);
    case Close::Ok: break;
    }
    void* ium = ms.ium;
    char* mgr = mgrOf(ium);
    void* open = openAction(ium);
    int count = targetCount(open);
    // rollback 0 discards only what is all the aborting mod's own (this build's) entries.
    bool allOwn = true;
    if (!rollback)
        for (int i = 0; i < count && allOwn; ++i) {
            void* it2 = targetAt(open, i);
            if (!isOurs(it2)) { allOwn = false; break; }
            std::lock_guard<LoaderMutex> lk(g_undoMx);
            Entry* e = g_st->table.find(targetOf(it2)->entry);
            allOwn = e && e->modId == c.id && e->modGen == c.gen;
        }
    AbortPlan plan = abortPlan((int)ms.levels.size(), groupDepth(ium), count, rollback != 0, allOwn);
    void* grp = groupingOf(ium);
    if (!grp) { finish(popLevel(ms)); return CU_UNDO_FAILED; }
    std::u16string fb = fallbackTitle(c.id);
    int rc = CU_UNDO_OK;
    // The level leaves the books before Cubase closes it; for a rollback only once the undo pass is back (a fault in a
    // Cubase command's undo then leaves the level to the guard that takes it: committed at that guard's exit).
    Popped p;
    if (plan != AbortPlan::Rollback) p = popLevel(ms);
    switch (plan) {
    case AbortPlan::NestedClose:
        endGroup(grp, nullptr);                           // this level only; the enclosing group stays open
        rc = CU_UNDO_FAILED;
        break;
    case AbortPlan::DiscardEmpty:
        endGroup(grp, nullptr);
        break;
    case AbortPlan::Discard:
        clearTargets(open);                               // freeFn of the absorbed entries runs here
        endGroup(grp, nullptr);
        break;
    case AbortPlan::CommitFallback:
        CU_LOGE("[%s] undoGroupAbort(rollback 0) with a Cubase or another mod's step in the group: committed under the "
                "mod's name instead of discarding it", c.id.c_str());
        endGroup(grp, fb.c_str());
        rc = CU_UNDO_FAILED;
        break;
    case AbortPlan::Rollback: {
        // A track made in the group goes now, and a job that still waits would fault on its channel.
        if (!mixer_jobs::runWaiting()) {
            CU_LOGE("[%s] undoGroupAbort: Cubase is still in a change of the MixConsole - committed under the mod's name", c.id.c_str());
            p = popLevel(ms);
            endGroup(grp, fb.c_str());
            rc = CU_UNDO_FAILED;
            break;
        }
        // A throwaway group takes whatever the undo of the targets records (never origOpen's list mid-iteration, never
        // the tree); depth stays, so Ctrl+Z stays blocked.
        void* tmp = newAction();
        if (!tmp) {
            CU_LOGE("[%s] undoGroupAbort: out of memory for the rollback - committed under the mod's name", c.id.c_str());
            p = popLevel(ms);
            endGroup(grp, fb.c_str());
            rc = CU_UNDO_FAILED;
            break;
        }
        objAddRef(tmp);                                   // ours, besides the open-group slot's
        int saved = groupDepth(ium);
        wr<void*>(mgr, g_api.mgrOpen, tmp);
        forgetReplaced();
        uint8_t undone = undoInSwap(mgr, open, saved);    // GAction::undo: reverse order, rolls a failed pass back
        // A rule-breaking callback or ticker during the rollback may have force-closed or orphaned the group; never
        // pop an empty level or call clearTargets / endGroup on a closed or dead manager (N1).
        if (ms.levels.empty()) {
            CU_LOGE("[%s] undoGroupAbort: the group was closed or orphaned during rollback", c.id.c_str());
            return CU_UNDO_FAILED;
        }
        if (orphanedNow(ium)) {
            orphan(ium, "its project closed while rolling back a group");
            return CU_UNDO_NO_PROJECT;
        }
        p = popLevel(ms);
        void* now = openAction(ium);
        if (now == tmp) {
            if (targetCount(tmp) > 0) {
                CU_LOGE("[%s] undoGroupAbort: the rollback recorded Edit History - discarded", c.id.c_str());
                clearTargets(tmp);
            }
            objRelease(tmp);                              // the slot's
        } else {
            CU_LOGE("[%s] undoGroupAbort: the rollback closed or replaced the group", c.id.c_str());
            if (now) { clearTargets(now); objRelease(now); }
        }
        objRelease(tmp);                                  // ours
        if (groupDepth(ium) != saved) CU_LOGE("[%s] undoGroupAbort: the rollback changed the group depth", c.id.c_str());
        wr<void*>(mgr, g_api.mgrOpen, open);
        wr<int32_t>(mgr, g_api.mgrDepth, saved);
        if (undone) {
            forgetReplaced();
            clearTargets(open);                           // freeFn of the absorbed entries runs here
            endGroup(grp, nullptr);
        } else {
            CU_LOGE("[%s] undoGroupAbort: a step failed to undo (Cubase rolled the pass back) - committed under the mod's "
                    "name", c.id.c_str());
            endGroup(grp, fb.c_str());
            rc = CU_UNDO_FAILED;
        }
        break;
    }
    }
    finish(p);
    return rc;
}

// ------------------------------------------------------------------ boundaries
void callExited()
{
    if (!onUiThread() || !g_st->openLevels || g_st->closing || g_avail != 1) return;
    int depth = modCallDepth();
    std::vector<std::pair<std::string, size_t>> todo;
    for (auto& [id, ms] : g_st->mods)
        if (size_t n = exitedTail(ms.levels, depth)) todo.emplace_back(id, n);
    for (auto& [id, n] : todo) forceClose(id, n, "the mod call that opened it returned");
}

void projectChanged() { sweep("project changed", "project changed"); }

void detachOwner(const ModInfo& m)
{
    if (g_avail != 1 || !onUiThread()) return;
    auto it = g_st->mods.find(m.id);
    if (it != g_st->mods.end() && !it->second.levels.empty())
        forceClose(m.id, it->second.levels.size(), "its mod is unloaded or detached");
    drainPending(m.id);
    size_t n = 0;
    for (;;) {                                            // one at a time: a freeFn may fault (no more freeFn then)
        Payload p;
        {
            std::lock_guard<LoaderMutex> lk(g_undoMx);
            auto v = g_st->table.liveOf(m.id);
            if (v.empty()) break;
            g_st->table.release(v.front(), true, &p);
        }
        runFree(p);
        ++n;
    }
    drainPending(m.id);                                   // a target released off the UI thread meanwhile
    if (n) CU_LOGI("[%s] Edit History: %zu entr%s let go (%s); their steps stay as no-ops", m.id.c_str(), n, n == 1 ? "y" : "ies",
                   m.faulted || modStopped(m.module) ? "faulted: no freeFn" : "freeFn run");
}

Unloading::Unloading(const std::string& modId) : id_(modId) { ++g_st->mods[id_].unloading; }
Unloading::~Unloading() { --g_st->mods[id_].unloading; }

void beforeStopMods()
{
    if (g_avail != 1) return;
    closeAll("Cubays shutting down");
}

void afterStopMods()
{
    if (g_avail != 1) return;
    closeAll("Cubays shutting down (opened in CubaysModExit)");
    g_st->shuttingDown = true;
    std::vector<Payload> drop;
    {
        std::lock_guard<LoaderMutex> lk(g_undoMx);
        drop = g_st->table.takePending(std::string());
        for (uint64_t id : g_st->table.live()) {
            Payload p;
            g_st->table.release(id, false, &p);
            drop.push_back(std::move(p));
        }
    }
    for (auto& p : drop)
        if (p.copyBytes) std::free(p.data);
    if (!drop.empty()) CU_LOGI("Edit History: %zu entr%s left at shutdown are silent no-ops (no freeFn)", drop.size(),
                               drop.size() == 1 ? "y" : "ies");
}

// --- Step 2 colour service helper (custom-step2) ---
bool hasOpenGroup()
{
    if (!onUiThread()) return false;
    return g_st->openLevels > 0;
}

// ------------------------------------------------------------------ cubays.exp.arrange
bool groupOpenNow()
{
    void* ium = onUiThread() && g_avail == 1 ? activeIum() : nullptr;
    return ium && openAction(ium);
}

bool groupOpenOf(const std::string& modId)
{
    if (!onUiThread()) return false;
    auto it = g_st->mods.find(modId);
    return it != g_st->mods.end() && !it->second.levels.empty();
}

const void* openGroupAction()
{
    void* ium = onUiThread() && g_avail == 1 ? activeIum() : nullptr;
    return ium ? openAction(ium) : nullptr;
}

const void* nextRow(bool redo, std::string* titleUtf8)
{
    void* ium = onUiThread() && g_avail == 1 ? activeIum() : nullptr;
    int32_t slot = sym::off(redo ? "IUndoManager.vslot.getTopRedo" : "IUndoManager.vslot.getTopAction", -1);
    if (!ium || slot < 0) return nullptr;
    void* action = cb::vcall<void*>(ium, slot);
    if (action && titleUtf8) {
        int32_t title = sym::off("GAction.title", -1);
        *titleUtf8 = title > 0 ? cb::fstringText((char*)action + title) : std::string();
    }
    return action;
}

bool undoNextRow(const void* row)
{
    void* ium = onUiThread() && g_avail == 1 ? activeIum() : nullptr;
    int32_t blocked = sym::off("IUndoManager.vslot.isBlocked", -1);
    if (!row || !ium || blocked < 0 || cb::vcall<uint8_t>(ium, blocked) || nextRow(false) != row) return false;
    forgetReplaced();
    return cb::vcall<uint8_t>(ium, g_api.iumUndo) != 0;
}

static void* batchOf(void* ium)
{
    void* batch = g_api.vtBatch ? cb::vcall<void*>(ium, g_api.iumBatch) : nullptr;
    return batch && rd<uintptr_t>(batch, 0) == g_api.vtBatch ? batch : nullptr;
}

// Stops where the next row is not the one that is meant.
static int undoTimes(void* ium, void* batch, const void* const* rows, int count, bool& busy, bool (*goOn)())
{
    int done = 0;
    if (batch) cb::vcall<void>(batch, g_api.batchRun, uint8_t(1));
    __try {
        while (done < count) {
            busy = (done && goOn && !goOn()) || !mixer_jobs::runWaiting();      // each time: the row can take a track away
            if (busy || nextRow(false) != rows[done]) break;
            forgetReplaced();
            if (!cb::vcall<uint8_t>(ium, g_api.iumUndo)) break;
            ++done;
        }
    }
    __finally {
        if (batch) cb::vcall<void>(batch, g_api.batchRun, uint8_t(0));
    }
    return done;
}

int undoRows(const std::vector<const void*>& rows, bool& busy, bool (*goOn)())
{
    void* ium = onUiThread() && g_avail == 1 ? activeIum() : nullptr;
    const int32_t blocked = sym::off("IUndoManager.vslot.isBlocked", -1);
    busy = false;
    if (rows.empty() || !ium || blocked < 0 || cb::vcall<uint8_t>(ium, blocked)) return 0;
    return undoTimes(ium, rows.size() > 1 ? batchOf(ium) : nullptr, rows.data(), (int)rows.size(), busy, goOn);
}

static HistoryRow historyRow(void* action, bool done, long timezone)
{
    HistoryRow r;
    r.action = action;
    r.done = done;
    r.secondOfDay = undologic::localSecondOfDay(rd<int32_t>(action, sym::off("GAction.secondOfDay")), timezone);
    const int32_t title = sym::off("GAction.title", -1);
    if (title > 0) r.title = cb::fstringText((char*)action + title);
    for (int i = 0, n = targetCount(action); i < n && r.pushedBy.empty(); ++i) {
        void* target = targetAt(action, i);
        if (!isOurs(target)) continue;
        std::lock_guard<LoaderMutex> lk(g_undoMx);
        if (const undologic::Entry* e = g_st->table.find(targetOf(target)->entry); e && e->alive) r.pushedBy = e->modId;
    }
    return r;
}

void* activeManager() { return onUiThread() && g_avail == 1 ? activeIum() : nullptr; }
std::vector<HistoryRow> historyRows() { return historyRowsOf(activeManager()); }

static std::vector<HistoryRow> readRows(void* ium, bool endsOnly)
{
    const int32_t at = sym::off("GUndoManager.currentNode"), below = sym::off("GActionNode.parent"), above = sym::off("GActionNode.activeChild");
    const int32_t action = sym::off("GActionNode.action");
    std::vector<HistoryRow> rows;
    if (!ium || at < 0 || below < 0 || above < 0 || action < 0) return rows;
    void* const now = rd<void*>(mgrOf(ium), at);
    long timezone = 0;                   // Cubase's own: it uses the same C library
    _tzset();
    _get_timezone(&timezone);
    std::vector<void*> undone;
    for (void* node = rd<void*>(now, above); node; node = rd<void*>(node, above))
        if (void* a = rd<void*>(node, action)) undone.push_back(a);
    if (endsOnly && undone.size() > 2) undone.erase(undone.begin() + 1, undone.end() - 1);
    for (auto a = undone.rbegin(); a != undone.rend(); ++a) rows.push_back(historyRow(*a, false, timezone));
    for (void* node = now; node; node = rd<void*>(node, below)) {        // the last node, without a row, is the project as it was opened
        void* a = rd<void*>(node, action);
        if (!a) continue;
        rows.push_back(historyRow(a, true, timezone));
        if (endsOnly) break;
    }
    return rows;
}

HistoryRow rowOf(const void* command)
{
    const void* const target = static_cast<const char*>(command) + offsetof(Target, vt10);       // as GAction::addCommand takes it
    for (HistoryRow& r : historyRows())
        for (int i = 0, n = command ? targetCount(const_cast<void*>(r.action)) : 0; i < n; ++i)
            if (targetAt(const_cast<void*>(r.action), i) == target) return std::move(r);
    return {};
}

std::vector<HistoryRow> historyRowsOf(void* ium) { return readRows(ium, false); }
std::vector<HistoryRow> historyEndsOf(void* ium) { return readRows(ium, true); }

} // namespace cucu::undo
