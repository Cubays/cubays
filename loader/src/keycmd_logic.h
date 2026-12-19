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
// Whether a mod's commands are registered with Cubase this session: only when the mod is switched on, made for this Cubase
// build and not built for a newer host API (the three things loadMod checks before it runs one; the API is read from the DLL
// file when the manifest is read, so Cubase's start sees it too). Cubase cannot unregister a command, so a mod that is off
// or refused must not register any: its commands would sit in the Key Commands dialog doing nothing.
bool commandsWanted(bool enabled, bool compatible, bool apiTooNew = false);

// Command names that Key Commands.xml lists under `category` (with or without a key). A listed command is one
// Cubase was told about at the last save: its binding (or the lack of one) is Cubase's, never the shadow copy's.
// `ok` false: the text is not a KeyCommands document.
std::set<std::string> listedCommands(const std::string& xml, const std::string& category, bool* ok = nullptr);

// Shadow binding copy (%APPDATA%\Cubays\keycommands.json): command name -> raw Cubase key values (u32 as in
// GKeyCommand+0x10). An entry with no keys records "no binding" (He cleared it, or Reset).
using Shadow = std::map<std::string, std::vector<uint32_t>>;
// What the file records besides the keys, per command name: `held` = the command's mod was switched off (or waits to be
// uninstalled) while its command was still registered, so the keys here are the ones to put back whatever Cubase's own file
// says (it lists the command without a key, or with another one, after a session that went on without the mod). It is cleared
// when they were put back. `owner` = the mod id of each entry (an uninstall deletes by it). `forgotten` = the mod was
// uninstalled: the key Cubase's file may still list for it is dropped, not re-attached, when the command is registered again.
struct Marks {
    std::set<std::string> held, forgotten;
    std::map<std::string, std::string> owner;
};
std::string shadowToJson(const Shadow& s, const Marks* marks = nullptr);
bool shadowFromJson(const std::string& text, Shadow& out, Marks* marks = nullptr);
// Which copy of the file to use: the file itself when it parses, else the last good copy (`.bak`, kept on every save), else
// nothing. `mainText` null: there is no file (a first start). `how` (optional): 0 file, 1 copy, 2 none usable.
bool chooseShadow(const std::string* mainText, const std::string* bakText, Shadow& out, Marks& marks, int* how = nullptr);

// What to put back at start: every (name, key) of the shadow whose command is declared this session and is not
// listed in the file Cubase loaded. Keys already bound to something are filtered later, live (addKey refuses too).
// A name in `held` is put back whatever the file lists.
std::vector<std::pair<std::string, uint32_t>> restorePlan(const Shadow& shadow, const std::set<std::string>& listed,
                                                          const std::set<std::string>& declared,
                                                          const std::set<std::string>* held = nullptr);

// Merges the live bindings of this session's declared commands into the shadow; entries of commands not declared
// this session stay as they were. `keepBound`: a recorded binding is never replaced by "none" (the session could not
// read Key Commands.xml, so a missing binding may be Cubase's drop rather than the user's choice). Returns true when
// the shadow changed.
bool mergeLive(Shadow& shadow, const std::set<std::string>& declared,
               const std::map<std::string, std::vector<uint32_t>>& live, bool keepBound = false);

// Rule: a command's kept bindings follow its mod. A switched-off, refused or uninstalled mod's entries are not touched by what
// Cubase shows or saves meanwhile: `capturable` picks, from the registered commands (name -> mod id), those whose mod is wanted
// (commandsWanted) right now; only these are merged by mergeLive. `forgetCommands` removes entries (an uninstall deletes the
// mod's kept bindings); true when something was removed.
// A held command waits for its restore: it is left out too, so a refused restore keeps what was kept.
std::set<std::string> capturable(const std::map<std::string, std::string>& modOfCommand, const std::set<std::string>& wantedMods,
                                 const std::set<std::string>* held = nullptr);
bool forgetCommands(Shadow& shadow, const std::set<std::string>& names);
// The entries an uninstall of `modId` deletes: those recorded for it, plus (files from before owners were recorded) the entries
// without a recorded owner that start with "<modId>." and are not another registered mod's (`ownerOf`: name -> mod id of the
// commands registered this session). Never an entry of another mod.
std::set<std::string> namesOfMod(const std::string& modId, const Shadow& shadow, const Marks& marks,
                                 const std::map<std::string, std::string>& ownerOf);

// An uninstall chose to delete the kept bindings and the mod's files are gone: whether that request still waits for a later start
// (`applied` false: keycommands.json could not be read, nothing was deleted). Settings have no such wait: their file is deleted
// or the deletion fails on its own.
bool keyDeletionWaits(bool deleteKeys, bool applied);

// A key given back to a command: who holds it now decides. `owner` is what Cubase's findBinding says ("" free, otherwise
// "<category>/<name>"). Free: put it back. Ours: already there. Other: not restored, the user is told (conflictText).
enum class KeyVerdict { Free, Ours, Other };
KeyVerdict keyVerdict(const std::string& owner, const std::string& commandName);

// A raw Cubase key value as the Key Commands dialog writes it ("Ctrl+Alt+Shift+J", "Ctrl+Left", "Num 5", "F5"): byte 3
// (bits 4 Ctrl, 2 Alt, 1 Shift, in that order), byte 2 = the key's index in Cubase's own key name table + 1 (1..77), or a
// character + 0x50 (letters upper-cased), or 0 with the character itself in the low value (punctuation). A value this does not
// know (another modifier bit, an index outside the table) is "key 0x<hex>": it still names the key without guessing.
std::string keyText(uint32_t raw);

// The "needs your attention" item for a binding that was not restored because its key is now used by another command:
// the notice's title and its lines (the command as "<Mod name> - <label>", the key, why), in English or Simplified Chinese.
struct ConflictText {
    std::string title;
    std::vector<std::string> lines;
};
ConflictText conflictText(const std::string& display, const std::string& key, bool zh);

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
