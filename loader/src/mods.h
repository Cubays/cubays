#pragma once
#include <windows.h>
#include <cstring>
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

struct ModInfo {
    std::string  id, name, version, author, description, descriptionZh;   // description: English; zh empty = use it
    std::wstring dir;
    std::wstring dllPath;              // optional native part (in the mod folder)
    std::vector<std::string> cubaseVersions;
    std::vector<SkinFile> skin;
    std::vector<CommandDecl> commands; // key commands it declares (registered in Cubase whether enabled or not)
    bool enabled = true;               // wanted (mods.json)
    bool compatible = true;
    bool hotReload = true;             // manifest "hotReload": false opts out
    bool keepHooksOnExit = false;      // manifest "keepHooksOnExit": true keeps hooks enabled after CubaysModExit
    bool usesHooks = false;            // installed inline hooks -> reload needs a restart
    bool usesPatches = false;          // patched executable code -> reload needs a restart
    bool restartNeeded = false;        // its files changed (or went) on disk while it cannot reload: applies after a Cubase restart
    bool builtin = false;              // loader's own module (settings UI): hidden from mod lists
    uint32_t hostApi = 0;              // CubaysModApi the DLL exports; 0 = none (built before the merged CuHost layout)
    bool faulted = false;              // a callback faulted (runtime.h callMod): never called again until reloaded; error says why
    uint32_t manifestZones = 0;        // optional manifest "zones" bitmask (CuZone)
    uint32_t defaultZone = 0;          // optional manifest "defaultZone" (one CuZone bit)
    uint32_t lastSupportedZones = 0;   // runtime-registered zones (kept across disable/reload)
    HMODULE module = nullptr;          // loaded from a shadow copy
    std::wstring shadowPath;
    int generation = 0;
    std::string error;
    // The text for a UI language ("zh" / "en"); the language is only known once Cubase is up, so pick when showing.
    const std::string& descriptionFor(const char* lang) const
    {
        return !descriptionZh.empty() && lang && !strcmp(lang, "zh") ? descriptionZh : description;
    }
    // change detection for the watcher
    ULONGLONG stamp = 0;               // combined write times of mod.json + dll + skin files
};

// Scans %APPDATA%\Cubays\mods\<id>\mod.json. User preferences live in
// %APPDATA%\Cubays\mods.json { "disabled": ["id", ...], "zones": { "id": "right" } }.
// The built-in UI module (runtime\ui\ui.dll) is added as a hidden entry, loaded and
// hot-reloaded the same way.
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
void setModEnabled(const std::string& id, bool on);   // persists + applies live

// Fault isolation (runtime.h callMod). markFaulted: stop calling the mod at once and, once the stack has unwound,
// detach it like an unload without its exit and without FreeLibrary (its code may still be referenced); the DLL
// stays mapped until restart, a reload maps a fresh copy and clears the state.
bool modFaulted(const std::string& id);
void markFaulted(ModInfo& m, const std::string& reason);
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
