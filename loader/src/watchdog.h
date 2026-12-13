#pragma once
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace cucu::watchdog {

// Dev aid (opt-in via CUBAYS_WATCHDOG=1): a background thread that notices when
// the UI thread stops pumping messages (no heartbeat from the dispatcher tick
// for a few seconds) and logs its call stack, one "module+0xRVA" per frame.
// Up to three samples per stall (2 s, 4 s, 8 s) tell a busy loop (changing
// frames) from a wait (same frames).
//
// While the UI thread is suspended, only GetThreadContext + raw stack copy run
// (no RtlLookupFunctionEntry / RtlVirtualUnwind, no allocations, no locks);
// unwinding happens offline against the copied stack bytes after ResumeThread.
void start(DWORD uiThreadId);
void stop();
void beat();                                  // UI thread, from the dispatcher tick

// Coordinates with code-patching / MinHook thread freezes so watchdog::sample()
// can never SuspendThread(g_ui) concurrently with another in-process freezer.
void pauseSampling();
void resumeSampling();

struct PauseGuard {
    PauseGuard() { pauseSampling(); }
    ~PauseGuard() { resumeSampling(); }
    PauseGuard(const PauseGuard&) = delete;
    PauseGuard& operator=(const PauseGuard&) = delete;
};

std::string describe(const void* address);    // "Cubase 16.exe+0x36a3ad0"

// Exposed for offline selftests (cubays-watchdog-selftest).
struct StackSnapshot {
    CONTEXT ctx{};
    uint64_t stackLo = 0;
    std::vector<uint8_t> stackBytes;
};

bool parseEnabledEnv(const wchar_t* value);
bool isEnabled();
void* queryThreadTeb(HANDLE thread);
bool captureThreadStack(HANDLE thread, void* tebBase, StackSnapshot& out, size_t maxBytes = 256 * 1024);
int  unwindSnapshot(const StackSnapshot& snap, DWORD64* pcs, int maxFrames);
bool stopWithTimeout(DWORD timeoutMs);

} // namespace cucu::watchdog
