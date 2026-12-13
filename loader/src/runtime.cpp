#include <windows.h>
#include <malloc.h>
#include <intrin.h>
#include <psapi.h>
#include <algorithm>
#include <atomic>
#include <deque>
#include <mutex>
#include <optional>
#include <vector>
#include <cstdio>
#include <memory>
#include "childview.h"
#include "cubase.h"
#include "embed.h"
#include "hooks.h"
#include "i18n.h"
#include "keycmd.h"
#include "log.h"
#include "manager.h"
#include "model.h"
#include "mods.h"
#include "notice.h"
#include "product.h"
#include "projectdata.h"
#include "runtime.h"
#include "snapshot.h"
#include "settings.h"
#include "skinext.h"
#include "style.h"
#include "symbols.h"
#include "tooltip.h"
#include "qc.h"
#include "topbar.h"
#include "watchdog.h"
#include "tabhost.h"
#include "inspector.h"
#include "undo.h"
#include "zonetab.h"

namespace cucu {

namespace {

HMODULE g_self = nullptr;
HWND g_dispatch = nullptr;
DWORD g_uiThread = 0;
constexpr UINT WM_CU_RUN = WM_APP + 0x31;
constexpr UINT_PTR kTickTimer = 0xCC10;

LoaderMutex g_qmx;
struct Task { std::function<void()> fn; HMODULE owner; };
std::deque<Task> g_queue;
std::atomic<bool> g_hasQueued{ false };

thread_local int g_modDepth = 0;
thread_local const std::string* g_owner = nullptr;
const std::string kNoOwner;

bool ownerAlive(HMODULE m)
{
    if (!m) return true;
    for (auto& mod : mods()) if (mod.module == m) return true;
    return false;
}

const std::string* ownerName(HMODULE m)
{
    for (auto& mod : mods()) if (mod.module && mod.module == m) return &mod.id;
    return nullptr;
}

struct Ticker { int id; std::function<void()> fn; const char* name; };
std::vector<Ticker> g_tickers;
int g_nextTicker = 1;

//// ------------------------------------------------------------------ fault guard (callGuarded)
// What the filter saw at the fault, before any unwinding. Plain data only: the filter runs on the faulting stack and
// may not allocate (the fault may be inside the heap); everything is described once the guard has returned.
constexpr int kFaultFrames = 48;

// How a fault put on a mod with hooks or patches (or in Cubase code) reached Cubase's unstable mode (enterUnstable).
enum class Unstable : uint8_t { No, CubaseDialog, CubaseDialogCut, CubasePathNoBox, Direct, AlreadyOn };

struct Fault {
    const ModInfo* owner = nullptr;    // in: callMod's owner (null: callCore)
    bool modGuard = false;             // in: a callMod guard
    DWORD64 ownSp = 0;                 // sehRun: this guard's frame (the address of its return address)
    DWORD code = 0;
    void* address = nullptr;
    DWORD nParams = 0;
    ULONG_PTR params[4]{};
    int nFrames = 0;
    int ownEnd = -1;                   // index of the first frame outside this guard (-1: not reached)
    DWORD64 frames[kFaultFrames]{};
    const ModInfo* blamed = nullptr;   // out: the mod the fault is put on (null: the core)
    const char* what = nullptr;        // in: the guard's frame name (a literal)
    HMODULE blamedModule = nullptr;    // out: its DLL (what a deferred report finds it by)
    Unstable unstable = Unstable::No;  // out: Cubase was put into unstable mode for it (hooks or patches, or inHost)
    bool inHost = false;               // out: it faulted in Cubase code the blamed mod called (Cubase frames before its own)
    bool deferred = false;             // out: its report was written for reportDeferred
    bool passedOn = false;             // out: a lock was held, passed on after it was settled
    bool updateLock = false;           // out: that lock was Cubase's UpdateHandler lock (else a loader lock)
    bool inFilter = false;             // recordFault runs for this guard (a nested call must not reuse this Fault)
    bool dialog = false;               // in: the guard around Cubase's crash dialog (cubaseDialog)
    bool resetStack = false;           // a stack overflow was caught inside the filter (never cleared): callGuarded
                                       // gives the guard page back once sehRun has returned (_resetstkoflw: not in a filter)
};

// An exception one guard passed on: every outer guard passes it on too (one dispatch hands every filter the same
// record). Cleared when a guard returns: by then it was handled somewhere, or it is not this one.
struct Passed { const EXCEPTION_RECORD* rec; DWORD code; void* address; };
thread_local Passed g_passed{};

wchar_t g_winDir[MAX_PATH]{};          // "C:\Windows\" (initFaultGuard)
int g_winDirLen = 0;

// Windows modules (their file lies under the Windows directory: System32, WinSxS, ...) and the MSVC runtime
// (wherever it was loaded from): code everyone calls through, never the one to blame. Classified by path outside
// any filter (initFaultGuard enumerates, a loader notification adds and drops) into a fixed table of image bases;
// the filter only looks up.
constexpr int kSysImages = 1024;
std::atomic<void*> g_sysImages[kSysImages];
PVOID g_dllCookie = nullptr;

bool systemPath(const wchar_t* path, int len)
{
    if (g_winDirLen && len > g_winDirLen &&
        CompareStringOrdinal(path, g_winDirLen, g_winDir, g_winDirLen, TRUE) == CSTR_EQUAL)
        return true;
    int s = len;
    while (s > 0 && path[s - 1] != L'\\') --s;
    for (const wchar_t* rt : { L"vcruntime140", L"msvcp140", L"concrt140" }) {
        int k = (int)wcslen(rt);
        if (len - s >= k && CompareStringOrdinal(path + s, k, rt, k, TRUE) == CSTR_EQUAL) return true;
    }
    return false;
}

void noteImage(void* base, const wchar_t* path, int len)
{
    if (!base || !path || !systemPath(path, len)) return;
    for (auto& e : g_sysImages) if (e.load() == base) return;
    for (auto& e : g_sysImages) { void* none = nullptr; if (e.compare_exchange_strong(none, base)) return; }
}

void forgetImage(void* base)
{
    for (auto& e : g_sysImages) { void* b = base; e.compare_exchange_strong(b, nullptr); }
}

bool systemImage(HMODULE b)
{
    for (auto& e : g_sysImages) if (e.load(std::memory_order_relaxed) == b) return true;
    return false;
}

struct LdrText { USHORT length, maxLength; PWSTR buffer; };
struct LdrDllData { ULONG flags; const LdrText* fullName; const LdrText* baseName; PVOID base; ULONG size; };
VOID CALLBACK onDllNotification(ULONG reason, const LdrDllData* d, PVOID)
{
    if (!d) return;
    if (reason == 1 && d->fullName) noteImage(d->base, d->fullName->buffer, d->fullName->length / 2);   // loaded
    else if (reason == 2) forgetImage(d->base);                                                            // unloaded
}

// Return addresses of the faulting stack (x64 unwind tables, as watchdog.cpp), so a fault in the core or a C++
// throw (raised in KERNELBASE) can be tied to the code that called it. Notes where the walk leaves the guard. It stays
// inside this thread's stack (TEB bounds) and stops at a frame that does not move up it (a broken unwind).
void walkFaultStack(const CONTEXT* at, Fault* f)
{
    ULONG_PTR low = 0, high = 0;
    GetCurrentThreadStackLimits(&low, &high);
    CONTEXT ctx = *at;
    while (f->nFrames < kFaultFrames && ctx.Rip && ctx.Rsp >= low && ctx.Rsp + 8 <= high) {
        if (f->ownEnd < 0 && ctx.Rsp >= f->ownSp) f->ownEnd = f->nFrames;
        f->frames[f->nFrames++] = ctx.Rip;
        DWORD64 sp = ctx.Rsp;
        DWORD64 imageBase = 0;
        PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(ctx.Rip, &imageBase, nullptr);
        if (!fe) { ctx.Rip = *reinterpret_cast<DWORD64*>(ctx.Rsp); ctx.Rsp += 8; continue; }
        PVOID handlerData = nullptr;
        DWORD64 establisher = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, ctx.Rip, fe, &ctx, &handlerData, &establisher, nullptr);
        if (ctx.Rsp <= sp) break;
    }
}

// Where Windows raises the stack overflow: about 8 KB (the guard page, page rounding) above the thread's stack
// guarantee, which counts as at least 8 KB (measured on Windows 11 x64, 1 MB stacks: raised 15.5-16.2 KB above the
// low limit with guarantee 0 or 8 KB, guarantee + 7.4-8.8 KB with 16, 32 and 64 KB).
constexpr ULONG_PTR kGuaranteeMin = 8 * 1024;
constexpr ULONG_PTR kOverflowBand = 8 * 1024;

// True when the caller's frame has more than `need` bytes of stack left above the band where the stack overflow is
// raised (allocation-free, for the filter).
bool stackLeft(ULONG_PTR need)
{
    ULONG_PTR low = 0, high = 0;
    GetCurrentThreadStackLimits(&low, &high);
    ULONG guarantee = 0;
    SetThreadStackGuarantee(&guarantee);               // 0 in: reads the current guarantee, changes nothing
    ULONG_PTR sp = (ULONG_PTR)_AddressOfReturnAddress();
    ULONG_PTR band = (guarantee > kGuaranteeMin ? guarantee : kGuaranteeMin) + kOverflowBand;
    return sp > low && sp - low >= band + need;
}

// Stack the walk may use below the filter's frame, past the overflow band: its CONTEXT copy and RtlLookupFunctionEntry /
// RtlVirtualUnwind take about 2 KB (painted stack), it ran without overflowing from 2.3-3.1 KB above the band (an
// access violation raised with less and less stack left); the rest is room for a slower unwind path (a dynamic
// function table's callback). With less left the walk is skipped, so a fault close to the end of the stack cannot
// overflow inside it, where the guard page would be used up; the fault is then judged with no frames (attributed):
// callMod by its address, callCore passes it on.
constexpr ULONG_PTR kWalkStackMin = 12 * 1024;

void walkFaultStackGuarded(const CONTEXT* at, Fault* f)
{
    if (!stackLeft(kWalkStackMin)) return;
    __try { walkFaultStack(at, f); }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        if (GetExceptionCode() == EXCEPTION_STACK_OVERFLOW) {   // not expected past the check above
            f->resetStack = true;                      // the guard page goes back once the guard has returned (callGuarded)
            f->nFrames = 0;
            f->ownEnd = -1;
        }
    }
}

HMODULE imageOf(const void* pc)
{
    PVOID base = nullptr;
    RtlPcToFileHeader(const_cast<PVOID>(pc), &base);
    return (HMODULE)base;
}

const ModInfo* modOfImage(HMODULE h)
{
    for (auto& m : mods()) if (m.module && m.module == h) return &m;
    return nullptr;
}

const HMODULE kOutside = (HMODULE)(ULONG_PTR)1;   // code outside every image (generated code, a hook trampoline)

// The first frame in [from, to) that is neither a system module nor the core (nor Cubase itself, when `host` is given:
// *host is then set when a Cubase frame was passed): its image (kOutside), null if none.
HMODULE firstForeign(const Fault& f, int from, int to, bool* host)
{
    HMODULE exe = (HMODULE)hooks::host().base;
    for (int i = from; i < to; ++i) {
        HMODULE b = imageOf((const void*)f.frames[i]);
        if (!b) return kOutside;
        if (b == g_self || systemImage(b)) continue;
        if (host && b == exe) { *host = true; continue; }
        return b;
    }
    return nullptr;
}

// Whose fault it is (runtime.h), judged from the frames inside this guard only (from the fault up to the guard's own
// frame; every walked frame when the walk ended before it). callMod, past system and core frames:
// - the owner's frame first: the owner's, in its own code (stack overflow or near the stack end: no walk, only a fault
//   address in the owner is taken);
// - Cubase frames first: past them (and core and system frames) the owner's frame, or the guard reached with no other
//   frame (the owner's last call into Cubase, or into a host API that called Cubase, compiled to a tail jump): the
//   owner's, in Cubase code (inHost); a bad argument it gave Cubase, which may have left Cubase's data half changed;
// - another mod, a plug-in or code outside every image first: not the owner's, passed on;
// - nothing but core frames up to the guard: the core's own code in the guarded call faulted, it is the core's; the
//   walk ended before the guard: unknown, passed on.
// callCore: nothing but system and core code inside the guard; it is then put on the mod that called into the core
// here directly (the first frame above the guard that is not the core, a host API it called), else on the core. No
// walk (stack overflow, near the stack end): passed on.
bool attributed(Fault& f)
{
    if (f.modGuard) {
        HMODULE own = f.owner ? f.owner->module : nullptr;
        if (!own) return false;
        if (!f.nFrames) {
            f.blamed = imageOf(f.address) == own ? f.owner : nullptr;
            return f.blamed != nullptr;
        }
        bool viaHost = false;
        HMODULE first = firstForeign(f, 0, f.ownEnd >= 0 ? f.ownEnd : f.nFrames, &viaHost);
        if (first == own || (!first && viaHost && f.ownEnd >= 0)) {
            f.blamed = f.owner;
            f.inHost = viaHost;
            return true;
        }
        return !first && f.ownEnd >= 0;                // the core's (blamed stays null); else not the owner's or unknown
    }
    if (f.ownEnd < 0 || firstForeign(f, 0, f.ownEnd, nullptr)) return false;
    for (int i = f.ownEnd; i < f.nFrames; ++i) {
        HMODULE b = imageOf((const void*)f.frames[i]);
        if (b == g_self) continue;
        f.blamed = b ? modOfImage(b) : nullptr;
        break;
    }
    return true;
}

LONG passOn(const EXCEPTION_RECORD* r)
{
    g_passed = { r, r->ExceptionCode, r->ExceptionAddress };
    return EXCEPTION_CONTINUE_SEARCH;
}

// What the filter found, cleared for every exception it is asked about: a guard asked again for a later exception
// (one raised while an outer filter ran) judges that one on its own frames.
void resetOut(Fault* f)
{
    f->code = 0;
    f->address = nullptr;
    f->nParams = 0;
    f->nFrames = 0;
    f->ownEnd = -1;
    f->blamed = nullptr;
    f->blamedModule = nullptr;
    f->unstable = Unstable::No;
    f->inHost = false;
    f->deferred = false;
    f->passedOn = false;
    f->updateLock = false;
}

void readRecord(EXCEPTION_POINTERS* ep, Fault* f)
{
    const EXCEPTION_RECORD* r = ep->ExceptionRecord;
    f->code = r->ExceptionCode;
    f->address = r->ExceptionAddress;
    f->nParams = r->NumberParameters < 4 ? r->NumberParameters : 4;
    for (DWORD i = 0; i < f->nParams; ++i) f->params[i] = r->ExceptionInformation[i];
    if (f->code != EXCEPTION_STACK_OVERFLOW && ep->ContextRecord) walkFaultStackGuarded(ep->ContextRecord, f);   // no stack to spare there
}

// Mods a fault was put on in a filter: their DLLs, never called again from the moment the filter decided (before the
// stack unwinds, so not while Cubase's dialog pumps messages either). Filled from the front (allocation-free), never
// emptied: a faulted build stays mapped, so its base is never reused; a reload maps a new one.
constexpr int kStopped = 32;
std::atomic<HMODULE> g_stopped[kStopped];

void noteStopped(HMODULE m)
{
    if (!m) return;
    for (auto& e : g_stopped) {
        HMODULE cur = e.load();
        if (!cur && e.compare_exchange_strong(cur, m)) return;
        if (cur == m) return;
    }
}

bool stoppedModule(HMODULE m)
{
    if (!m) return false;
    for (auto& e : g_stopped) {
        HMODULE cur = e.load(std::memory_order_relaxed);
        if (!cur) return false;
        if (cur == m) return true;
    }
    return false;
}

// Faults the filter reports itself, from the UI thread (reportDeferred: the next tick, or the guard's tail when it
// ran there): every hooked mod's fault (written before Cubase's dialog, so it is reported even when a second fault
// unwinds past the guard), a hooked mod's fault passed on with a loader lock held, a fault that ended Cubase's dialog.
// Written by the filter (allocation-free); state 0 free, 1 being written, 2 ready.
struct Deferred { std::atomic<int> state{ 0 }; Fault f; };
constexpr int kDeferred = 16;
Deferred g_deferred[kDeferred];

Deferred* reserveReport()
{
    for (auto& d : g_deferred) {
        int expected = 0;
        if (d.state.compare_exchange_strong(expected, 1)) return &d;
    }
    return nullptr;
}

void publishReport(Deferred* d, const Fault& f)
{
    if (!d) return;
    d->f = f;
    d->f.owner = d->f.blamed = nullptr;               // g_mods may move before the tick: found again by blamedModule
    d->state.store(2, std::memory_order_release);
}

// Cubase's own dialog is open on the UI thread (cubaseDialog): tickers and UI tasks wait, and a second fault
// meanwhile does not call Cubase's path again.
std::atomic<bool> g_inCubaseDialog{ false };
std::atomic<bool> g_stopping{ false };                // runtimeStop runs: Cubase is tearing down, flag only

// Cubase's box: the first dialog window created on the UI thread while its fault path runs (a thread CBT hook set
// around the call notes it), so dialogFault destroys that one and no other code's dialog. The windows of the UI
// thread are not disabled meanwhile, as Cubase's own box does not (EnableWindow from a filter sends messages through
// a kernel callback, where a fault ends the process).
HHOOK g_boxHook = nullptr;
HWND g_cubaseBox = nullptr;

bool isDialogWindow(HWND h)
{
    wchar_t cls[16];
    return GetClassNameW(h, cls, 16) && !wcscmp(cls, L"#32770");
}

LRESULT CALLBACK noteCubaseBox(int code, WPARAM w, LPARAM l)
{
    if (code == HCBT_CREATEWND && !g_cubaseBox && isDialogWindow((HWND)w)) g_cubaseBox = (HWND)w;
    return CallNextHookEx(nullptr, code, w, l);
}

// A fault while Cubase's dialog pumps messages that no inner guard took (a hooked mod's window procedure or detour,
// a plug-in, Cubase): judged on its own frames, never with the outer guard's Fault. The first frame inside this guard
// past system, core and Cubase frames is the one it is put on when it is a mod's (that mod is stopped; with hooks or
// patches, or past a Cubase frame, Cubase is unstable already). Taken here, which ends Cubase's dialog, so the outer
// fault is still settled by its own guard; inside a lock it is passed on like any other (the outer fault is reported
// anyway, cubaseDialog).
LONG dialogFault(EXCEPTION_POINTERS* ep, Fault* f)
{
    resetOut(f);
    f->updateLock = cb::faultFilterOuter() != EXCEPTION_EXECUTE_HANDLER;
    bool locked = f->updateLock || loaderLockHeldHere();
    readRecord(ep, f);
    bool viaHost = false;
    HMODULE first = f->nFrames ? firstForeign(*f, 0, f->ownEnd >= 0 ? f->ownEnd : f->nFrames, &viaHost) : imageOf(f->address);
    const ModInfo* m = first && first != kOutside ? modOfImage(first) : nullptr;
    f->blamed = m;
    f->blamedModule = m ? m->module : nullptr;
    if (m) {
        noteStopped(m->module);
        f->inHost = viaHost;
        if (m->usesHooks || m->usesPatches || viaHost) {
            if (!cb::cubaseUnstable()) cb::setCubaseUnstable();
            f->unstable = Unstable::AlreadyOn;
        }
    }
    f->passedOn = locked;
    publishReport(reserveReport(), *f);
    // Cubase's box goes now, while the stack its dialog data lives on is intact: once its loop is unwound, any message
    // to it (destroying it included) reads that dead stack (seen: a crash executing garbage a second later).
    if (g_cubaseBox && IsWindow(g_cubaseBox)) DestroyWindow(g_cubaseBox);
    g_cubaseBox = nullptr;
    return locked ? passOn(ep->ExceptionRecord) : EXCEPTION_EXECUTE_HANDLER;
}

// Cubase's own fault path for the first such fault on the UI thread, in a plain frame (no C++ objects). Its box pumps
// messages on the faulting stack: a fault there is judged and taken by dialogFault, and whatever ends it (the box
// answered, a fault taken here, a fault unwinding past) the __finally removes the box hook, sets the flag if Cubase
// did not get that far, publishes the outer fault's report and clears g_inCubaseDialog.
__declspec(noinline) void cubaseDialog(EXCEPTION_POINTERS* ep, Fault* f, Deferred* d)
{
    Fault f2;
    f2.ownSp = (DWORD64)_AddressOfReturnAddress();
    f2.what = "Cubase's crash dialog (open for another fault)";
    f2.dialog = true;
    int answered = 0;
    __try {
        g_cubaseBox = nullptr;
        g_boxHook = SetWindowsHookExW(WH_CBT, &noteCubaseBox, nullptr, GetCurrentThreadId());
        __try {
            cb::crashReport(ep);
            answered = 1;
        } __except (dialogFault(GetExceptionInformation(), &f2)) {
            // Still inside the outer guard's filter: its callGuarded gives the guard page back.
            if (f2.code == EXCEPTION_STACK_OVERFLOW || f2.resetStack) f->resetStack = true;
        }
    } __finally {
        if (g_boxHook) UnhookWindowsHookEx(g_boxHook);
        g_boxHook = nullptr;
        g_cubaseBox = nullptr;
        if (!cb::cubaseUnstable()) cb::setCubaseUnstable();
        // Cubase shows no box for a breakpoint or single step (its report skips the MessageBox for those codes).
        bool noBox = f->code == EXCEPTION_BREAKPOINT || f->code == EXCEPTION_SINGLE_STEP;
        f->unstable = !answered ? Unstable::CubaseDialogCut : noBox ? Unstable::CubasePathNoBox : Unstable::CubaseDialog;
        publishReport(d, *f);
        g_inCubaseDialog = false;
    }
}

// Cubase's unstable mode for a fault put on a mod with hooks or patches, or in Cubase code (runtime.h). In the filter, before the stack
// unwinds, allocation-free; the report (`d`) is published on every path. The first one on the UI thread goes through
// Cubase's own fault path (cubaseDialog: its dialog naming the module, a dump, CrashNotification.txt): the path, on
// the same faulting stack, that Cubase's UI loop takes for a fault nobody handled. Not for a stack overflow or with
// less than kDialogStackMin left (no stack for a modal box), on another thread (no modal box there), with a loader lock
// held (the box pumps messages and this thread could enter the locked state again), while Cubays stops (Cubase is half
// torn down), or when Cubase is unstable already (its dialog comes once per process): then the flag alone, and
// Cubays' notice tells the user.
// The box's modal loop dispatches to every Cubase window procedure and Cubase writes its dump on this stack: a quarter
// of the UI thread's 1 MB (Cubase 16's stack reserve). Not measured.
constexpr ULONG_PTR kDialogStackMin = 256 * 1024;

void enterUnstable(EXCEPTION_POINTERS* ep, Fault* f, Deferred* d, bool lockHeld)
{
    if (cb::cubaseUnstable()) {
        f->unstable = Unstable::AlreadyOn;
    } else if (!lockHeld && onUiThread() && f->code != EXCEPTION_STACK_OVERFLOW && stackLeft(kDialogStackMin) && !g_stopping &&
               cb::crashReportAvailable() && !g_inCubaseDialog.exchange(true)) {
        cubaseDialog(ep, f, d);                        // publishes
        return;
    } else {
        cb::setCubaseUnstable();
        f->unstable = Unstable::Direct;
    }
    publishReport(d, *f);
}

// The one fault rule (runtime.h), in the filter of the innermost guard. SEH asks filters from the fault outward and
// stops at the first one that takes it, so no frame outside this guard (an old EXECUTE_HANDLER wrapper above callMod,
// one added later, Cubase's UI loop) is ever asked about a fault this returns EXECUTE_HANDLER for. A fault put on a
// mod with hooks or patches, or in Cubase code it called, is settled here, before anything unwinds: the mod is stopped, its report written and
// Cubase put into its unstable mode, then the fault is taken (with a loader lock held: passed on, that already done).
LONG judgeFault(EXCEPTION_POINTERS* ep, Fault* f)
{
    const EXCEPTION_RECORD* r = ep->ExceptionRecord;
    if (g_passed.rec == r && g_passed.code == r->ExceptionCode && g_passed.address == r->ExceptionAddress)
        return EXCEPTION_CONTINUE_SEARCH;              // an inner guard passed it on
    resetOut(f);
    if (cb::faultFilterOuter() != EXCEPTION_EXECUTE_HANDLER) return passOn(r);   // inside Cubase's UpdateHandler lock: Cubase's code
    bool locked = loaderLockHeldHere();                // the unwind would leave it held: never taken
    readRecord(ep, f);
    if (!attributed(*f)) return passOn(r);             // not ours: as if unguarded
    f->blamedModule = f->blamed ? f->blamed->module : nullptr;
    if (!f->blamed || !(f->blamed->usesHooks || f->blamed->usesPatches || f->inHost))
        return locked ? passOn(r) : EXCEPTION_EXECUTE_HANDLER;
    // Hooks or patches: its detours stay in Cubase (no live unhooking), so Cubase must not run on as if nothing
    // happened. In Cubase code: Cubase's data may be half changed, hooks or not (He, 2026-11-28). Without Cubase's
    // flag (signatures missing, logged at start) the fault is passed on as before.
    if (!cb::unstableAvailable()) return passOn(r);
    noteStopped(f->blamedModule);                      // first: Cubase's dialog pumps messages
    f->passedOn = locked;
    Deferred* d = reserveReport();
    f->deferred = d != nullptr;
    enterUnstable(ep, f, d, locked);
    return locked ? passOn(r) : EXCEPTION_EXECUTE_HANDLER;
}

// A second exception raised while this guard's own filter runs (inside Cubase's dialog) comes back here as a nested
// call once it leaves that dialog's guard: it is never judged with this Fault (the outer fault's) and passed on; the
// outer fault's report is already written.
LONG recordFault(EXCEPTION_POINTERS* ep, Fault* f)
{
    if (f->inFilter) return passOn(ep->ExceptionRecord);
    f->inFilter = true;
    LONG v = judgeFault(ep, f);
    f->inFilter = false;
    return v;
}

// The one SEH trampoline: a plain frame (no C++ objects), so __try is allowed and a fault costs only fn's frames.
__declspec(noinline) bool sehRun(GuardedFn fn, void* ctx, Fault* f)
{
    f->ownSp = (DWORD64)_AddressOfReturnAddress();
    __try { fn(ctx); return true; }
    __except (recordFault(GetExceptionInformation(), f)) { return false; }
}

HMODULE moduleAt(const void* a)
{
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)a, &m);
    return m;
}

// "fault-probe.dll+0x1c0e": a mod's and the core's code under their own DLL names, not the shadow copies'.
std::string where(const void* a)
{
    HMODULE b = moduleAt(a);
    std::string name;
    if (b && b == g_self) name = "CubaysCore.dll";
    else if (b)
        for (auto& m : mods())
            if (m.module == b) { name = narrow(m.dllPath.substr(m.dllPath.find_last_of(L'\\') + 1)); break; }
    if (name.empty()) return watchdog::describe(a);
    char off[32];
    snprintf(off, sizeof off, "+0x%llx", (unsigned long long)((uintptr_t)a - (uintptr_t)b));
    return name + off;
}

// MSVC C++ exception (x64): params = magic, object, ThrowInfo*, image base; ThrowInfo holds image-relative offsets.
// The type comes from the first catchable type: ".?AVruntime_error@std@@" -> "std::runtime_error" (templates and
// other forms stay decorated).
std::string cppTypeName(const Fault& f)
{
    if (f.nParams < 4 || (f.params[0] & ~(ULONG_PTR)3) != 0x19930520 || !f.params[2] || !f.params[3]) return {};
    auto base = (const char*)f.params[3];
    int32_t cta = 0, ct = 0, td = 0;
    if (!hooks::safeCopy((const char*)f.params[2] + 12, &cta, 4) || !cta) return {};       // ThrowInfo.pCatchableTypeArray
    if (!hooks::safeCopy(base + cta + 4, &ct, 4) || !ct) return {};                        // arrayOfCatchableTypes[0]
    if (!hooks::safeCopy(base + ct + 4, &td, 4) || !td) return {};                         // CatchableType.pType
    char name[96]{};
    if (!hooks::safeCopy(base + td + 16, name, sizeof name - 1)) return {};                // TypeDescriptor.name
    name[sizeof name - 1] = 0;
    std::string d = name;
    bool plainClass = (d.rfind(".?AV", 0) == 0 || d.rfind(".?AU", 0) == 0) && d.size() > 6 &&
                      d.compare(d.size() - 2, 2, "@@") == 0 && d.find('?', 2) == std::string::npos;
    if (!plainClass) return d;
    std::string plain;
    size_t end = d.size() - 2;
    for (size_t p = 4; p < end;) {                     // scopes come innermost first
        size_t at = d.find('@', p);
        if (at == std::string::npos || at > end) at = end;
        plain = d.substr(p, at - p) + (plain.empty() ? "" : "::" + plain);
        p = at + 1;
    }
    return plain;
}

// "exception c0000005 (access violation writing 0x0) at fault-probe.dll+0x1a2b", plus the first frame in the
// mod's own module when the fault address is somewhere else (a host call it made, a C++ throw).
std::string describeFault(const Fault& f, HMODULE modModule)
{
    char buf[256];
    std::string detail;
    if (f.code == EXCEPTION_ACCESS_VIOLATION && f.nParams >= 2) {
        snprintf(buf, sizeof buf, "access violation %s 0x%llx",
                 f.params[0] == 0 ? "reading" : f.params[0] == 1 ? "writing" : "executing", (unsigned long long)f.params[1]);
        detail = buf;
    } else if (f.code == 0xE06D7363) {
        std::string type = cppTypeName(f);
        detail = "C++ exception" + (type.empty() ? std::string() : " " + type);
        if (f.nParams >= 4 && f.params[3]) {
            std::string in = where((const void*)f.params[3]);                 // the image base: "mod.dll+0x0"
            detail += " thrown in " + in.substr(0, in.find('+'));
        }
    } else if (f.code == EXCEPTION_STACK_OVERFLOW) {
        detail = "stack overflow";
    }
    snprintf(buf, sizeof buf, "exception %08lx", (unsigned long)f.code);
    std::string s = buf;
    if (!detail.empty()) s += " (" + detail + ")";
    s += " at " + where(f.address);
    if (modModule && moduleAt(f.address) != modModule)
        for (int i = 0; i < f.nFrames; ++i)
            if (moduleAt((const void*)f.frames[i]) == modModule) { s += " via " + where((const void*)f.frames[i]); break; }
    return s;
}

// Core faults: the first one is kept for the Mods page; a frame that keeps faulting (a ticker at 30 Hz) is logged
// once, then at most every 10 s with a count (per frame name; past 32 names they share the last slot). Off the UI
// thread (a plug-in's resizeView) it is only logged, all such faults sharing one limit.
std::string g_coreFault;
struct CoreFaultLog { const char* what; ULONGLONG last; int quiet; };
CoreFaultLog g_coreLog[32]{};
std::atomic<ULONGLONG> g_offUiLast{ 0 };
std::atomic<int> g_offUiQuiet{ 0 };

void reportCoreFault(const char* what, const std::string& why)
{
    ULONGLONG now = GetTickCount64();
    if (!onUiThread()) {
        ULONGLONG last = g_offUiLast.load();
        if (last && now - last < 10000) { ++g_offUiQuiet; return; }
        g_offUiLast = now;
        int quiet = g_offUiQuiet.exchange(0);
        CU_LOGE("core fault in %s (thread %lu): %s - that frame was dropped (%d more off the UI thread since the last report)",
                what, GetCurrentThreadId(), why.c_str(), quiet);
        return;
    }
    if (g_coreFault.empty()) {
        g_coreFault = std::string(what) + ": " + why;
        postToUi([] { manager::refresh(); });          // the Mods page shows it
    }
    CoreFaultLog* slot = nullptr;
    for (auto& c : g_coreLog) if (c.what && !strcmp(c.what, what)) { slot = &c; break; }
    if (!slot) for (auto& c : g_coreLog) if (!c.what) { slot = &c; slot->what = what; break; }
    if (!slot) slot = &g_coreLog[31];
    if (slot->last && now - slot->last < 10000) { ++slot->quiet; return; }
    std::string more = slot->quiet ? " (" + std::to_string(slot->quiet) + " more since the last report)" : "";
    notice::reportFault(what, 1 + slot->quiet);        // the bottom-right notice with its Restart button; its text follows these counts
    slot->last = now;
    slot->quiet = 0;
    CU_LOGE("core fault in %s: %s - that frame was dropped, Cubays keeps running degraded%s", what, why.c_str(), more.c_str());
}

// A fault put on a mod with hooks or patches, or in Cubase code (enterUnstable): the mod is marked crashed and
// detached (its hooks and patches stay in Cubase), the log says why and how Cubase reached its unstable mode, the
// notice names the mod. UI thread (from another thread it is posted).
void reportUnstable(const std::string& id, const std::string& reason, Unstable how, bool inHost)
{
    if (!onUiThread()) { postToUi([id, reason, how, inHost] { reportUnstable(id, reason, how, inHost); }); return; }
    ModInfo* m = findMod(id);
    if (!m) return;
    bool hooked = m->usesHooks || m->usesPatches;
    // The Mods page shows the reason: without hooks its status line does not mention Cubase's unstable mode.
    markFaulted(*m, hooked ? reason : reason + " - in Cubase code, so Cubase was put into its unstable mode: save, then "
                                               "restart Cubase");
    const char* path = how == Unstable::CubaseDialog    ? "through Cubase's own crash dialog, dump and CrashNotification.txt"
                     : how == Unstable::CubaseDialogCut ? "Cubase's crash path ran (dump and CrashNotification.txt as far as it "
                                                          "got) but a second fault ended its dialog"
                     : how == Unstable::CubasePathNoBox ? "through Cubase's own crash path; Cubase shows no dialog for this "
                                                          "exception code"
                     : how == Unstable::AlreadyOn       ? "it already was"
                                                        : "set directly, no Cubase dialog";
    const char* cause = hooked && inHost ? "it hooks or patches Cubase and faulted in Cubase code"
                      : hooked           ? "it hooks or patches Cubase"
                                         : "it faulted in Cubase code (Cubase's data may be half changed)";
    CU_LOGE("[%s] %s, so Cubase is now in its unstable mode (%s): saving makes a new version of the project and auto "
            "save is off - save, then restart Cubase", id.c_str(), cause, path);
    notice::report("crash:" + id, m->name, notice::Change::Crashed);
}

std::string reasonOf(const Fault& f, const std::string& why)
{
    return std::string("crashed in ") + (f.what ? f.what : "?") + (f.modGuard || f.dialog ? "" : " (a host call it made)") +
           (!f.passedOn ? "" : f.updateLock ? " inside Cubase's UpdateHandler lock (passed on)"
                                            : " with a loader lock held (passed on)") + ": " + why;
}

// The reports the filter wrote (Deferred), on the UI thread: the next tick, or a guard's tail that ran there.
void reportDeferred()
{
    for (auto& d : g_deferred) {
        if (d.state.load(std::memory_order_acquire) != 2) continue;
        Fault f = d.f;
        d.state.store(0, std::memory_order_release);
        const ModInfo* b = f.blamedModule ? modOfImage(f.blamedModule) : nullptr;
        std::string why = describeFault(f, f.blamedModule);
        if (!b) {                                      // only a fault that ended Cubase's dialog has no mod
            CU_LOGE("fault in %s, not a mod's: %s - %s", f.what ? f.what : "?", why.c_str(),
                    f.passedOn ? "passed on (a lock was held)" : "taken there, the dialog closed");
            continue;
        }
        std::string id = b->id;
        if (f.unstable != Unstable::No) reportUnstable(id, reasonOf(f, why), f.unstable, f.inHost);
        else if (ModInfo* m = findMod(id)) markFaulted(*m, reasonOf(f, why));
    }
}

} // namespace

LoaderMutex* g_loaderLocks[16];        // zero before any constructor runs (static storage)
int g_loaderLockCount = 0;

LoaderMutex::LoaderMutex()
{
    InitializeCriticalSection(&cs_);
    if (g_loaderLockCount < 16) g_loaderLocks[g_loaderLockCount++] = this;
}

bool loaderLockHeldHere()
{
    for (int i = 0; i < g_loaderLockCount; ++i) if (g_loaderLocks[i]->heldHere()) return true;
    return false;
}

const std::string& coreFault() { return g_coreFault; }

bool modStopped(HMODULE image)
{
    return stoppedModule(image);
}

bool callGuarded(const std::string* owner, const char* what, GuardedFn fn, void* ctx)
{
    std::string id = owner ? *owner : std::string();   // the caller's string may go inside the call (a controller destroyed in onValue)
    Fault f;
    // The loader's own views (owner "cubays": tab host, Mods tab, notice, settings page) run the core's code: core rules.
    f.modGuard = owner != nullptr && id != product::kId;
    f.what = what;
    f.owner = f.modGuard ? findMod(id) : nullptr;      // g_mods does not change under a mod frame (loads run outside them)
    if (f.owner && (f.owner->faulted || stoppedModule(f.owner->module)))
        return false;                                  // stopped after a fault: never called again this session
    bool ok;
    {
        int depth = g_modDepth;
        const std::string* prev = g_owner;
        std::optional<ModCall> mc;
        if (owner) mc.emplace(&id);
        ok = sehRun(fn, ctx, &f);
        g_passed = {};                                 // whatever an inner guard passed on was handled, or is gone
        if (!ok) {                                     // ModCalls in the unwound frames may not have run their destructors
            g_modDepth = depth + (owner ? 1 : 0);
            g_owner = owner ? &id : prev;
        }
    }
    if (ok) {
        undo::callExited();                            // an Edit History group the call left open is committed now
        return true;
    }
    // Put the guard page back, or the next overflow kills the process: the fault taken, or one the filter caught.
    if (f.code == EXCEPTION_STACK_OVERFLOW || f.resetStack) _resetstkoflw();
    // The mod it is put on: callMod's owner, or the mod that called the host API a callCore guards.
    std::string blamedId = f.blamed ? f.blamed->id : std::string();
    ModInfo* m = f.blamed ? findMod(blamedId) : nullptr;
    std::string why = describeFault(f, m ? m->module : nullptr);
    if (f.unstable != Unstable::No) {                  // its report was written in the filter (it survives a second fault)
        if (!f.deferred) reportUnstable(blamedId, reasonOf(f, why), f.unstable, f.inHost);
        else if (onUiThread()) reportDeferred();       // else the next tick
    }
    else if (m) markFaulted(*m, reasonOf(f, why));
    else reportCoreFault(what, owner ? why + " (" + id + ")" : why);
    undo::callExited();                                // after the guard page is back and the mod marked: no freeFn of it
    return false;
}

namespace {

// The Windows directory and the system image table (before any guard runs): a loader notification keeps the table
// current, then the modules already loaded are classified.
void initFaultGuard()
{
    UINT n = GetSystemWindowsDirectoryW(g_winDir, MAX_PATH - 1);
    if (!n || n >= MAX_PATH - 1) return;
    if (g_winDir[n - 1] != L'\\') g_winDir[n++] = L'\\';
    g_winDir[n] = 0;
    g_winDirLen = (int)n;
    using RegisterFn = LONG(NTAPI*)(ULONG, decltype(&onDllNotification), PVOID, PVOID*);
    if (auto reg = (RegisterFn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "LdrRegisterDllNotification"))
        if (reg(0, &onDllNotification, nullptr, &g_dllCookie) != 0) g_dllCookie = nullptr;
    if (!g_dllCookie) CU_LOGW("fault guard: no DLL load notification; modules loaded later count as not system");
    std::vector<HMODULE> loaded(1024);
    DWORD bytes = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), loaded.data(), (DWORD)(loaded.size() * sizeof(HMODULE)), &bytes)) return;
    wchar_t path[MAX_PATH];
    for (DWORD i = 0; i < bytes / sizeof(HMODULE) && i < loaded.size(); ++i) {
        DWORD len = GetModuleFileNameW(loaded[i], path, MAX_PATH);
        if (len && len < MAX_PATH) noteImage(loaded[i], path, (int)len);
    }
}

void stopFaultGuard()
{
    using UnregisterFn = LONG(NTAPI*)(PVOID);
    if (!g_dllCookie) return;
    if (auto unreg = (UnregisterFn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "LdrUnregisterDllNotification"))
        unreg(g_dllCookie);
    g_dllCookie = nullptr;
}

void runTask(Task& t)
{
    if (!ownerAlive(t.owner)) return;                 // its mod was unloaded
    // Only mod work counts as a mod frame; loader tasks (manager actions) are the
    // ones allowed to load/unload mods.
    if (t.owner) {
        if (const std::string* id = ownerName(t.owner)) callMod(*id, "posted task", t.fn);
        return;
    }
    callCore("UI task", t.fn);
}

void drain()
{
    // Never run tasks from inside a nested message loop pumped by mod code: a
    // task may unload that very mod. The tick timer retries.
    if (g_modDepth > 0) return;
    for (;;) {
        Task t;
        {
            std::lock_guard<LoaderMutex> lk(g_qmx);
            if (g_queue.empty()) {
                g_hasQueued.store(false, std::memory_order_release);
                return;
            }
            t = std::move(g_queue.front());
            g_queue.pop_front();
            if (g_queue.empty()) g_hasQueued.store(false, std::memory_order_release);
        }
        runTask(t);
        if (g_modDepth > 0) return;
    }
}

LRESULT CALLBACK dispatchProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    // While Cubase's crash dialog pumps messages on a faulting stack, none of the core's own work runs there.
    if (m == WM_CU_RUN) { if (!g_inCubaseDialog) drain(); return 0; }
    if (m == WM_TIMER && w == kTickTimer) {
        watchdog::beat();
        if (g_inCubaseDialog) return 0;
        reportDeferred();
        bool pending;
        { std::lock_guard<LoaderMutex> lk(g_qmx); pending = !g_queue.empty(); }
        if (pending) drain();
        auto copy = g_tickers;
        for (auto& t : copy)
            callCore(t.name, t.fn);                       // a fault: logged rate-limited, the ticker stays (runtime.h)
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

void createDispatcher()
{
    WNDCLASSEXW wc{ sizeof wc };
    wc.lpfnWndProc = dispatchProc;
    wc.hInstance = g_self;
    wc.lpszClassName = L"CubaysDispatch";
    RegisterClassExW(&wc);
    g_dispatch = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, g_self, nullptr);
    g_uiThread = GetCurrentThreadId();
    SetTimer(g_dispatch, kTickTimer, 33, nullptr);
}

// Merge every enabled mod's skin XML into the current skin description.
// onlyMissing: skip fragments whose templates are all still present.
void mergeModSkins(bool onlyMissing)
{
    for (auto& m : mods()) {
        if (!m.enabled || !m.compatible) continue;
        for (auto& f : m.skin) {
            if (f.virtualPath.size() < 4 || f.virtualPath.compare(f.virtualPath.size() - 4, 4, ".xml") != 0) continue;
            if (onlyMissing) {
                bool missing = false;
                for (auto& t : cb::templateNames(f.bytes.c_str())) missing |= !cb::skinHasTemplate(t.c_str());
                if (!missing) continue;
            }
            if (cb::skinAddXml(f.bytes.c_str())) CU_LOGI("[%s] skin %s merged", m.id.c_str(), f.virtualPath.c_str());
            else { m.error = "skin XML did not parse: " + f.virtualPath; CU_LOGE("[%s] %s", m.id.c_str(), m.error.c_str()); }
        }
    }
}

// A skin switch or "ReloadDescription" installs a fresh description without our
// templates; put them back right after Cubase swaps it in.
using SetDescriptionFn = void(__fastcall*)(void* wizard, void* desc);
SetDescriptionFn g_origSetDescription = nullptr;
bool g_skinsMerged = false, g_inReinject = false;

void __fastcall hkSetDescription(void* wizard, void* desc)
{
    g_origSetDescription(wizard, desc);
    if (!desc || !g_skinsMerged || g_inReinject) return;
    g_inReinject = true;
    callCore("skin reinject", [] {                // a core fault stops here, so the flag below is cleared
        cb::skinDefineCondition("cubays");
        mergeModSkins(true);
        skinext::reinject();
        settings::reinject();
    });
    g_inReinject = false;
}

// Runs from the first message Cubase pumps after starting its services: the skin
// is loaded, no project window exists yet, so lower-zone tabs register before any
// zone is built.
void lateStart()
{
    if (!cb::ready()) {
        // Safe mode: nothing that touches Cubase's internals runs (no hooks, no tabs, no
        // mods), so an unverified build can only lose Cubays, never misbehave.
        CU_LOGE("Cubays inactive - %s", cb::missing().c_str());
        CU_LOGE("To enable it for this build: verify it (tools\\re\\verify_syms.py) and add maps\\<version>.json with \"build\"");
        return;
    }
    // Each step is its own guarded frame: a core fault in one is logged (the Mods page says degraded) and the steps
    // that do not need it still run. A step that needs a failed one is skipped (logged); the core hooks a failed step
    // created stay disabled (hooks::holdCoreHooksFrom), the others are enabled. "Cubays ready" only when all ran.
    enum Step : unsigned { Skin = 1, Model = 2, Embed = 4, TabHost = 8, Mods = 16 };
    unsigned failed = 0;
    std::string notRun;
    auto step = [&](const char* what, unsigned self, unsigned needs, void (*fn)()) {
        if (failed & needs) {
            CU_LOGW("%s skipped: a step it needs faulted", what);
            failed |= self;
            notRun += std::string(notRun.empty() ? "" : ", ") + what;
            return;
        }
        size_t mark = hooks::coreHookMark();
        if (callCore(what, fn)) return;
        hooks::holdCoreHooksFrom(mark);
        failed |= self;
        notRun += std::string(notRun.empty() ? "" : ", ") + what;
    };
    step("lateStart skin", Skin, 0, [] {
        cb::skinDefineCondition("cubays");
        g_skinsMerged = true;          // loadMod() merges each mod's skin XML
        if (uintptr_t sd = sym::get("UIWizard::setDescription"))
            hooks::install(sd, (void*)&hkSetDescription, (void**)&g_origSetDescription, "UIWizard::setDescription");
    });
    step("lateStart model", Model, 0, [] { model::start(); });
    step("lateStart embed", Embed, 0, [] { embed::start(); });          // embedded plug-in GUIs & Lower Zone height hooks
    step("lateStart child views", 0, 0, [] { childview::start(); });   // managed child-window hosts & dark-titlebar floating windows
    // Its own step: the channel column's path check hook is enabled at once, so a fault in the tab host step must not
    // mark it held while it runs (holdCoreHooksFrom).
    step("lateStart channel column", 0, 0, [] { zone::startZones(); });
    step("lateStart tab host", TabHost, 0, [] { tabhost::start(); });   // the Cubays Lower Zone tab (mod tabs live in its strip)
    step("lateStart manager tab", 0, TabHost, [] { manager::registerTab(); });
    step("lateStart i18n", 0, 0, [] { i18n::start(); });                // Unicode text in generated skin templates
    step("lateStart skinext", 0, 0, [] { skinext::start(); });          // template extensions & named views (owns findTemplate hook)
    step("lateStart settings", 0, 0, [] { settings::start(); });        // "Mods" category in the Settings dialog
    step("lateStart shadow copies", 0, 0, [] { cleanShadowCopies(); });
    step("lateStart key commands", 0, 0, [] { keycmd::lateStart(); });
    step("lateStart project data", 0, 0, [] { projectdata::start(); });   // per-project data: project writer hook (enabled below)
    // Mods are written against the whole host: their skins, the model's events and their tabs in the tab host.
    step("lateStart mods", Mods, Skin | Model | TabHost, [] { startMods(); });
    step("lateStart enable hooks", 0, 0, [] { hooks::enableAll(); });
    step("lateStart watcher", 0, Mods, [] { startWatcher(); });         // hot reload: rebuilt / replaced / new / removed mods
    step("lateStart notice", 0, 0, [] { notice::start(); });            // "restart Cubase" notice: an update that only a restart applies
    step("lateStart snapshot", 0, 0, [] { snapshot::start(); });        // canvas snapshots on request (tools/look/snap.ps1)
    // Colours follow Settings > Appearance: poll the AppUI scene (six getters, cheap); on a change the style
    // roles are recomputed and every canvas repaints (style::pollScene, canvas.cpp).
    addTicker([] { style::pollScene(); }, "style poll");
    // Diagnostic for the live theme study: dump the AppUI role
    // colours once the scene is up (tries for ~10 s), so they can be compared with the screenshots.
    // Tickers run from a copy of the list (runtime.cpp WM_TIMER), so the state lives outside the lambda.
    struct DumpState { int tries = 0; bool done = false; };
    addTicker([st = std::make_shared<DumpState>()]() {
        int& tries = st->tries;
        bool& done = st->done;
        if (done) return;
        constexpr int kRoles = 0xE4;
        uint32_t c[kRoles], base = 0;
        if (cb::sceneColors(0, kRoles, c, &base)) {
            done = true;
            CU_LOGI("scene colours: base %08X", base);
            for (int i = 0; i < kRoles; i += 8) {
                char line[160]; int n = 0;
                for (int k = i; k < i + 8 && k < kRoles; ++k) n += snprintf(line + n, sizeof line - n, " %08X", c[k]);
                CU_LOGI("scene %02X:%s", i, line);
            }
        } else if (++tries > 300) { done = true; CU_LOGW("scene colours: not available"); }
    }, "scene colour dump");
    step("lateStart watchdog", 0, 0, [] { watchdog::start(g_uiThread); });   // from here on a UI stall of 2 s+ logs the UI stack
    if (notRun.empty()) CU_LOGI("Cubays ready");
    else CU_LOGE("Cubays started degraded - not run: %s", notRun.c_str());
}

} // namespace

void setSelfModule(HMODULE m) { g_self = m; }
HMODULE selfModule() { return g_self; }

bool onUiThread() { return GetCurrentThreadId() == g_uiThread; }

ModCall::ModCall(const std::string* owner) : prev_(g_owner)
{
    ++g_modDepth;
    if (owner) g_owner = owner;
}

ModCall::~ModCall()
{
    --g_modDepth;
    g_owner = prev_;
    if (g_modDepth == 0 && g_hasQueued.load(std::memory_order_acquire) && g_dispatch && onUiThread())
        PostMessageW(g_dispatch, WM_CU_RUN, 0, 0);
}

bool inModCall() { return g_modDepth > 0; }
int modCallDepth() { return g_modDepth; }            // Edit History groups (undo.cpp): the mod call that opened one
const std::string& currentOwner() { return g_owner ? *g_owner : kNoOwner; }

void purgeQueued(HMODULE owner)
{
    if (!owner) return;
    std::lock_guard<LoaderMutex> lk(g_qmx);
    g_queue.erase(std::remove_if(g_queue.begin(), g_queue.end(), [&](const Task& t) { return t.owner == owner; }),
                  g_queue.end());
    if (g_queue.empty()) g_hasQueued.store(false, std::memory_order_release);
}

void postToUi(std::function<void()> fn, HMODULE owner)
{
    {
        std::lock_guard<LoaderMutex> lk(g_qmx);
        g_queue.push_back({ std::move(fn), owner });
        g_hasQueued.store(true, std::memory_order_release);
    }
    if (g_dispatch) PostMessageW(g_dispatch, WM_CU_RUN, 0, 0);
}

int addTicker(std::function<void()> fn, const char* name)
{
    g_tickers.push_back({ g_nextTicker, std::move(fn), name });
    return g_nextTicker++;
}

void removeTicker(int id)
{
    g_tickers.erase(std::remove_if(g_tickers.begin(), g_tickers.end(), [&](const Ticker& t) { return t.id == id; }),
                    g_tickers.end());
}

void runtimeStart(Steinberg::FUnknown*)
{
    logInit();
    initFaultGuard();
    CU_LOGI("Cubays loader starting");
    CU_LOGI("Cubays core %s (git %s)", CU_CORE_VERSION, CU_CORE_GIT);
    if (!hooks::init()) return;
    sym::load();
    cb::unstableStart();                     // Cubase's unstable mode for faults in mods with hooks or patches (logs what is missing)
    style::load();
    settings::prepare();
    createDispatcher();
    manager::applyStagedInstalls();          // updates staged while the old DLL was loaded
    discoverMods(hooks::host().version);
    keycmd::start();                         // every installed mod's key commands, before Cubase loads Key Commands.xml
    postToUi([] { lateStart(); });           // each step guarded on its own (lateStart)
}

void runtimeStop()
{
    CU_LOGI("Cubays shutting down");
    g_stopping = true;      // from here on a hooked mod's fault sets Cubase's flag only (no dialog: Cubase is tearing down)
    // Each step is its own guarded frame (callCore): a core fault in one is logged and the next still runs.
    callCore("runtimeStop key commands", [] { keycmd::stop(); });   // no key command reaches a mod from here on
    g_skinsMerged = false;
    callCore("runtimeStop watchdog", [] { watchdog::stop(); });
    callCore("runtimeStop snapshot", [] { snapshot::stop(); });
    callCore("runtimeStop notice", [] { notice::stop(); });         // its popup goes before the canvases and mods do
    callCore("runtimeStop top bar", [] { topbar::shutdown(); });    // close any open native top-bar popups before teardown
    callCore("runtimeStop quick controls", [] { qc::shutdown(); }); // every Quick Controls learn listener off while Cubase objects are still there
    callCore("runtimeStop editor windows", [] { childview::closeEditorWindows(); });   // mods are told while they and the model are still there
    callCore("runtimeStop embed", [] { embed::shutdown(); });       // detach embedded plug-in GUIs & restore Lower Zone height while views/mods are alive
    callCore("runtimeStop zone tabs", [] { zone::unregisterAll(); });
    callCore("runtimeStop inspector sections", [] { inspector::unregisterAll(); });
    callCore("runtimeStop model", [] { model::stop(); });           // broadcasts CU_EVENT_SHUTDOWN
    callCore("runtimeStop edit history", [] { undo::beforeStopMods(); });   // open groups committed while mods still run
    callCore("runtimeStop skinext", [] { skinext::stop(); });       // deactivate named-view factories & redirects before CubaysModExit
    callCore("runtimeStop mods", [] { stopMods(); });               // CubaysModExit; DLLs stay mapped (views may outlive us)
    callCore("runtimeStop edit history end", [] { undo::afterStopMods(); });   // live entries become silent tombstones
    callCore("runtimeStop project data", [] { projectdata::stop(); });   // after the mods: CubaysModExit may still write
    callCore("runtimeStop child views", [] { childview::shutdown(); });   // destroy any remaining child views, floating windows and parking HWND
    callCore("runtimeStop embed cleanup", [] { embed::cleanupAll(); });   // silent safety net if anything remained after stopMods
    callCore("runtimeStop patches", [] { hooks::revertAllPatches(); });   // undo every remaining mod code patch before hooks uninit
    callCore("runtimeStop tooltip", [] { tooltip::shutdown(); });   // destroy shared tooltip window and lock out re-creation after mods & canvases stop
    callCore("runtimeStop hooks", [] { hooks::shutdown(); });
    if (g_dispatch) { KillTimer(g_dispatch, kTickTimer); DestroyWindow(g_dispatch); g_dispatch = nullptr; }
    stopFaultGuard();
    logShutdown();
}

} // namespace cucu
