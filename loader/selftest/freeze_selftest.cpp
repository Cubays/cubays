// Offline selftest of the thread freeze behind code patches and hooks (hooks.cpp, thread_context.h, MinHook's Freeze):
// threads the scheduler starves, threads whose priority must not or cannot be changed, a thread that was terminated and
// gets no CPU, and the single pass of taking patches back at quit. Starved threads are made real: they are bound to one
// core that two child processes ("burn") keep full. Without the raise each of them costs seconds. Exit code 0 = all passed.
#include <windows.h>
#include <avrt.h>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <MinHook.h>
#include <cubays/cubays.h>
#include "hooks.h"
#include "log.h"
#include "runtime.h"
#include "thread_context.h"
#include "watchdog.h"

#pragma comment(lib, "avrt.lib")

using namespace cucu;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static std::vector<std::string> g_log;

namespace cucu {
LoaderMutex::LoaderMutex() { InitializeCriticalSection(&cs_); }
void logWrite(Level, const char*, const char* fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    g_log.push_back(buf);
}
std::string narrow(const std::wstring&) { return {}; }
namespace watchdog {
void pauseSampling() {}
void resumeSampling() {}
}
} // namespace cucu

namespace {
constexpr double kFastMs = 500.0;      // far above what a raised read takes, far below what starved threads add up to
constexpr int kStarved = 8, kEnding = 3;

HANDLE g_release, g_releaseBackground; // never set: the waiters end with the program; the second ends the background thread
DWORD_PTR g_fullCore, g_otherCores;
std::vector<HANDLE> g_burners;

double nowMs()
{
    LARGE_INTEGER t{}, f{};
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return 1000.0 * (double)t.QuadPart / (double)f.QuadPart;
}

int logged(const char* part)
{
    int n = 0;
    for (const auto& l : g_log) n += l.find(part) != std::string::npos;
    return n;
}

struct Waiter { HANDLE h = nullptr; HANDLE ready = nullptr; HANDLE mmcss = nullptr; enum Kind { Plain, Background, Audio } kind = Plain; };

DWORD WINAPI waiterMain(LPVOID p)
{
    auto& w = *static_cast<Waiter*>(p);
    DWORD task = 0;
    if (w.kind == Waiter::Audio) w.mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    SetEvent(w.ready);                                                    // before the background mode, which a full machine starves
    if (w.kind == Waiter::Background) SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
    WaitForSingleObject(w.kind == Waiter::Background ? g_releaseBackground : g_release, INFINITE);
    if (w.mmcss) AvRevertMmThreadCharacteristics(w.mmcss);
    return 0;
}

// Runs until it waits, then gets its priority and its core: it starts no slower than any other thread. Never freed.
Waiter* start(int priority, Waiter::Kind kind = Waiter::Plain, DWORD_PTR core = 0)
{
    auto* w = new Waiter;
    w->kind = kind;
    w->ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    w->h = CreateThread(nullptr, 0, waiterMain, w, 0, nullptr);
    WaitForSingleObject(w->ready, INFINITE);
    if (priority != THREAD_PRIORITY_NORMAL) SetThreadPriority(w->h, priority);
    if (core) SetThreadAffinityMask(w->h, core);
    return w;
}

void starve(const std::vector<Waiter*>& set) { for (Waiter* w : set) SetThreadAffinityMask(w->h, g_fullCore); }

void burnCore()
{
    wchar_t self[MAX_PATH]{}, cmd[MAX_PATH + 80];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    for (int i = 0; i < 2; ++i) {
        swprintf(cmd, std::size(cmd), L"\"%ls\" burn %llu %lu", self, (unsigned long long)g_fullCore, GetCurrentProcessId());
        STARTUPINFOW si{ sizeof si };
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(self, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) continue;
        CloseHandle(pi.hThread);
        g_burners.push_back(pi.hProcess);
    }
    CHECK(g_burners.size() == 2);
    // Full from the moment both have used CPU time.
    for (HANDLE b : g_burners)
        for (int i = 0; i < 200; ++i) {
            FILETIME c{}, e{}, k{}, u{};
            GetProcessTimes(b, &c, &e, &k, &u);
            if (u.dwLowDateTime > 400000) break;                          // 40 ms
            Sleep(10);
        }
}

int burn(DWORD_PTR core, DWORD parent)                                    // the child: one full core, ends with its parent or after 60 s
{
    SetProcessAffinityMask(GetCurrentProcess(), core);
    HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, parent);
    if (!p) return 1;
    volatile unsigned x = 0;
    for (const double end = nowMs() + 60000; nowMs() < end && WaitForSingleObject(p, 0) == WAIT_TIMEOUT;)
        for (int i = 0; i < 1000000; ++i) x = x + 1;
    return 0;
}

volatile int g_seed = 1;
template <int N> __declspec(noinline) int target(int x) { for (int i = 0; i < x; ++i) g_seed = g_seed * (2 * N + 9) + i; return 100 + N + x; }
int detour(int) { return -1; }
using Fn = int (*)(int);
Fn volatile g_fn[3] = { target<0>, target<1>, target<2> };

int patchSame(int f)                                                      // a real patch and freeze; the bytes stay as they are
{
    unsigned char b[4];
    std::memcpy(b, (const void*)g_fn[f], sizeof b);
    return hooks::patchCode((uintptr_t)g_fn[f], b, b, sizeof b, "test");
}

// The quickest of a few tries: another program may take the CPU away from this one at any time. After 3 s no further try:
// that is the starvation itself, and the burners must outlive the test.
template <class F> double quickest(F&& f)
{
    double best = 1e9;
    for (const double begin = nowMs(); best >= kFastMs && nowMs() - begin < 3000.0;) {
        const double t = nowMs();
        f();
        best = std::min(best, nowMs() - t);
    }
    return best;
}

// Each part has starved threads of its own: one that has just been through a freeze is quick to read for a moment.
void testStarved(const std::vector<Waiter*> (&starved)[3])
{
    auto free = [&](int set) { for (Waiter* w : starved[set]) SetThreadAffinityMask(w->h, g_otherCores); };   // no longer starved
    free(1);
    free(2);
    const double read = quickest([&] {
        for (Waiter* w : starved[0]) {
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_CONTROL;
            CHECK(SuspendThread(w->h) == 0);
            CHECK(cuGetSuspendedContext(w->h, &ctx) && ctx.Rip);
            CHECK(GetThreadPriority(w->h) == THREAD_PRIORITY_IDLE);       // back while it is still suspended
            ResumeThread(w->h);
        }
    });
    CHECK(read < kFastMs);
    free(0);

    starve(starved[1]);
    const double patch = quickest([&] {
        g_log.clear();                                                    // a slow try before this one may have logged
        const int h = patchSame(0);
        CHECK(h > 0 && hooks::unpatchCode(h, "test") == CU_PATCH_OK);
    });
    CHECK(patch < kFastMs);
    if (patch < 100.0) CHECK(logged("code freeze") == 0);                 // the normal case logs nothing
    free(1);

    starve(starved[2]);
    void* orig = nullptr;
    CHECK(MH_CreateHook((void*)g_fn[1], (void*)&detour, &orig) == MH_OK);
    const double hook = quickest([&] {
        CHECK(MH_EnableHook((void*)g_fn[1]) == MH_OK && g_fn[1](1) == -1);
        CHECK(MH_DisableHook((void*)g_fn[1]) == MH_OK && g_fn[1](1) == 102);
    });
    CHECK(hook < 4 * kFastMs);                                            // MinHook lists every thread of the system twice in here
    for (const auto& set : starved) for (Waiter* w : set) CHECK(GetThreadPriority(w->h) == THREAD_PRIORITY_IDLE);
    std::printf("freeze selftest: %d starved threads: read %.1f ms, patch and back %.1f ms, hook on and off %.1f ms\n", kStarved, read, patch, hook);
}

void testEnding(const std::vector<Waiter*>& victims)
{
    double worst = 0;
    for (Waiter* w : victims) {
        TerminateThread(w->h, 0);
        const double t = nowMs();
        const int h = patchSame(0);                                       // failed with CU_PATCH_ERR_FAILED for as long as the thread was starved
        worst = std::max(worst, nowMs() - t);
        CHECK(h > 0 && hooks::unpatchCode(h, "test") == CU_PATCH_OK);
        CHECK(WaitForSingleObject(w->h, 0) == WAIT_OBJECT_0);             // not skipped: it was really gone
    }
    std::printf("freeze selftest: patch beside a terminated thread without CPU: worst %.1f ms\n", worst);
}

LONG kernelPriority(HANDLE h)                                             // with the MMCSS boost, which GetThreadPriority does not show
{
    struct { LONG exit; PVOID teb; HANDLE pid, tid; ULONG_PTR affinity; LONG priority, base; } b{};
    using Query = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    static const auto query = (Query)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread");
    return query(h, 0, &b, sizeof b, nullptr) < 0 ? -1 : b.priority;
}

void testUntouched()
{
    auto read = [](Waiter* w) {
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_CONTROL;
        SuspendThread(w->h);
        const BOOL ok = cuGetSuspendedContext(w->h, &ctx);
        ResumeThread(w->h);
        return ok && ctx.Rip;
    };
    Waiter* normal = start(THREAD_PRIORITY_NORMAL);
    CHECK(read(normal) && GetThreadPriority(normal->h) == THREAD_PRIORITY_NORMAL);

    Waiter* background = start(THREAD_PRIORITY_NORMAL, Waiter::Background);
    while (GetThreadPriority(background->h) == THREAD_PRIORITY_NORMAL) Sleep(1);
    const int before = GetThreadPriority(background->h);
    CHECK(before < THREAD_PRIORITY_LOWEST && before != THREAD_PRIORITY_IDLE);   // a value SetThreadPriority would refuse
    CHECK(read(background) && GetThreadPriority(background->h) == before);
    SetThreadPriority(background->h, THREAD_PRIORITY_HIGHEST);            // gone before the next freeze has to wait for it
    SetEvent(g_releaseBackground);
    CHECK(WaitForSingleObject(background->h, 5000) == WAIT_OBJECT_0);

    Waiter* audio = start(THREAD_PRIORITY_NORMAL, Waiter::Audio);
    if (audio->mmcss) {
        CHECK(kernelPriority(audio->h) >= 16);
        CHECK(read(audio) && kernelPriority(audio->h) >= 16);
    } else std::printf("freeze selftest: no MMCSS on this machine, audio thread not checked\n");

    for (int p : { THREAD_PRIORITY_BELOW_NORMAL, THREAD_PRIORITY_LOWEST, THREAD_PRIORITY_IDLE }) {
        Waiter* w = start(p);
        CHECK(read(w) && GetThreadPriority(w->h) == p);
        SuspendThread(w->h);
        CHECK(!cuGetSuspendedContext(w->h, nullptr) && GetLastError() != ERROR_SUCCESS);   // a read that fails gives it back as well
        CHECK(GetThreadPriority(w->h) == p);
        ResumeThread(w->h);
    }

    // A thread that lets nobody set its priority: read as it is, and still part of the freeze.
    // Below normal: low enough to be raised, and in this process still above other programs, so the slow read is not slow.
    Waiter* closed = start(THREAD_PRIORITY_BELOW_NORMAL);
    BYTE sid[SECURITY_MAX_SID_SIZE], aclBuf[256];
    DWORD sidSize = sizeof sid;
    SECURITY_DESCRIPTOR sd;
    auto* acl = (PACL)aclBuf;
    CHECK(CreateWellKnownSid(WinWorldSid, nullptr, sid, &sidSize) && InitializeAcl(acl, sizeof aclBuf, ACL_REVISION) &&
          AddAccessAllowedAce(acl, ACL_REVISION, THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, sid) &&
          InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) && SetSecurityDescriptorDacl(&sd, TRUE, acl, FALSE) &&
          SetKernelObjectSecurity(closed->h, DACL_SECURITY_INFORMATION, &sd));
    HANDLE set = OpenThread(THREAD_SET_LIMITED_INFORMATION, FALSE, GetThreadId(closed->h));
    if (set) { CloseHandle(set); std::printf("freeze selftest: this account may set any thread's priority, refusal not checked\n"); }
    CHECK(read(closed) && GetThreadPriority(closed->h) == THREAD_PRIORITY_BELOW_NORMAL);
    const int h = patchSame(0);
    CHECK(h > 0 && hooks::unpatchCode(h, "test") == CU_PATCH_OK);
}

void testQuit()
{
    // SuspendThread refuses a thread at the highest suspend count: the freeze can never be complete.
    Waiter* stuck = start(THREAD_PRIORITY_NORMAL);
    int depth = 0;
    CHECK(patchSame(0) > 0 && patchSame(2) > 0);
    while (SuspendThread(stuck->h) != (DWORD)-1) ++depth;
    g_log.clear();
    hooks::revertAllPatches();
    CHECK(hooks::hasActivePatches("test"));
    CHECK(logged("code freeze: failed") == 1 && logged("given up at: suspend x16;") == 1);   // one freeze, not one per patch and pass
    CHECK(logged("patches: 2 of 2 could not be taken back") == 1 && logged("failed (") == 0);
    CHECK(logged("last call 0x") == 1);
    while (depth-- > 0) ResumeThread(stuck->h);
    g_log.clear();
    hooks::revertAllPatches();
    CHECK(!hooks::hasActivePatches("test") && logged("could not be taken back") == 0 && logged(" reverted @ ") == 2);
    g_log.clear();
    hooks::revertAllPatches();                                            // nothing left: nothing done, nothing said
    CHECK(g_log.empty());
}
} // namespace

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc == 4 && !std::strcmp(argv[1], "burn")) return burn((DWORD_PTR)std::strtoull(argv[2], nullptr, 10), std::strtoul(argv[3], nullptr, 10));
    const double t0 = nowMs();
    if (!hooks::init()) return 1;
    DWORD_PTR mine = 0, system = 0;
    GetProcessAffinityMask(GetCurrentProcess(), &mine, &system);
    for (DWORD_PTR m = mine; m; m &= m - 1) g_fullCore = m;               // the highest core
    g_release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_releaseBackground = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);           // the test itself is not starved on a full machine; idle threads still are
    g_otherCores = mine & ~g_fullCore ? mine & ~g_fullCore : mine;
    SetThreadAffinityMask(GetCurrentThread(), g_otherCores);

    std::vector<Waiter*> starved[3], victims;                                // waiting before the core is full
    for (auto& set : starved) for (int i = 0; i < kStarved; ++i) set.push_back(start(THREAD_PRIORITY_IDLE, Waiter::Plain, g_fullCore));
    for (int i = 0; i < kEnding; ++i) victims.push_back(start(THREAD_PRIORITY_IDLE, Waiter::Plain, g_fullCore));
    burnCore();
    testStarved(starved);
    testEnding(victims);
    for (HANDLE b : g_burners) CHECK(WaitForSingleObject(b, 0) == WAIT_TIMEOUT && TerminateProcess(b, 0));   // the core was full until here
    testUntouched();
    testQuit();
    std::printf("freeze selftest: %d checks, %d failed, %.0f ms\n", g_run, g_fail, nowMs() - t0);
    std::fflush(stdout);
    TerminateProcess(GetCurrentProcess(), g_fail ? 1 : 0);                // threads were terminated here: no ordinary exit
}
