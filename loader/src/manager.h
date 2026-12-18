#pragma once
#include <atomic>
#include <string>
#include <cubays/cubays.h>

namespace cucu::manager {

// Cubays' own "Mods" tab: its own Cubase tab in the Lower Zone (beside MixConsole), showing the UI module's native
// page (the canvas list without it). Where it shows is the user's choice (coreprefs.h, Settings > Mods > Cubays):
// CU_ZONE_LOWER, or 0 = hidden (not registered). Settings > Mods is always there.
void registerTab();
uint32_t modsTabZone();
// Stores the choice and applies it at once (the tab goes, or comes back). False: not a place this version offers
// (only CU_ZONE_LOWER and 0), or cubays.json could not be written. UI thread, outside widget callbacks.
bool setModsTabZone(uint32_t zone);
void applyModsTabZone();        // registers the tab again where the stored choice says (UI thread)

// An install dialog or an uninstall is running: the other one waits (refused, logged).
bool busy();
struct BusyScope {              // marks an uninstall as running; held() false: something else already is
    BusyScope();
    ~BusyScope();
    bool held() const { return held_; }
private:
    bool held_;
};

// Installs a Patchbay-style mod zip (one top folder named after mod.json "id")
// into %APPDATA%\Cubays\mods. Returns empty string on success, else the error.
std::string installZip(const std::wstring& zipPath, std::string* outId = nullptr);

// An update of one mod from its release zip (updater.cpp, once the zip is downloaded and checked against its .sha256): the install
// path of "Install .zip" without the dialogs. The zip must be mod `expectId` and run on this core (its mod.json "minCubays");
// the mod stays off when the user had switched it off, an uninstall that waits for the restart is cancelled. `restart`: the new
// version loads only after a Cubase restart (the old one is loaded and cannot reload, or the folder was only staged). UI thread,
// outside widget callbacks. `error` empty = installed.
struct UpdateResult {
    std::string error;
    std::string id, name, nameZh, version, previousVersion;
    bool restart = false;
    bool keptDisabled = false;
    bool cancelled = false;             // stageUpdateZip: stopped on request, nothing staged (error empty)
};
UpdateResult installUpdateZip(const std::wstring& zipPath, const std::string& expectId);

// The automatic update install (updater.cpp): the same zip checks as installUpdateZip, but the new files are only put into
// mods\.staging\<id>. The installed mod is not touched; the next start moves them in (applyStagedInstalls), before any mod
// loads. `error` empty = staged; `restart` is then true (it applies at the next start).
// Safe on any thread (the automatic install runs it on the update worker): it reads no mod list and holds the busy mark, so an
// uninstall or install dialog waits meanwhile. `cancel` set from another thread: the extraction stops, the staging folder is removed
// and the result has cancelled = true, no error.
UpdateResult stageUpdateZip(const std::wstring& zipPath, const std::string& expectId, const std::atomic<bool>* cancel = nullptr);
// Deletes a staged update of this mod (mods\.staging\<id>): true when none is left. For a mod that went away after its update
// was staged, so the next start does not bring it back.
bool dropStaged(const std::string& modId);

// Moves mods\.staging\<id> into place (run at startup before discovery).
void applyStagedInstalls();

// The mod list changed (watcher, install): repaint every open manager view.
void refresh();
// "Install .zip" button: file dialog, the trust question (a mod is executable code), install, enable. UI thread, outside widget callbacks.
void installFromDialog();

// The manager's canvas class (Settings page and the Lower Zone tab share it).
const CuCanvasClass* canvasClass();

// Mod ids the loader keeps for itself ("cubays").
bool reservedModId(const std::string& id);

} // namespace cucu::manager
