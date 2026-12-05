#pragma once
#include <windows.h>
#include <cstdint>
#include <string>

namespace cucu::watchdog {

// Dev aid: a background thread that notices when the UI thread stops pumping
// messages (no heartbeat from the dispatcher tick for a few seconds) and logs
// its call stack, one "module+0xRVA" per frame. Up to three samples per stall
// (2 s, 4 s, 8 s) tell a busy loop (changing frames) from a wait (same frames).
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

} // namespace cucu::watchdog
