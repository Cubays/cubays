#pragma once
#include <windows.h>
#include <functional>
#include <string>
#include <type_traits>

namespace Steinberg { class FUnknown; }

namespace cucu {

void setSelfModule(HMODULE m);
HMODULE selfModule();
const char* coreVersion();

// Called from the Service's IPluginBase::initialize / terminate (UI thread).
void runtimeStart(Steinberg::FUnknown* hostContext);
void runtimeStop();
// The context Cubase gave our Service at its start: a door to Cubase's own interfaces (IHostClasses). Borrowed; valid until
// the core services are down in runtimeStop, nullptr after that. UI thread.
Steinberg::FUnknown* hostContext();

// UI-thread dispatch through a message-only window created on the UI thread.
// Tasks never run while mod code is on the stack (e.g. inside a modal dialog a
// mod opened); they wait for the next safe tick. A task tagged with a mod module
// is dropped if that module was unloaded meanwhile.
void postToUi(std::function<void()> fn, HMODULE ownerModule = nullptr);   // any thread
void purgeQueued(HMODULE ownerModule);
bool onUiThread();

// Marks "mod code is running" for the current UI-thread frame and who it is.
// While any ModCall is alive the loader never unloads/reloads a mod.
class ModCall {
public:
    explicit ModCall(const std::string* owner);
    ~ModCall();
    ModCall(const ModCall&) = delete;
    ModCall& operator=(const ModCall&) = delete;
private:
    const std::string* prev_;
};
bool inModCall();
const std::string& currentOwner();   // "" when no mod frame is active

// Every call from the loader into mod code goes through callMod: it holds a ModCall for `owner` (a mod id), skips
// the call when that mod faulted earlier this session, and runs `f` under one SEH guard (C++ exceptions included:
// they are SEH 0xE06D7363). Only the frames inside the guard (between the fault and the guard) count. The guard
// takes a fault when it is the owner's: past system modules (Windows directory, MSVC runtime) and the core, the first
// frame is in the owner's DLL (a bad pointer the mod gave a host API counts as the mod's), or, past Cubase frames too,
// the owner's DLL or the guard itself (a bad argument it gave Cubase, also through a tail jump: "in Cubase code");
// with nothing but core frames up to the guard it is the core's (as callCore). Then it is logged with owner, `what`,
// code and module+offset, the mod is marked faulted and, once the stack has unwound, detached like an unload but left
// mapped (mods.cpp); Cubase keeps running.
// A mod with hooks or patches at that moment (its detours stay in Cubase), or a fault in Cubase code (Cubase's data
// may be half changed): the guard also puts Cubase into its unstable mode (every later save makes a new version,
// auto save stops) before anything unwinds: the first such fault on the UI thread through Cubase's own crash path
// (dialog, dump, CrashNotification.txt), else by setting the flag; Cubays' notice names the mod either way. No guard
// or wrapper outside this one ever sees that fault (runtime.cpp recordFault). Without Cubase's unstable functions
// (cb::unstableAvailable) it is passed on as before.
// Every other fault is passed on, as if there were no guard, and every outer guard passes it on too: a fault in
// a plug-in, another module or code outside every image (also past Cubase frames), a walk that ended short, a fault while this thread holds Cubase's UpdateHandler lock
// (cb::faultFilterOuter) or a LoaderMutex (a hooked mod's is passed on with Cubase already unstable). True when `f`
// ran to its end. The loader's own views (owner "cubays") are guarded by the callCore rule.
// callCore: the core's own frames (UI tasks, tickers, lateStart steps) and loader regions that must reset state
// after a fault. It takes a fault only when nothing but system and core code lies between the fault and the guard;
// the fault is then put on the mod that called into the core there directly (a host API, same rule as callMod,
// unstable mode included), else it is the core's: logged, the core marked degraded (coreFault, Mods page).
// A stack overflow, or a fault with the stack nearly used up (about 12 KB left above the thread's stack guarantee plus
// the guard pages, runtime.cpp kWalkStackMin), has no frames to judge by: callMod takes it only when the fault address
// is in the owner's own code (not a bad argument it gave Cubase, the core or Windows, nor a C++ throw, raised in
// KERNELBASE), callCore passes it on; code around a callCore that must reset state cannot count on the false return.
// callCoreOnly: callCore for core code no mod argument reaches (a core service's start, service.cpp), run from inside a
// mod's host call: a fault it takes stays the core's (logged, core degraded), never put on the mod that called in (no
// stop, no unstable mode on its account). A plain callCore inside it on the same thread is core-only too, until a
// guard with an owner (callMod) starts fresh (guard_logic.h). What callCore passes on (a fault in Cubase or other code,
// a lock held, no walk) it passes on the same way.
using GuardedFn = void (*)(void*);
bool callGuarded(const std::string* owner, const char* what, GuardedFn fn, void* ctx, bool coreOnly = false);
template <class T> void guardedThunk(void* c) { (*static_cast<T*>(c))(); }
template <class F> bool callMod(const std::string& owner, const char* what, F&& f)
{
    using T = std::remove_reference_t<F>;
    return callGuarded(&owner, what, &guardedThunk<T>, const_cast<void*>(static_cast<const void*>(&f)));
}
template <class F> bool callCore(const char* what, F&& f)
{
    using T = std::remove_reference_t<F>;
    return callGuarded(nullptr, what, &guardedThunk<T>, const_cast<void*>(static_cast<const void*>(&f)));
}
template <class F> bool callCoreOnly(const char* what, F&& f)
{
    using T = std::remove_reference_t<F>;
    return callGuarded(nullptr, what, &guardedThunk<T>, const_cast<void*>(static_cast<const void*>(&f)), true);
}
const std::string& coreFault();      // the first core fault this session, "" when none (UI thread)
bool modStopped(HMODULE image);       // a fault filter stopped this mod image (set before the stack unwinds; any thread)

// A loader lock (std::lock_guard-compatible) whose holder the fault filter can see: a fault while this thread holds
// one is never taken by a guard (the unwind would leave it held and the next caller hang), it crashes where it is.
// For globals only (each registers itself; at most 16).
class LoaderMutex {
public:
    LoaderMutex();
    LoaderMutex(const LoaderMutex&) = delete;
    LoaderMutex& operator=(const LoaderMutex&) = delete;
    void lock() { EnterCriticalSection(&cs_); }
    void unlock() { LeaveCriticalSection(&cs_); }
    bool heldHere() const { return cs_.OwningThread == (HANDLE)(ULONG_PTR)GetCurrentThreadId() && cs_.RecursionCount > 0; }
private:
    CRITICAL_SECTION cs_;
};
bool loaderLockHeldHere();            // allocation-free, for the fault filter

// Registered callbacks run on a ~30 Hz UI timer (poller for model changes). A ticker that faults stays registered
// (the model's poller carries every mod's events); the fault is logged rate-limited under `name` (a literal).
int  addTicker(std::function<void()> fn, const char* name = "ticker");
void removeTicker(int id);

} // namespace cucu
