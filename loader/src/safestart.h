#pragma once
#include <string>

// Crash sentinel, guard prompt and deliberate safe start.
//
// %APPDATA%\Cubays\session.dat is a small memory-mapped file the core opens in runtimeStart and deletes last in
// runtimeStop; while another process holds that name (an older Cubase that hung while closing) the session records into
// session.<pid>.dat (sentinel_logic.h). The innermost real mod callback on the UI thread (callGuarded) writes its mod id
// into the mapping (a memory write, no I/O; the page survives a process crash). Found at the next start with its Cubase
// gone, it means the last session ended without Cubays stopping: with a mod id, that mod's callback was running; without
// one, an unclean exit is counted.
// Then, before any mod loads, the guard prompt names the mod (or the count) and offers: start without that mod (it
// goes onto mods.json "crashed", switched on again by hand on the Mods page), start without mods (this session only),
// start normally. Closing it takes the default: the thresholds above.
// Safe mode (no mod runs this session, the built-in settings UI does): Shift+C held when the core starts (without
// Ctrl/Alt/Win), CUBAYS_SAFE=1 in the environment (the Start-menu shortcut "Cubase (Cubays safe mode)" sets it), the
// prompt, or the unclean-exit threshold. The Mods page shows a banner saying why.
// Tests: CUBAYS_GUARD=without|nomods|normal|default answers the prompt without showing it; on a test instance
// (CUBAYS_INSTANCE set, not A) an unanswered prompt (TaskDialog or MessageBox fallback) takes the default after 30 s.
namespace cucu::safestart {

enum class Safe { No = 0, Key = 1, Env = 2, Prompt = 3, Unclean = 4 };   // CuUiApi::safeMode returns the number

void start();                        // runtimeStart, before discoverMods (UI thread)
void stop();                         // runtimeStop, last: a clean exit deletes the sentinel
Safe safeMode();                     // this session runs without mods, and why

// callGuarded / fault filter, UI thread only: innermost real mod frame enters / leaves (allocation-free; no-op without a sentinel).
void enterOwner(const char* id);
void leaveOwner();

} // namespace cucu::safestart
