#pragma once
#include <windows.h>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace cucu {

struct SkinFile {
    std::string virtualPath;   // "mods/<id>/<file>"
    std::string bytes;
};

struct CommandDecl {                   // mod.json "commands" entry (keycmd.cpp)
    std::string id, labelEn, labelZh;  // id: ASCII [A-Za-z0-9._-], never renamed; labels: dialog text
};

// Why a mod was stopped for this session (mirrors CuUiApi::modFaulted return values).
enum class FaultStop : uint8_t {
    None = 0,
    ModFault = 1,             // the mod's own callback faulted
    NestedUnstable = 2,       // Cubase faulted inside this mod's nested dialog loop; Cubase entered unstable mode (R4)
    NestedNoUnstable = 3,     // same, on a Cubase build without unstable-mode signatures (passed on; N10)
    CoreFault = 4,            // Cubays core faulted while this mod's callback was unwound (not this mod's fault; N4)
};

struct ModInfo {
    std::string  id, name, nameZh, version, author, description, descriptionZh;   // name/description: English; zh empty = use it
    std::string  repo;                 // optional manifest "repo": "<owner>/<name>" on GitHub, where the update check looks (update_logic.h); empty = none
    std::string  minCubays;            // optional manifest "minCubays": the oldest core this mod runs on; empty = any (checked when a zip is installed)
    std::wstring dir;
    std::wstring dllPath;              // optional native part (in the mod folder)
    std::vector<std::string> cubaseVersions;
    std::vector<SkinFile> skin;
    std::vector<CommandDecl> commands; // key commands it declares (registered in Cubase only while it is on and made for this build)
    bool enabled = true;               // wanted (mods.json)
    bool compatible = true;
    bool hotReload = true;             // manifest "hotReload": false opts out
    bool keepHooksOnExit = false;      // manifest "keepHooksOnExit": true keeps hooks enabled after CubaysModExit
    bool usesHooks = false;            // installed inline hooks -> reload needs a restart
    bool usesPatches = false;          // patched executable code -> reload needs a restart
    bool restartNeeded = false;        // its files changed (or went) on disk while it cannot reload: applies after a Cubase restart
    bool builtin = false;              // loader's own module (settings UI): hidden from mod lists
    uint32_t hostApi = 0;              // CubaysModApi the DLL exports; 0 = none (built before the merged CuHost layout)
    uint32_t fileApi = 0;              // the same, read from the DLL file when the manifest is read (nothing is loaded); 0 = none / unreadable
    bool apiTooNew = false;            // fileApi is newer than this core's CUBAYS_API_VERSION: refused, registers no key command
    bool faulted = false;              // a callback faulted (runtime.h callMod): never called again until reloaded; error says why
    FaultStop faultStop = FaultStop::None;   // why it was stopped (R4, N4, N10)
    std::string crashed;               // on mods.json "crashed" (safestart.h): since when; not started until switched on by hand
    bool uninstallPending = false;     // on mods.json "uninstall": uninstalled, its folder goes at the next start
    uint32_t manifestZones = 0;        // optional manifest "zones" bitmask (CuZone)
    uint32_t defaultZone = 0;          // optional manifest "defaultZone" (one CuZone bit)
    uint32_t lastSupportedZones = 0;   // runtime-registered zones (kept across disable/reload)
    HMODULE module = nullptr;          // loaded from a shadow copy
    std::wstring shadowPath;
    int generation = 0;
    std::string error;
    // The text for a UI language ("zh" / "en"); the language is only known once Cubase is up, so pick when showing.
    const std::string& nameFor(const char* lang) const
    {
        return !nameZh.empty() && lang && !strcmp(lang, "zh") ? nameZh : name;
    }
    const std::string& descriptionFor(const char* lang) const
    {
        return !descriptionZh.empty() && lang && !strcmp(lang, "zh") ? descriptionZh : description;
    }
    // change detection for the watcher
    ULONGLONG stamp = 0;               // combined write times of mod.json + dll + skin files
};

// Scans %APPDATA%\Cubays\mods\<id>\mod.json. User preferences live in
// %APPDATA%\Cubays\mods.json { "disabled": ["id", ...], "crashed": [{ "id", "date", "reason" }, ...], "zones": { "id": "right" },
// "uninstall": [{ "id", "deleteSettings": true, "deleteKeys": true }, ...] }; a crashed mod is off like a disabled one until it is switched on
// again; an uninstalled one is off and its folder goes at the next start (sweepUninstalls).
// The built-in UI module (runtime\ui\ui.dll) is added as a hidden entry, loaded and
// hot-reloaded the same way. In safe mode (safestart.h) no mod but the built-in UI module loads.
std::vector<ModInfo>& discoverMods(const std::string& hostVersion);
std::vector<ModInfo>& mods();          // includes built-in entries: user-facing lists skip m.builtin
ModInfo* findMod(const std::string& id);   // UI thread
// The manifest path (<dir>\mod.json) of mod `id`, built-in entries excepted. Any thread.
bool modManifest(const std::string& id, std::wstring& path);

void startMods();                      // initial load of every enabled mod
void stopMods();                       // shutdown: exit callbacks, DLLs stay mapped

// Live operations (UI thread). Native parts are loaded from a shadow copy, so the
// files in the mod folder can be rebuilt or replaced while Cubase runs.
bool loadMod(ModInfo& m);
bool unloadMod(ModInfo& m, std::string* why = nullptr);
bool reloadMod(const std::string& id, std::string* why = nullptr);
bool modUninstallPending(const std::string& id);   // uninstalled, its hooks keep it running (or its folder is in use): the folder goes at the next start
bool modUserDisabled(const std::string& id);   // the user switched it off: on mods.json "disabled" (also for a mod that is not registered)
void setModEnabled(const std::string& id, bool on);   // persists + applies live; on also takes it off "crashed"
void addCrashed(const std::string& id, const std::string& reason);   // crash sentinel (safestart.cpp), before discoverMods

// Uninstall (Settings > Mods "Uninstall..."; the user was asked, and the project data cleared, before). UI thread, outside
// every mod callback. A mod that is not running hooks or patches is unloaded, its tabs and Inspector sections go, its
// folder is removed (via .trash), a staged update of it is dropped, it leaves every mods.json list and the list: Removed.
// A running mod with hooks or patches keeps running; it goes on mods.json "disabled" and "uninstall" and its folder is
// removed at the next start (sweepUninstalls): Pending. A folder that cannot be moved (a file in use): the mod is off now
// and treated the same way: InUse. `deleteSettings`: its settings\<id>.json goes too, `deleteKeys`: its kept key command
// bindings go too, each once its files really go (now, or at the next start with the folder, so an uninstall switched off
// again before the restart loses neither); kept, a reinstall finds them.
// Busy: an install or another uninstall is running, or a mod callback is on the stack; nothing changed.
// Never call it from a mod callback (the ui.dll's widget callbacks and ui::post tasks count as one): g_mods loses the entry and the
// module is freed; api.cpp runs it as an owner-less core task. `beforeUnload` runs once the uninstall can no longer be refused (not
// busy, not in a mod callback) and before the mod is unloaded (so it still hears events); false from it stops the uninstall with
// nothing changed: Stopped.
enum class Uninstall { Removed, Pending, InUse, Busy, Unknown, Stopped };
Uninstall uninstallMod(const std::string& id, bool deleteSettings, bool deleteKeys, const std::function<bool()>& beforeUnload = {});
bool settingsFileExists(const std::string& id);   // settings\<id>.json is there
// runtimeStart, before staged installs and discovery: removes the folders of the mods on mods.json "uninstall" and
// takes them off every list. A failure keeps the id on the list (logged), tried again at the next start.
void sweepUninstalls();

// Fault isolation (runtime.h callMod). markFaulted: stop calling the mod at once and, once the stack has unwound,
// detach it like an unload without its exit and without FreeLibrary (its code may still be referenced); the DLL
// stays mapped until restart, a reload maps a fresh copy and clears the state.
// modFaulted returns 0 (not faulted), 1 (mod faulted), 2 (nested Cubase fault, unstable mode on),
// 3 (nested Cubase fault, unstable mode unavailable / passed on), or 4 (Cubays core fault unwound its callback).
int modFaulted(const std::string& id);
void markFaulted(ModInfo& m, const std::string& reason, FaultStop kind = FaultStop::ModFault);
// The image of a mod a fault stopped (marked faulted, or stopped by a fault filter before the stack unwound, runtime.h
// modStopped), else nullptr. UI thread.
HMODULE faultedImage(const std::string& id);

// Multi-zone placement (Settings -> Mods "Location" choice, persisted in mods.json).
uint32_t modSupportedZones(const std::string& id);
uint32_t modActiveZone(const std::string& id);
uint32_t modPreferredZone(const std::string& id);
void     setModPreferredZone(const std::string& id, uint32_t zone); // persists + moves live

// Polls the mods folder (~1/s): new folders load, removed ones unload, changed
// files reload (after the files stopped changing for ~0.7 s).
void startWatcher();
void cleanShadowCopies();              // startup: delete stale shadow DLLs

} // namespace cucu
