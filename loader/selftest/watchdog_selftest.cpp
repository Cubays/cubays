// Offline selftest of watchdog.cpp (audit item 6: opt-in env, offline stack-copy unwind, stop timeout safety).
// No Cubase. Exit code 0 = all passed.
#include <windows.h>
#include <malloc.h>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "log.h"
#include "watchdog.h"

namespace cucu {

static std::vector<std::string> g_logs;

void logWrite(Level, const char*, const char* fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    g_logs.emplace_back(buf);
}

std::string narrow(const std::wstring& w)
{
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

} // namespace cucu

using namespace cucu::watchdog;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

struct WorkerSync {
    HANDLE ready = nullptr;
    HANDLE release = nullptr;
    volatile uint64_t sink = 0;
    volatile int takeIf = 1;
};

__declspec(noinline) static void frameInnerA(WorkerSync* s, uint64_t tag)
{
    volatile uint64_t local[8];
    for (int i = 0; i < 8; ++i) local[i] = tag + (uint64_t)i;
    SetEvent(s->ready);
    WaitForSingleObject(s->release, 5000);
    s->sink ^= local[3];
}

__declspec(noinline) static void frameInnerB(WorkerSync* s, uint64_t tag, uint64_t extra)
{
    volatile uint64_t local[8];
    for (int i = 0; i < 8; ++i) local[i] = (tag ^ extra) + (uint64_t)(i * 3);
    SetEvent(s->ready);
    WaitForSingleObject(s->release, 5000);
    s->sink += local[5] + extra;
}

__declspec(noinline) static uint64_t frameIfElseCall(WorkerSync* s, uint64_t tag)
{
    // Two distinct noinline callees with different signatures inside an if/else so the compiler
    // cannot merge the call sites: whichever arm is laid out first has its `call` followed
    // immediately by an intra-function merge `jmp` (0xEB / 0xE9). tryUnwindEpilog must NOT
    // mistake that jmp for a tail-call epilog.
    volatile uint64_t pad[16];
    for (int i = 0; i < 16; ++i) pad[i] = tag + (uint64_t)i;
    if (s->takeIf)
        frameInnerA(s, pad[0]);
    else
        frameInnerB(s, pad[1], pad[2]);
    return s->sink + pad[7] + pad[15];
}

__declspec(noinline) static uint64_t frameMid(WorkerSync* s, size_t dynBytes)
{
    // Dynamic stack allocation forces a frame pointer (UWOP_SET_FPREG + UWOP_SAVE_NONVOL).
    volatile uint8_t* dyn = static_cast<volatile uint8_t*>(_alloca(dynBytes));
    dyn[0] = 0x5A;
    dyn[dynBytes - 1] = 0xA5;
    uint64_t r = frameIfElseCall(s, 0x12345678ull + dyn[0]);
    return r + dyn[dynBytes - 1];
}

__declspec(noinline) static uint64_t frameOuter(WorkerSync* s)
{
    // Large fixed stack frame exercises UWOP_ALLOC_LARGE.
    volatile uint8_t big[4096];
    big[0] = 1;
    big[4095] = 2;
    uint64_t r = frameMid(s, 128 + (big[0] & 0xF));
    return r + big[4095];
}

static DWORD WINAPI helperThreadProc(void* arg)
{
    auto* s = static_cast<WorkerSync*>(arg);
    s->sink = frameOuter(s);
    return 0;
}

static bool addrNear(DWORD64 pc, const void* fn, size_t span = 0x400)
{
    DWORD64 base = reinterpret_cast<DWORD64>(fn);
    return pc >= base && pc < base + span;
}

int main()
{
    // 1. parseEnabledEnv
    CHECK(!parseEnabledEnv(nullptr));
    CHECK(!parseEnabledEnv(L""));
    CHECK(!parseEnabledEnv(L"   "));
    CHECK(!parseEnabledEnv(L"0"));
    CHECK(!parseEnabledEnv(L"false"));
    CHECK(!parseEnabledEnv(L"off"));
    CHECK(!parseEnabledEnv(L"no"));
    CHECK(!parseEnabledEnv(L"2"));
    CHECK(parseEnabledEnv(L"1"));
    CHECK(parseEnabledEnv(L"true"));
    CHECK(parseEnabledEnv(L"TRUE"));
    CHECK(parseEnabledEnv(L"  yes\t"));
    CHECK(parseEnabledEnv(L"On"));

    // 2. isEnabled + default-off start()
    SetEnvironmentVariableW(L"CUBAYS_WATCHDOG", nullptr);
    CHECK(!isEnabled());
    cucu::g_logs.clear();
    start(GetCurrentThreadId());
    beat();
    CHECK(stopWithTimeout(0));
    CHECK(cucu::g_logs.empty());

    SetEnvironmentVariableW(L"CUBAYS_WATCHDOG", L"0");
    CHECK(!isEnabled());
    SetEnvironmentVariableW(L"CUBAYS_WATCHDOG", L"1");
    CHECK(isEnabled());

    // 3. Offline unwind against a copied stack after the sampled thread has exited,
    //    covering both arms of an if/else so one call's return address lands directly on the merge jmp (0xEB/0xE9).
    {
        bool sawIfElseJmp = false;
        for (int arm = 0; arm < 2; ++arm) {
            WorkerSync sync{};
            sync.takeIf = arm;
            sync.ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            sync.release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            CHECK(sync.ready && sync.release);

            HANDLE th = CreateThread(nullptr, 0, &helperThreadProc, &sync, 0, nullptr);
            CHECK(th != nullptr);
            CHECK(WaitForSingleObject(sync.ready, 5000) == WAIT_OBJECT_0);
            // Give WaitForSingleObject inside frameInnerVoid a moment to enter the wait.
            Sleep(20);

            void* teb = queryThreadTeb(th);
            CHECK(teb != nullptr);

            StackSnapshot snap{};
            CHECK(captureThreadStack(th, teb, snap));
            CHECK(!snap.stackBytes.empty());
            CHECK(snap.stackLo == snap.ctx.Rsp);

            // Let the thread return and exit BEFORE unwinding: proves unwindSnapshot never touches live stack memory.
            SetEvent(sync.release);
            CHECK(WaitForSingleObject(th, 5000) == WAIT_OBJECT_0);
            CloseHandle(th);
            CloseHandle(sync.ready);
            CloseHandle(sync.release);

            DWORD64 pcs[48]{};
            int n = unwindSnapshot(snap, pcs, 48);
            CHECK(n >= 5);

            int idxInner = -1, idxIfElse = -1, idxMid = -1, idxOuter = -1;
            const void* wantInner = arm ? reinterpret_cast<const void*>(&frameInnerA)
                                        : reinterpret_cast<const void*>(&frameInnerB);
            for (int i = 0; i < n; ++i) {
                if (idxInner  < 0 && addrNear(pcs[i], wantInner))                                        idxInner = i;
                if (idxIfElse < 0 && addrNear(pcs[i], reinterpret_cast<const void*>(&frameIfElseCall))) idxIfElse = i;
                if (idxMid    < 0 && addrNear(pcs[i], reinterpret_cast<const void*>(&frameMid)))        idxMid = i;
                if (idxOuter  < 0 && addrNear(pcs[i], reinterpret_cast<const void*>(&frameOuter)))      idxOuter = i;
            }
            CHECK(idxInner >= 0);
            CHECK(idxIfElse > idxInner);
            CHECK(idxMid > idxIfElse);
            CHECK(idxOuter > idxMid);

            // Check whether the return site is directly a merge jmp (0xEB/0xE9) or a 1-byte nop (0x90)
            // immediately before the merge jmp. In the latter case also patch the copied return address
            // in a clone of `snap` so unwindSnapshot lands DIRECTLY on the 0xEB/0xE9 byte and must still
            // reject it as an epilog and unwind through frameIfElseCall -> frameMid -> frameOuter.
            if (idxIfElse >= 0) {
                const uint8_t* p = reinterpret_cast<const uint8_t*>(pcs[idxIfElse]);
                DWORD64 jmpAddr = 0;
                if (p[0] == 0xEB || p[0] == 0xE9) jmpAddr = pcs[idxIfElse];
                else if (p[0] == 0x90 && (p[1] == 0xEB || p[1] == 0xE9)) jmpAddr = pcs[idxIfElse] + 1;
                if (jmpAddr) {
                    sawIfElseJmp = true;
                    StackSnapshot snapJmp = snap;
                    if (jmpAddr != pcs[idxIfElse]) {
                        bool patched = false;
                        for (size_t off = 0; off + 8 <= snapJmp.stackBytes.size(); off += 8) {
                            DWORD64 v = 0;
                            memcpy(&v, snapJmp.stackBytes.data() + off, 8);
                            if (v == pcs[idxIfElse]) {
                                memcpy(snapJmp.stackBytes.data() + off, &jmpAddr, 8);
                                patched = true;
                                break;
                            }
                        }
                        CHECK(patched);
                    }
                    DWORD64 pcs2[48]{};
                    int n2 = unwindSnapshot(snapJmp, pcs2, 48);
                    int jIf = -1, jMid = -1, jOut = -1;
                    for (int i = 0; i < n2; ++i) {
                        if (jIf  < 0 && pcs2[i] == jmpAddr)                                           jIf  = i;
                        if (jMid < 0 && addrNear(pcs2[i], reinterpret_cast<const void*>(&frameMid)))  jMid = i;
                        if (jOut < 0 && addrNear(pcs2[i], reinterpret_cast<const void*>(&frameOuter))) jOut = i;
                    }
                    CHECK(jIf >= 0);
                    CHECK(jMid > jIf);
                    CHECK(jOut > jMid);
                }
            }
        }
        if (!sawIfElseJmp) {
            std::printf("watchdog_selftest: note: compiler did not emit a merge jmp right after call in frameIfElseCall; direct-jmp patch subcheck skipped\n");
        }
    }

    // 4. Empty / truncated snapshot fails gracefully without crashing.
    {
        StackSnapshot empty{};
        DWORD64 pcs[8]{};
        CHECK(unwindSnapshot(empty, pcs, 8) == 0);
    }

    // 5. Enabled start() -> beat() -> PauseGuard -> clean stop().
    {
        cucu::g_logs.clear();
        SetEnvironmentVariableW(L"CUBAYS_WATCHDOG", L"1");
        start(GetCurrentThreadId());
        beat();
        { PauseGuard pg; }
        CHECK(stopWithTimeout(2000));
        CHECK(cucu::g_logs.empty());
    }

    // 6. stopWithTimeout(0) times out safely without closing handles in use by the sleeping worker.
    {
        cucu::g_logs.clear();
        SetEnvironmentVariableW(L"CUBAYS_WATCHDOG", L"1");
        start(GetCurrentThreadId());
        bool clean = stopWithTimeout(0);
        CHECK(!clean);
        CHECK(!cucu::g_logs.empty());
        // Wait past the 200 ms Sleep in the worker so it exits cleanly before process teardown.
        Sleep(300);
    }

    // 7. describe() formats module+0xRVA for our own code.
    {
        std::string d = describe(reinterpret_cast<const void*>(&frameOuter));
        CHECK(d.find("cubays-watchdog-selftest.exe+0x") != std::string::npos);
    }

    SetEnvironmentVariableW(L"CUBAYS_WATCHDOG", nullptr);
    std::printf("watchdog_selftest: %d/%d checks passed\n", g_run - g_fail, g_run);
    return g_fail ? 1 : 0;
}
