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

// pc lies inside fn, up to its real end (its unwind entry): optimised functions are short and sit close together.
static bool addrNear(DWORD64 pc, const void* fn)
{
    DWORD64 base = reinterpret_cast<DWORD64>(fn), image = 0;
    const RUNTIME_FUNCTION* rf = RtlLookupFunctionEntry(base, &image, nullptr);
    return rf && pc >= base && pc < image + rf->EndAddress;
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

    // 8. Start-up policy: a stall is start-up work until the UI thread has gone kSettleMs without a busy heartbeat.
    {
        StartupClock c;
        c.begin(1000);
        CHECK(!c.over);
        c.poll(1200, 50);                                   // quiet, but not for long enough yet
        CHECK(!c.over);
        c.poll(1000 + kSettleMs - 1, 50);
        CHECK(!c.over);
        c.poll(1000 + kSettleMs, 50);                       // settled: kSettleMs with no busy poll since begin()
        CHECK(c.over);
        c.poll(1000 + kSettleMs + 60000, 5000);  // a stall after start-up never makes it start-up again
        CHECK(c.over);

        StartupClock s;                                     // a stall while starting (a project opening) keeps resetting the clock
        s.begin(0);
        s.poll(5000, 3000);                                 // busy: since = 5000
        s.poll(9000, 7000);                                 // still busy: since = 9000
        s.poll(9000 + kSettleMs - 1, 100);
        CHECK(!s.over);                                     // the 10 s count started at the last busy poll, not at begin()
        s.poll(9000 + kSettleMs, 100);
        CHECK(s.over);

        StartupClock b;                                     // a busy beat just under kBusyMs is not a stall
        b.begin(0);
        b.poll(4000, kBusyMs - 1);
        b.poll(kSettleMs, kBusyMs - 1);
        CHECK(b.over);
        StartupClock e;
        e.begin(0);
        e.poll(5000, kBusyMs);                              // exactly kBusyMs counts as busy
        e.poll(kSettleMs, 10);
        CHECK(!e.over);

        // what is logged as a Warning with a stack: everything after start-up; during it only a stack through Cubays's code
        CHECK(stackWanted(true, false));
        CHECK(stackWanted(true, true));
        CHECK(stackWanted(false, true));
        CHECK(!stackWanted(false, false));
        CHECK(!stackWanted(false, false, 0));
        CHECK(!stackWanted(false, false, kLongStallMs - 1));     // a stall that began during start-up: silent until the limit...
        CHECK(stackWanted(false, false, kLongStallMs));          // ...then its stack is a Warning
        CHECK(stackWanted(false, false, 120000));

        CHECK(isOwnModulePath(L"C:\\Users\\u\\AppData\\Roaming\\Cubays\\runtime\\CubaysCore.dll"));
        CHECK(isOwnModulePath(L"D:\\Profiles\\second\\AppData\\Local\\Cubays\\runtime\\CubaysCore.27256.dll"));
        CHECK(isOwnModulePath(L"c:/users/u/appdata/roaming/cubays/mods/insert-rack/insert-rack.dll"));   // any case, either slash
        CHECK(isOwnModulePath(L"C:\\Program Files\\Common Files\\Steinberg\\Shared Components\\Cubays.dll"));
        CHECK(!isOwnModulePath(L"D:\\Apps\\Cubase 16\\Cubase 16.exe"));                          // an app folder that is not Cubays's own is not ours
        CHECK(!isOwnModulePath(L"C:\\Windows\\System32\\WININET.dll"));
        CHECK(!isOwnModulePath(L"C:\\Program Files\\Common Files\\VST3\\Current.vst3\\Contents\\x86_64-win\\Current.vst3"));
        CHECK(!isOwnModulePath(L""));

        std::vector<std::wstring> frames = { L"C:\\Windows\\SYSTEM32\\ntdll.dll", L"C:\\WINDOWS\\System32\\KERNELBASE.dll",
                                             L"C:\\Windows\\System32\\WININET.dll", L"C:\\VST3\\Current.vst3",
                                             L"E:\\app\\Cubase 16 H.exe" };
        CHECK(firstOutsideDir(frames, L"C:\\Windows") == 3);
        CHECK(firstOutsideDir(frames, L"c:/windows/") == 3);
        CHECK(firstOutsideDir(frames, L"C:\\Win") == 0);                  // a folder name prefix is not the folder
        CHECK(firstOutsideDir({ frames[0], frames[1], frames[2] }, L"C:\\Windows") == -1);
        CHECK(firstOutsideDir({}, L"C:\\Windows") == -1);
        CHECK(firstOutsideDir({ L"" }, L"C:\\Windows") == 0);             // an address in no module is not Windows's
        CHECK(firstOutsideDir(frames, L"") == 0);
    }

    SetEnvironmentVariableW(L"CUBAYS_WATCHDOG", nullptr);
    std::printf("watchdog_selftest: %d/%d checks passed\n", g_run - g_fail, g_run);
    return g_fail ? 1 : 0;
}
