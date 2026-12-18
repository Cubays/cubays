#pragma once
// Update check, UI-thread side: what the Mods page shows and does with it. ,
// "Addendum 2026-12-14: update check" and "Addendum 2026-12-15: changelog viewer"; the network side is update.h, the pure
// rules are update_logic.h and changelog_logic.h. Everything here runs on the UI thread; the worker's answers are posted to it.
//   - an automatic check once Cubase has settled (coreprefs updateMode not "off", as often as updateFrequency says, never in safe
//     mode), whose answer shows for about 5 s in the bottom-right notice (notice::flash), both when it found something and when
//     it failed. Mode "install" also downloads the new mod versions the target allows (only mods whose own Auto update switch is
//     on, coreprefs modAutoUpdate) and stages them (manager::stageUpdateZip, on the update worker right after the download): they
//     go in at the next Cubase start, before any mod loads, and are never swapped in during the session; the core is only ever
//     notified. While that runs a popup says "Installing update for <mod>…" with the progress and a Cancel button
//     (notice::progressStart); Cancel stops the download or the staging and leaves the installed version untouched;
//   - a manual check (the page's "Check for updates"), whose answer is the page's status line;
//   - per item ("" = the core, else a mod id): up to date / update available / working / installed; Install downloads the
//     package, checks it against its .sha256 and installs it: a mod through the zip install path, the core by starting its
//     setup (which asks for administrator rights and for Cubase to be closed; the core counts as updated only after the restart,
//     the page says "setup started" until then). Nothing installs without that click (or the install mode, for mods);
//   - per item a version choice: the repo's releases, an older one included (a downgrade asks first), versions that need a newer
//     Cubays shown disabled. Same download, check and install as the Install button.
#include <cstdint>
#include <string>
#include <vector>
#include "update_logic.h"

namespace cucu::updater {

void start();                           // lateStart: schedules the automatic check, clears old downloads
void stop();                            // shutdown: cancels the worker

enum class State {
    None,           // not checked yet, no repo, or no update is offered (an uninstall is pending)
    UpToDate,
    Available,      // a newer release; canInstall says whether Cubays can install it
    Working,        // downloading / installing it
    Installed,      // a mod installed this session: `restart` says whether it runs only after a Cubase restart
    SetupStarted,   // the core: its setup was started. Not installed yet (the user may cancel at "close Cubase"); the version
                    // shows as new only after the restart. A new check offers the update again.
    Staged,         // a mod: the automatic install downloaded `version` and staged it; it goes in at the next Cubase start
};

struct Item {
    State state = State::None;
    std::string version;                // the latest release (Available, Working, SetupStarted, UpToDate), or the one installed (Installed)
    bool canInstall = false;            // Available: the release has a package and its .sha256
    bool restart = false;               // Installed: loads after a Cubase restart
    std::string error;                  // Available: why it cannot be installed, or why the last attempt failed
};
Item itemFor(const std::string& modId);

struct Status {
    bool checking = false;              // a check is running
    bool working = false;               // an update is downloading / installing
    bool checked = false;               // a check finished this session
    bool reached = false;               // ... and GitHub answered
    int available = 0;
    int failed = 0;
    int64_t checkedAt = 0;              // unix seconds
    int64_t retryAt = 0;                // the rate limit: when GitHub takes requests again; 0 = none
    std::string error;
};
Status status();

void checkNow();                        // the page's button
void installUpdate(const std::string& modId);   // the page's Install button; "" = the core

// The changelog view of the core ("") or a mod (changelog_logic.h viewText): the installed CHANGELOG file in Cubase's language
// (CHANGELOG.zh-CN.md when Cubase is Chinese and the file is there, else CHANGELOG.md), with the sections of an available
// update on top.
std::string changelogFor(const std::string& modId);

// The version choice of the core ("") or a mod. None: not asked for (or the mod has no repo: Unavailable).
enum class ListState { None, Loading, Ready, Failed, Unavailable };
struct VersionRow {
    std::string version;
    int relation = 0;                   // against the installed version (the running core): -1 older, 0 it, 1 newer
    update::Why why = update::Why::Ok;  // not Ok: shown disabled
    std::string minCubays;              // NeedsNewerCore: the Cubays version it needs
};
struct VersionList {
    ListState state = ListState::None;
    std::string error;
    std::vector<VersionRow> rows;       // newest first
};
VersionList versionsFor(const std::string& modId);
void loadVersions(const std::string& modId);    // the row's "Choose version" button: fetches the list on the worker
void hideVersions(const std::string& modId);
// Installs one version of the list: the same download, .sha256 check and install as the Install button; an older version asks
// first (Cancel is the first button), the core's setup is started as for an update.
void installVersion(const std::string& modId, const std::string& version);

} // namespace cucu::updater
