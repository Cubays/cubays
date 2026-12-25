// Offline selftest of hooks.cpp (MinHook): which core hooks count as enabled when a lateStart step faulted and its hooks
// are held (enableAll still answers true then), and the hooks a mod installs during its start: enabled together, by every
// trigger, or gone after a failed start. Hooks functions of this program. Exit code 0 = all passed.
#include <windows.h>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <utility>
#include <cubays/cubays.h>
#include "hooks.h"
#include "log.h"
#include "runtime.h"
#include "watchdog.h"

using namespace cucu;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static int g_batches = 0;              // "enabled n hook(s) of 'owner' in one freeze" lines, and what the last one said
static size_t g_batchHooks = 0;
static std::string g_batchOwner;

namespace cucu {
LoaderMutex::LoaderMutex() { InitializeCriticalSection(&cs_); }
void logWrite(Level, const char*, const char* fmt, ...)
{
    if (!std::strstr(fmt, "in one freeze (")) return;
    va_list ap;
    va_start(ap, fmt);
    ++g_batches;
    g_batchHooks = va_arg(ap, size_t);
    g_batchOwner = va_arg(ap, const char*);
    va_end(ap);
}
std::string narrow(const std::wstring&) { return {}; }
namespace watchdog {
void pauseSampling() {}
void resumeSampling() {}
}
} // namespace cucu

namespace {
using Fn = int (*)(int);
volatile int g_seed = 1;
__declspec(noinline) int early(int x) { for (int i = 0; i < x; ++i) g_seed = g_seed * 3 + i; return 10 + x; }
__declspec(noinline) int faulted(int x) { for (int i = 0; i < x; ++i) g_seed = g_seed * 5 + i; return 20 + x; }
__declspec(noinline) int normal(int x) { for (int i = 0; i < x; ++i) g_seed = g_seed * 7 + i; return 30 + x; }
int detour(int) { return -1; }
Fn volatile g_early = early, g_faulted = faulted, g_normal = normal;
void* g_orig[3];

// Functions to hook, one or two per case (an enabled hook stays): fn(k)(1) is stock(k), and detour d adds 1000 * (d + 1)
// to what its `original` answers.
constexpr int kFns = 48, kDets = 64;
void* g_o[kDets];
template <int N> __declspec(noinline) int target(int x) { for (int i = 0; i < x; ++i) g_seed = g_seed * (2 * N + 9) + i; return 100 + N + x; }
template <int N> int det(int x) { return ((Fn)g_o[N])(x) + 1000 * (N + 1); }
template <int... N> void fillFns(Fn volatile* out, std::integer_sequence<int, N...>) { ((out[N] = target<N>), ...); }
template <int... N> void fillDets(Fn* out, std::integer_sequence<int, N...>) { ((out[N] = det<N>), ...); }
Fn volatile g_fn[kFns];
Fn g_det[kDets];
int g_nextFn = 0, g_nextDet = 0;

int stock(int f) { return 100 + f + 1; }
int add(int d) { return 1000 * (d + 1); }
int call(int f) { return g_fn[f](1); }
int callOrig(int d) { return ((Fn)g_o[d])(1); }
uintptr_t at(int f) { return (uintptr_t)g_fn[f]; }
bool hook(int f, int d, const char* owner, bool keep = false)
{
    return hooks::hookChained(at(f), (void*)g_det[d], &g_o[d], "test", owner, keep);
}
bool end(bool ok) { std::string why; return hooks::endModStart(ok, why); }
// No hook of ours is left on function f: its bytes may be patched (patchCode refuses a hooked range).
bool noHookOn(int f)
{
    unsigned char b = *(const unsigned char*)at(f);
    int h = hooks::patchCode(at(f), &b, &b, 1, "test");
    return h > 0 && hooks::unpatchCode(h, "test") == 0;
}

// A function (100 + arg) in a page of its own. Mapped without write access the page cannot be made writable.
struct CodePage {
    HANDLE section = nullptr;
    void*  view = nullptr;
    bool map(bool writable)
    {
        void* old = view;
        if (old) UnmapViewOfFile(old);
        view = MapViewOfFileEx(section, FILE_MAP_READ | FILE_MAP_EXECUTE | (writable ? FILE_MAP_WRITE : 0), 0, 0, 0, old);
        return view && (!old || view == old);
    }
    explicit CodePage(bool writable)
    {
        section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_EXECUTE_READWRITE, 0, 65536, nullptr);
        if (void* w = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, 0)) {
            const unsigned char code[] = { 0x89, 0xC8, 0x83, 0xC0, 0x64, 0xC3 };   // mov eax, ecx; add eax, 100; ret
            std::memcpy(w, code, sizeof code);
            UnmapViewOfFile(w);
        }
        map(writable);
    }
    int call(int x) const { return ((Fn)view)(x); }
};

void testBatch()
{
    const int a = g_nextFn++, b = g_nextFn++, da = g_nextDet++, db = g_nextDet++;
    const int before = g_batches;
    hooks::beginModStart("mod");
    CHECK(hook(a, da, "mod") && hook(b, db, "mod"));
    CHECK(call(a) == stock(a) && call(b) == stock(b));                    // created, not active
    CHECK(callOrig(da) == stock(a) && callOrig(db) == stock(b));          // the trampolines work at once
    CHECK(!noHookOn(a) && g_batches == before);
    CHECK(end(true));
    CHECK(call(a) == stock(a) + add(da) && call(b) == stock(b) + add(db));
    CHECK(g_batches == before + 1 && g_batchHooks == 2 && g_batchOwner == "mod");
    const int c = g_nextFn++, dc = g_nextDet++;
    CHECK(hook(c, dc, "mod") && call(c) == stock(c) + add(dc));           // after the start: at once
    CHECK(g_batches == before + 1 && hooks::enableStartHooks("mod"));     // nothing waits outside a start
    hooks::beginModStart("mod");
    CHECK(end(true) && g_batches == before + 1);                          // a start without hooks: no freeze
}

// Another thread never sees the first hook of a start active and the last one not.
void testOneFreeze()
{
    const int a = g_nextFn++, b = g_nextFn++, c = g_nextFn++, da = g_nextDet++, db = g_nextDet++, dc = g_nextDet++;
    hooks::beginModStart("mod");
    CHECK(hook(a, da, "mod") && hook(b, db, "mod") && hook(c, dc, "mod"));
    std::atomic<bool> running{ false }, stop{ false };
    int torn = 0, seen = 0;
    std::thread watch([&] {
        while (!stop) {
            const bool first = call(a) != stock(a), last = call(c) != stock(c);
            torn += first && !last;
            seen += first && last;
            running = true;
        }
    });
    while (!running) Sleep(0);
    CHECK(end(true));
    Sleep(20);
    stop = true;
    watch.join();
    CHECK(!torn && seen);
}

// The mod asks, or the core is about to take a callback from it: both are enableStartHooks.
void testAsked()
{
    const int a = g_nextFn++, b = g_nextFn++, da = g_nextDet++, db = g_nextDet++;
    hooks::beginModStart("mod");
    CHECK(hook(a, da, "mod"));
    CHECK(hooks::enableStartHooks("other") && call(a) == stock(a));       // another mod's call
    CHECK(hooks::enableStartHooks("mod") && call(a) == stock(a) + add(da));
    CHECK(hook(b, db, "mod") && call(b) == stock(b));                     // still in the start: waits again
    bool ok = false;
    std::thread([&] { ok = hooks::enableStartHooks("mod"); }).join();     // any thread (postToUi)
    CHECK(ok && call(b) == stock(b) + add(db));
    CHECK(end(true));
}

// Every hook created or enabled that does not wait itself.
template <class F> void enabledBy(F&& other)
{
    const int a = g_nextFn++, da = g_nextDet++;
    hooks::beginModStart("mod");
    CHECK(hook(a, da, "mod") && call(a) == stock(a));
    other(a);
    CHECK(call(a) >= stock(a) + add(da));
    CHECK(end(true));
}

void testOthers()
{
    enabledBy([](int a) {                                                 // another mod, on the same function
        const int d = g_nextDet++;
        CHECK(hook(a, d, "other") && callOrig(d) == call(a) - add(d));
    });
    enabledBy([](int) {                                                   // the mod's own hook from another thread: at once
        const int f = g_nextFn++, d = g_nextDet++;
        bool ok = false;
        std::thread([&] { ok = hook(f, d, "mod"); }).join();
        CHECK(ok && call(f) == stock(f) + add(d));
    });
    enabledBy([](int a) {
        const int d = g_nextDet++;
        hooks::HookSpec s{ at(a), (void*)g_det[d], &g_o[d], "core" };
        CHECK(hooks::installCoreBatch(&s, 1, "test", false) && call(a) == callOrig(d) + add(d));
    });
    enabledBy([](int) {
        const int f = g_nextFn++, d = g_nextDet++;
        hooks::HookSpec s{ at(f), (void*)g_det[d], &g_o[d], "batch" };
        CHECK(hooks::hookChainedBatch(&s, 1, "other", false) && call(f) == stock(f) + add(d));
    });
    const int core = g_nextFn++, dc = g_nextDet++;
    enabledBy([&](int) {                                                  // a core hook is created disabled and stays so
        CHECK(hooks::install(at(core), (void*)g_det[dc], &g_o[dc], "core") && call(core) == stock(core) && !hooks::coreHookEnabled(at(core)));
    });
    enabledBy([&](int) { CHECK(hooks::enableNow(at(core)) && hooks::coreHookEnabled(at(core)) && call(core) == stock(core) + add(dc)); });
    enabledBy([](int) { CHECK(hooks::enableAll()); });
    const int p = g_nextFn++;                                             // a code patch, before it is written; a refused one is none
    const unsigned char b = *(const unsigned char*)at(p);
    int h = 0;
    enabledBy([&](int a) {
        CHECK(hooks::patchCode(at(a), &b, &b, 1, "mod") < 0 && call(a) == stock(a));
        CHECK((h = hooks::patchCode(at(p), &b, &b, 1, "mod")) > 0);
    });
    enabledBy([&](int) {
        const CuRepatchItem item{ h, &b };
        CHECK(hooks::repatchCodeBatch(&item, 1, "mod") == 0);
    });
    CHECK(hooks::unpatchCode(h, "mod") == 0);
}

void testChains()
{
    const int a = g_nextFn++, d1 = g_nextDet++, d2 = g_nextDet++;         // the same function twice in one start
    hooks::beginModStart("mod");
    CHECK(hook(a, d1, "mod") && hook(a, d2, "mod") && call(a) == stock(a) && callOrig(d1) == stock(a));
    CHECK(end(true) && call(a) == stock(a) + add(d1) + add(d2) && callOrig(d2) == stock(a) + add(d1));

    const int b = g_nextFn++, d3 = g_nextDet++, d4 = g_nextDet++;         // on a function another mod hooked
    CHECK(hook(b, d3, "other"));
    hooks::beginModStart("mod");
    CHECK(hook(b, d4, "mod") && call(b) == stock(b) + add(d3) && callOrig(d4) == stock(b) + add(d3));
    CHECK(end(true) && call(b) == stock(b) + add(d3) + add(d4));

    // A core service and a mod on the same function (PKeyEditViewer::dtor: cubays.exp.backdrop and Cuantify), in both orders. The
    // service hooks when a mod first uses it, so a mod may be there already; a mod may also start later, or start again.
    const int c = g_nextFn++, d = g_nextFn++, sc = g_nextDet++, sd = g_nextDet++, mc = g_nextDet++, md = g_nextDet++, again = g_nextDet++;
    const hooks::HookSpec first{ at(c), (void*)g_det[sc], &g_o[sc], "service" }, second{ at(d), (void*)g_det[sd], &g_o[sd], "service" };
    CHECK(hooks::installCoreBatch(&first, 1, "test", false) && call(c) == stock(c) + add(sc));
    hooks::beginModStart("mod");
    CHECK(hook(c, mc, "mod") && hook(d, md, "mod") && end(true));
    CHECK(hooks::installCoreBatch(&second, 1, "test", false));
    CHECK(call(c) == stock(c) + add(sc) + add(mc) && call(d) == stock(d) + add(md) + add(sd));
    CHECK(hook(c, again, "mod") && call(c) == stock(c) + add(sc) + add(mc) + add(again));
}

void testFailedStart()
{
    const int a = g_nextFn++, b = g_nextFn++, c = g_nextFn++;
    const int d1 = g_nextDet++, d2 = g_nextDet++, d3 = g_nextDet++, d4 = g_nextDet++, d5 = g_nextDet++;
    const int again1 = g_nextDet++, again4 = g_nextDet++;                 // new detours: a chain that kept an old one makes no circle
    CHECK(hook(b, d3, "other"));
    hooks::beginModStart("mod");
    CHECK(hook(c, d5, "mod") && hooks::enableStartHooks("mod"));
    CHECK(hook(a, d1, "mod") && hook(a, d2, "mod") && hook(b, d4, "mod"));
    CHECK(end(false));                                                    // false is only for hooks that could not be enabled
    CHECK(!g_o[d1] && !g_o[d2] && !g_o[d4]);
    CHECK(call(a) == stock(a) && noHookOn(a) && call(b) == stock(b) + add(d3));
    CHECK(call(c) == stock(c) + add(d5));                                 // enabled before the failure: stays
    CHECK(hooks::enableAll() && call(a) == stock(a) && call(b) == stock(b) + add(d3));
    CHECK(hook(a, again1, "mod") && call(a) == stock(a) + add(again1));   // the functions can be hooked again, on the old chain
    CHECK(hook(b, again4, "mod") && call(b) == stock(b) + add(d3) + add(again4));

    const int e = g_nextFn++, d6 = g_nextDet++;                           // the `original` variable is gone by then
    void** var = (void**)VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    hooks::beginModStart("mod");
    CHECK(var && hooks::hookChained(at(e), (void*)g_det[d6], var, "test", "mod"));
    VirtualFree(var, 0, MEM_RELEASE);
    CHECK(end(false) && call(e) == stock(e) && noHookOn(e));

    const int i = g_nextFn++, d7 = g_nextDet++;                           // or its memory holds something else
    void* reused = nullptr;
    hooks::beginModStart("mod");
    CHECK(hooks::hookChained(at(i), (void*)g_det[d7], &reused, "test", "mod") && reused);
    reused = (void*)0x1234;
    CHECK(end(false) && reused == (void*)0x1234 && call(i) == stock(i) && noHookOn(i));
}

void testNested()
{
    const int a = g_nextFn++, b = g_nextFn++, c = g_nextFn++, e = g_nextFn++;
    const int da = g_nextDet++, db = g_nextDet++, dc = g_nextDet++, de = g_nextDet++;
    hooks::beginModStart("outer");
    CHECK(hook(a, da, "outer") && call(a) == stock(a));
    hooks::beginModStart("inner");
    CHECK(call(a) == stock(a) + add(da));
    CHECK(hook(b, db, "inner") && call(b) == stock(b));
    CHECK(hooks::enableStartHooks("outer") && call(b) == stock(b));
    CHECK(end(false) && call(b) == stock(b) && noHookOn(b) && call(a) == stock(a) + add(da));
    CHECK(hook(c, dc, "outer") && call(c) == stock(c));                   // the outer start goes on
    CHECK(end(true) && call(c) == stock(c) + add(dc));
    CHECK(hook(e, de, "outer") && call(e) == stock(e) + add(de));         // no start left
}

void testNotWritable()
{
    CodePage locked(false);
    const int a = g_nextFn++, da = g_nextDet++, dl = g_nextDet++;
    CHECK(locked.view && locked.call(1) == 101);
    hooks::beginModStart("mod");
    CHECK(hook(a, da, "mod"));
    CHECK(!hooks::hookChained((uintptr_t)locked.view, (void*)g_det[dl], &g_o[dl], "test", "mod"));   // told at once
    CHECK(end(true) && call(a) == stock(a) + add(da) && locked.call(1) == 101);                     // the others are not hurt
    CHECK(!hooks::hookChained((uintptr_t)locked.view, (void*)g_det[dl], &g_o[dl], "test", "mod"));   // as after a start
}

// The page of one hook cannot be written any more when the waiting hooks are enabled.
void testEnableFails()
{
    CodePage page(true);
    const int a = g_nextFn++, b = g_nextFn++, c = g_nextFn++;
    const int da = g_nextDet++, dp = g_nextDet++, db = g_nextDet++, dc = g_nextDet++, again = g_nextDet++;
    const int before = g_batches;
    hooks::beginModStart("mod");
    CHECK(hook(a, da, "mod") && hooks::hookChained((uintptr_t)page.view, (void*)g_det[dp], &g_o[dp], "test", "mod"));
    CHECK(page.map(false));
    CHECK(!hooks::enableStartHooks("mod") && g_batches == before);
    CHECK(call(a) == stock(a) && page.call(1) == 101);                    // all or nothing
    CHECK(callOrig(da) == stock(a) && callOrig(dp) == 101);               // valid until the start returns
    CHECK(page.map(true) && !hooks::enableStartHooks("mod"));             // the start has failed for good
    CHECK(!hook(b, db, "mod"));
    CHECK(hook(b, db, "other") && call(b) == stock(b) + add(db));         // another mod's hook works
    hooks::HookSpec s{ at(c), (void*)g_det[dc], &g_o[dc], "core" };
    CHECK(hooks::installCoreBatch(&s, 1, "test", false) && hooks::enableAll());
    CHECK(call(a) == stock(a) && page.call(1) == 101);                    // nobody's apply enables them
    std::string why;
    CHECK(!hooks::endModStart(true, why) && why.find("could not be enabled") != std::string::npos);
    CHECK(!g_o[da] && !g_o[dp] && call(a) == stock(a) && noHookOn(a));
    CHECK(hook(a, again, "mod") && call(a) == stock(a) + add(again));

    const int e = g_nextFn++, de = g_nextDet++, dq = g_nextDet++;         // the same, found when the start has returned 0
    hooks::beginModStart("mod");
    CHECK(hooks::hookChained((uintptr_t)page.view, (void*)g_det[dq], &g_o[dq], "test", "mod") && hook(e, de, "mod"));
    CHECK(page.map(false) && !end(true) && call(e) == stock(e) && page.call(1) == 101 && !g_o[de] && !g_o[dq]);
}

// The one shutdown of this program: chains of a batch relinked around kept hooks, and a start still open.
void testShutdown(uintptr_t coreHook)
{
    const int a = g_nextFn++, b = g_nextFn++, c = g_nextFn++;
    const int a1 = g_nextDet++, a2 = g_nextDet++, a3 = g_nextDet++, b1 = g_nextDet++, b2 = g_nextDet++, c1 = g_nextDet++, c2 = g_nextDet++;
    hooks::beginModStart("mod");
    CHECK(hook(a, a1, "mod") && hook(a, a2, "mod", true) && hook(b, b1, "mod"));
    CHECK(end(true) && call(a) == stock(a) + add(a1) + add(a2));
    hooks::beginModStart("late");
    CHECK(hook(a, a3, "late", true) && hook(b, b2, "late", true) && hook(c, c1, "late"));
    CHECK(hooks::coreHookEnabled(coreHook));
    hooks::shutdown();
    CHECK(!hooks::coreHookEnabled(coreHook));
    CHECK(call(a) == stock(a) + add(a2));                                 // kept, and it skips the one below
    CHECK(call(b) == stock(b) && call(c) == stock(c));                    // a waiting kept hook keeps nothing below it
    CHECK(callOrig(c1) == stock(c));
    CHECK(!hooks::enableStartHooks("late") && !hook(c, c2, "late"));
    CHECK(!end(true) && call(a) == stock(a) + add(a2) && call(b) == stock(b) && call(c) == stock(c));
    CHECK(!g_o[a3] && !g_o[b2] && !g_o[c1]);
    hooks::beginModStart("mod");
    CHECK(!hook(c, c2, "mod") && end(true) && call(c) == stock(c));       // no hook after shutdown
}
} // namespace

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);                                           // a crash loses no FAIL line
    if (!hooks::init()) return 1;
    fillFns(g_fn, std::make_integer_sequence<int, kFns>{});
    fillDets(g_det, std::make_integer_sequence<int, kDets>{});
    const uintptr_t e = (uintptr_t)g_early, f = (uintptr_t)g_faulted, n = (uintptr_t)g_normal;
    CHECK(!hooks::coreHookEnabled(0) && !hooks::coreHookEnabled(e));                    // no such hook
    CHECK(hooks::install(e, (void*)&detour, &g_orig[0], "early") && !hooks::coreHookEnabled(e));
    CHECK(hooks::enableNow(e) && hooks::coreHookEnabled(e) && g_early(1) == -1);

    testBatch();
    testOneFreeze();
    testAsked();
    testOthers();
    testChains();
    testFailedStart();
    testNested();
    testNotWritable();
    testEnableFails();                                                                  // enableAll with no core hook held

    const size_t mark = hooks::coreHookMark();
    CHECK(hooks::install(f, (void*)&detour, &g_orig[1], "faulted"));
    hooks::holdCoreHooksFrom(mark);                                                     // its step faulted
    CHECK(hooks::install(n, (void*)&detour, &g_orig[2], "normal"));
    CHECK(!hooks::coreHookEnabled(f) && !hooks::coreHookEnabled(n));                    // created, not enabled yet
    hooks::beginModStart("mod");                                                        // a waiting mod hook changes nothing here
    const int a = g_nextFn++, da = g_nextDet++;
    CHECK(hook(a, da, "mod") && !hooks::coreHookEnabled(n) && !hooks::coreHookEnabled(at(a)));
    CHECK(hooks::enableAll());
    CHECK(call(a) == stock(a) + add(da) && !hooks::coreHookEnabled(at(a)) && end(true));
    CHECK(hooks::coreHookEnabled(e) && hooks::coreHookEnabled(n) && g_normal(1) == -1);
    CHECK(!hooks::coreHookEnabled(f) && g_faulted(1) == 21);                            // held: true was not about this one
    testShutdown(n);
    CHECK(!hooks::coreHookEnabled(e) && !hooks::coreHookEnabled(n) && g_normal(1) == 31);
    CHECK(g_nextFn <= kFns && g_nextDet <= kDets);
    std::printf("hooks selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
