#include <windows.h>
#include <atomic>
#include <cstdio>
#include <mutex>
#include "log.h"
#include "watchdog.h"

namespace cucu::watchdog {

namespace {

std::atomic<ULONGLONG> g_beat{ 0 };
std::atomic<bool> g_run{ false };
std::atomic<int> g_pauseCount{ 0 };
std::mutex g_sampleMx;
HANDLE g_thread = nullptr;
HANDLE g_ui = nullptr;
constexpr ULONGLONG kStallMs = 2000;
constexpr int kMaxFrames = 48;
constexpr int kSamples = 3;

// Walks the suspended UI thread's stack with the x64 unwind tables. Runs while
// that thread is frozen: no allocation, no locks it might hold (heap, log).
int walk(DWORD64* pcs)
{
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_FULL;
    if (!GetThreadContext(g_ui, &ctx)) return 0;
    int n = 0;
    while (n < kMaxFrames && ctx.Rip) {
        pcs[n++] = ctx.Rip;
        DWORD64 imageBase = 0;
        PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(ctx.Rip, &imageBase, nullptr);
        if (!fe) {                                  // leaf function: return address on top
            ctx.Rip = *reinterpret_cast<DWORD64*>(ctx.Rsp);
            ctx.Rsp += 8;
            continue;
        }
        PVOID handlerData = nullptr;
        DWORD64 establisher = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, ctx.Rip, fe, &ctx, &handlerData, &establisher, nullptr);
    }
    return n;
}

int walkGuarded(DWORD64* pcs, int* n)
{
    __try { *n = walk(pcs); return 1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

void sample(ULONGLONG stalledMs, int index)
{
    DWORD64 pcs[kMaxFrames];
    int n = 0;
    {
        std::unique_lock<std::mutex> lk(g_sampleMx, std::try_to_lock);
        if (!lk.owns_lock() || g_pauseCount.load(std::memory_order_acquire) > 0) return;
        if (SuspendThread(g_ui) == (DWORD)-1) return;
        walkGuarded(pcs, &n);
        ResumeThread(g_ui);
    }
    CU_LOGW("watchdog: UI thread not pumping for %llu ms (sample %d), %d frames:", stalledMs, index + 1, n);
    for (int i = 0; i < n; ++i) CU_LOGW("watchdog:   #%02d %s", i, describe((const void*)pcs[i]).c_str());
}

DWORD WINAPI loop(void*)
{
    int samples = 0;
    while (g_run.load()) {
        Sleep(200);
        ULONGLONG b = g_beat.load();
        if (!b) continue;
        ULONGLONG stalled = GetTickCount64() - b;
        if (stalled < kStallMs) {
            if (samples) CU_LOGW("watchdog: UI thread pumping again");
            samples = 0;
            continue;
        }
        if (samples < kSamples && stalled >= (kStallMs << samples)) sample(stalled, samples++);
    }
    return 0;
}

} // namespace

std::string describe(const void* address)
{
    HMODULE mod = nullptr;
    char buf[MAX_PATH + 32];
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)address, &mod) && mod) {
        wchar_t path[MAX_PATH]{};
        GetModuleFileNameW(mod, path, MAX_PATH);
        const wchar_t* name = wcsrchr(path, L'\\');
        snprintf(buf, sizeof buf, "%s+0x%llx", narrow(name ? name + 1 : path).c_str(),
                 (unsigned long long)((uintptr_t)address - (uintptr_t)mod));
    } else {
        snprintf(buf, sizeof buf, "%p", address);
    }
    return buf;
}

void start(DWORD uiThreadId)
{
    if (g_thread) return;
    g_ui = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, uiThreadId);
    if (!g_ui) { CU_LOGW("watchdog: OpenThread failed %lu", GetLastError()); return; }
    g_run = true;
    g_thread = CreateThread(nullptr, 0, &loop, nullptr, 0, nullptr);
}

void stop()
{
    if (!g_thread) return;
    g_run = false;
    WaitForSingleObject(g_thread, 2000);
    CloseHandle(g_thread);
    g_thread = nullptr;
    CloseHandle(g_ui);
    g_ui = nullptr;
}

void beat() { g_beat.store(GetTickCount64()); }

void pauseSampling()
{
    g_pauseCount.fetch_add(1, std::memory_order_acq_rel);
    // Fence: wait for any in-flight sample() to finish ResumeThread(g_ui) and release g_sampleMx.
    std::lock_guard<std::mutex> lk(g_sampleMx);
}

void resumeSampling()
{
    g_pauseCount.fetch_sub(1, std::memory_order_acq_rel);
}

} // namespace cucu::watchdog
