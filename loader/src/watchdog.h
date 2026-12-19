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
//
// Start-up: while Cubase is still starting (until the UI thread has gone kSettleMs without a stall after the
// watchdog began) a stall is start-up work - the project opening, a plug-in's network check - and is logged as one
// Info line naming where the thread waits, with no stack. Its full stack stays a Warning when Cubays's own code is on
// it, and every stall after start-up is logged as above.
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

// Start-up policy (pure; offline selftest). `beatAgeMs`: age of the UI thread's last heartbeat at this poll.
constexpr ULONGLONG kBusyMs = 1000;        // a heartbeat this old: the UI thread is busy, start-up is not settled
constexpr ULONGLONG kSettleMs = 10000;     // start-up is over after this long with no busy poll
struct StartupClock {
    ULONGLONG since = 0;                   // the watchdog's start, or the last busy poll
    bool over = false;
    void begin(ULONGLONG now) { since = now; over = false; }
    void poll(ULONGLONG now, ULONGLONG beatAgeMs);
};
// A stall that lasts this long is not start-up work any more (the stalls seen while a project opens last about 7.5 s): one more
// sample at this age logs its stack as a Warning whatever the clock says, so a hang that begins during start-up is not silent.
constexpr ULONGLONG kLongStallMs = 30000;
// Whether a stall sample logs its stack as a Warning: always after start-up, during it only when Cubays's own code
// is on the stack (a stall in Cubase or a plug-in while it starts is not ours to report) or the stall has lasted kLongStallMs.
bool stackWanted(bool startupOver, bool ownCodeOnStack, ULONGLONG stalledMs = 0);
// A module file of Cubays itself: anything in a "Cubays" folder (runtime, ui, shadow copies of mods) or the stub.
bool isOwnModulePath(const std::wstring& path);
// Index of the first path outside `systemDir` (the Windows folder), -1 when every path is inside it.
int firstOutsideDir(const std::vector<std::wstring>& modulePaths, const std::wstring& systemDir);

bool parseEnabledEnv(const wchar_t* value);
bool isEnabled();
void* queryThreadTeb(HANDLE thread);
bool captureThreadStack(HANDLE thread, void* tebBase, StackSnapshot& out, size_t maxBytes = 256 * 1024);
int  unwindSnapshot(const StackSnapshot& snap, DWORD64* pcs, int maxFrames);
bool stopWithTimeout(DWORD timeoutMs);

} // namespace cucu::watchdog
