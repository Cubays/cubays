#pragma once
// Pure parts of mod key commands (keycmd.cpp): names, the Key Commands.xml scan, the shadow binding copy and the
// once-per-press guard. No Cubase, no Windows calls: the core selftest (loader/selftest) runs them offline.
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace cucu::keycmd {

inline constexpr const char* kCategory = "Cubays";     // Cubase category of every mod command (never renamed)

// mod.json "commands" id and mod id: ASCII [A-Za-z0-9._-], 1..64 characters.
bool validId(const std::string& id);
// Cubase identity of a command: "<modId>.<cmdId>" (ASCII, never translated or renamed).
std::string commandName(const std::string& modId, const std::string& cmdId);
// Text the Key Commands dialog shows: "<Mod name> - <label>" in the UI language (zh label when zh and present).
std::string displayText(const std::string& modName, const std::string& labelEn, const std::string& labelZh, bool zh);

// Command names that Key Commands.xml lists under `category` (with or without a key). A listed command is one
// Cubase was told about at the last save: its binding (or the lack of one) is Cubase's, never the shadow copy's.
// `ok` false: the text is not a KeyCommands document.
std::set<std::string> listedCommands(const std::string& xml, const std::string& category, bool* ok = nullptr);

// Shadow binding copy (%APPDATA%\Cubays\keycommands.json): command name -> raw Cubase key values (u32 as in
// GKeyCommand+0x10). An entry with no keys records "no binding" (He cleared it, or Reset).
using Shadow = std::map<std::string, std::vector<uint32_t>>;
std::string shadowToJson(const Shadow& s);
bool shadowFromJson(const std::string& text, Shadow& out);

// What to put back at start: every (name, key) of the shadow whose command is declared this session and is not
// listed in the file Cubase loaded. Keys already bound to something are filtered later, live (addKey refuses too).
std::vector<std::pair<std::string, uint32_t>> restorePlan(const Shadow& shadow, const std::set<std::string>& listed,
                                                          const std::set<std::string>& declared);

// Merges the live bindings of this session's declared commands into the shadow; entries of commands not declared
// this session stay as they were. `keepBound`: a recorded binding is never replaced by "none" (the session could not
// read Key Commands.xml, so a missing binding may be Cubase's drop rather than the user's choice). Returns true when
// the shadow changed.
bool mergeLive(Shadow& shadow, const std::set<std::string>& declared,
               const std::map<std::string, std::vector<uint32_t>>& live, bool keepBound = false);

// Once per key press. The UI thread's WM_GETMESSAGE hook feeds every message it removes from the queue into
// observe(); shouldFire() decides for one command (its own FireState):
// - called while a key-down is the current message: auto-repeat (lParam bit 30) and a second call for the same
//   message are dropped;
// - called from another message while the key of the last fresh key-down is still down (Cubase's posted-action
//   mode runs commands from a posted "PerformAction", one per key-down, auto-repeat included): only the first call of
//   that press fires; `held` is Windows' word that the key is still down (a key-up that never reached this thread,
//   Alt+Tab away while holding it, leaves `down` set);
// - otherwise (macro, remote, posted action after the key-up) it always fires.
struct KeyState {
    unsigned msg = 0;          // last message removed from the queue
    intptr_t lParam = 0;
    uint64_t serial = 0;       // messages removed so far
    uint64_t press = 0;        // fresh key-downs so far (auto-repeat does not count)
    uintptr_t downVk = 0;      // virtual key of the last fresh key-down
    bool down = false;         // ... and no key-up for it yet
};
struct FireState { uint64_t serial = 0, press = 0; };
void observe(KeyState& k, unsigned msg, uintptr_t wParam, intptr_t lParam);
bool shouldFire(const KeyState& k, FireState& f, bool held = true);

} // namespace cucu::keycmd
