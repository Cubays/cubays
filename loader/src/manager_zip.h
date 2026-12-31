#pragma once
// Pure mod-.zip validation, streaming extraction, staging swap and user-facing
// install feedback formatting. Split out from manager.cpp so it can be linked
// and tested offline without Cubase, D2D or UI dependencies.
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

namespace cucu::manager {

inline constexpr uint64_t kDefaultMaxUncompressedBytes = 512ULL * 1024ULL * 1024ULL;
inline constexpr uint32_t kDefaultMaxZipEntries = 8192;
inline constexpr uint64_t kMaxModJsonBytes = 1024ULL * 1024ULL;

// How the incoming mod.json "version" ranks against the installed one.
enum class VersionOrder { Unknown, Older, Same, Newer };

// Dotted numeric versions ("1.2.3", optional leading "v", "-pre.release" below the plain release with SemVer 11 ordering
// of its dot-separated identifiers, "+build" ignored). Unknown when either side is empty, has a stray suffix or a number
// over 18 digits, unless the two strings are equal ignoring case.
VersionOrder compareModVersions(const std::string& incoming, const std::string& installed);

// What the zip would replace; handed to InstallZipOptions::confirmOverwrite before anything is touched.
struct OverwriteInfo {
    std::string id;
    std::string name;               // the incoming mod.json "name" (English; id when empty)
    std::string nameZh;             // optional localized Chinese name from mod.json
    std::string installedVersion;   // from the installed mod.json; empty when unreadable or absent
    std::string incomingVersion;
    VersionOrder order = VersionOrder::Unknown;
};

// What the zip says it is (its mod.json, read before anything is written); handed to InstallZipOptions::confirmTrust.
// All of it is the zip's own words: shown to the user only through formatTrustPrompt, which cleans and caps it.
struct TrustInfo {
    std::string id;
    std::string name;               // English; the id's folder name when mod.json names none
    std::string nameZh;             // optional localized Chinese name from mod.json
    std::string version;            // empty when mod.json has none
    std::string author;             // empty when mod.json has none
};

struct InstallZipOptions {
    uint64_t maxUncompressedBytes = kDefaultMaxUncompressedBytes;
    uint32_t maxEntries = kDefaultMaxZipEntries;
    // Called once the zip is validated (one top folder, a mod.json that names it, the id / minCubays checks below passed), before
    // the overwrite question and before any file or folder is written: "install only from sources you trust". Returning false
    // cancels the install: the result has cancelled = true and nothing on disk changed. A zip that fails validation never gets
    // here (its error is returned as it is). Not set (updates, programmatic installs, tests): no question.
    std::function<bool(const TrustInfo&)> confirmTrust;
    // Called once the zip is validated and a mod folder with the same id exists, before any file is written. Returning
    // false cancels the install: the result has cancelled = true and the installed mod is left untouched. Not set
    // (programmatic installs, tests): the existing mod is replaced without asking.
    std::function<bool(const OverwriteInfo&)> confirmOverwrite;
    // Returns true when the target mod id currently has a loaded DLL in memory
    // (so a locked folder can stay staged for next startup instead of failing).
    std::function<bool(const std::string& id)> isModLoaded;
    // An update of one mod (update.h): the zip must be that mod, whatever else its folder says. Empty = any mod.
    std::string expectId;
    // The zip's mod.json "minCubays" (the oldest core it runs on; only called when it names one): the text of why this
    // core cannot take it ("needs Cubays 1.2.0 or newer (this is 1.0.0)"), empty when it can. The install is refused with
    // that text before anything is written. Not set (tests): not checked.
    std::function<std::string(const std::string& minCubays)> checkMinCubays;
    // Extract into `modsRoot\.staging\<id>` and leave it there (the result has staged = true): applyStagedInstallsIn moves it
    // in at the next start. Nothing in the installed mod folder is touched (the automatic update install). Files go to
    // `.staging\.<id>.tmp` first and the folder takes its name only when the extraction is complete.
    bool stageOnly = false;
    // Set from another thread to stop the extraction (checked before each entry): the staging folder is removed again, nothing else
    // was touched, and the result has cancelled = true with no error. Not set: never stops early.
    const std::atomic<bool>* cancel = nullptr;
};

struct InstallZipResult {
    std::string id;
    std::string name;
    std::string nameZh;
    std::string version;
    std::string minCubays;        // the zip's mod.json "minCubays" (empty: none)
    std::string previousVersion;  // version of the mod folder that was replaced (empty: none, or unreadable)
    std::string error;        // empty on success
    bool staged = false;      // true when live folder was locked and staged for next start
    bool replaced = false;    // true when an existing mod folder was replaced or staged over
    bool cancelled = false;   // confirmTrust or confirmOverwrite said no, or InstallZipOptions::cancel was set: nothing was changed, error is empty
};

struct InstallFeedback {
    std::string canvasMessage;     // one-line footer text for the Lower Zone Mods tab
    std::string dialogText;        // Cubase alert body text (UTF-8)
    std::string primaryButton;     // first button ("OK" / "确定")
    std::string secondaryButton;   // second button ("Open Log" / "Mods Folder")
    bool isError = false;
    bool openLogOnSecondary = false;
};

// Cubase-style question for an install over an installed mod (UTF-8). A downgrade puts Cancel first, so Enter cancels.
struct OverwritePrompt {
    std::string text;
    std::string confirmButton;     // "Replace" / "Replace with Older Version"
    std::string cancelButton;
    bool cancelFirst = false;      // true for a downgrade
    bool warning = false;          // the incoming version is older
};
OverwritePrompt formatOverwritePrompt(const OverwriteInfo& info, bool zh);

// The plain MessageBox that asks when Cubase's alert cannot be shown: MB_ flags, and whether a result lets the install go on
// (only OK; Cancel, Esc and the X do not).
unsigned overwriteFallbackBoxStyle(const OverwritePrompt& q);
bool overwriteFallbackAccepted(int boxResult);

// Cubase-style question before a .zip installs (UTF-8): a mod is executable code, install only from sources you trust. The
// zip's name / version / author are cleaned (control and invisible characters out, capped) so a manifest cannot reshape the
// warning. Cancel is the first button, so Enter cancels; only the confirm button goes on.
struct TrustPrompt {
    std::string text;
    std::string confirmButton;     // "Install"
    std::string cancelButton;      // "Cancel"
};
TrustPrompt formatTrustPrompt(const TrustInfo& info, bool zh);

// The plain MessageBox that asks when Cubase's alert cannot be shown: OK / Cancel, defaulting to Cancel; only OK goes on
// (Cancel, Esc and the X do not).
unsigned trustFallbackBoxStyle();
bool trustFallbackAccepted(int boxResult);

// A mod's own introduction page (core 1.0.0): `<modDir>\docs\index.html`, as the path the system opens it with (the final path,
// junctions and links resolved). Empty when the mod has none: no such file, a folder in its place, or a path that leaves the
// mod folder (a `docs` junction or a link that points elsewhere). The mod folder itself may be a junction (a dev install); what
// the page resolves to must lie inside where that points. `why` (optional) says what was wrong, for the log.
std::wstring modIntroPage(const std::wstring& modDir, std::string* why = nullptr);

bool reservedModId(const std::string& id);
bool validModId(const std::string& id);
bool validPathSegment(const std::string& segment);

using MoveDirFn = std::function<bool(const std::wstring& from, const std::wstring& to)>;

// How long a folder move or delete keeps trying while it is refused for a file or folder that is open (access denied, a
// sharing or lock violation): a scanner (anti-virus, the search indexer) briefly opens files that were just written, and a
// folder with an open file in it cannot be renamed. A folder that stays in use (a loaded DLL) still fails, after this long.
inline constexpr unsigned kFsBusyRetryMs = 500;

// MoveFileExW (no flags) for a mod folder, tried again within kFsBusyRetryMs while it is refused as in use. The default
// mover of swapStagedFolder, removeModFolder and the staging step of installZipTo. GetLastError() is the last refusal.
bool moveDirRetrying(const std::wstring& from, const std::wstring& to);

// Moves `staged` into `live`, parking any existing `live` under `<modsRoot>\.trash`
// so a failure can roll back. If rollback fails, sets `*rollbackFailed = true` and
// fills `*error` with the `.trash` path where the previous mod folder remains.
// A `live` that cannot be renamed and holds a program (*.exe, which may be running
// with the folder as its working directory) has its files moved one by one instead,
// with the same all or nothing result.
bool swapStagedFolder(const std::wstring& modsRoot, const std::wstring& staged, const std::wstring& live,
                      std::string* error = nullptr, bool* rollbackFailed = nullptr,
                      const MoveDirFn& moveFn = {});

// Installs a Patchbay-style mod zip (one top folder named after mod.json "id")
// into `modsRoot`. Handles both '/' and '\' zip entry separators and streams
// from/to disk without loading the whole archive into memory.
InstallZipResult installZipTo(const std::wstring& zipPath, const std::wstring& modsRoot,
                              const InstallZipOptions& opts = {});

// Moves `modsRoot\.staging\<id>` into `modsRoot\<id>` (called at startup before
// discovery), and deletes what earlier installs and uninstalls left in `.trash` (a
// program that was still running; a successful installZipTo does the same).
// Returns the number of staged mods applied; invokes `onEntry` (if
// provided) for each attempted entry with (id, applied, detail). A staged folder without a parseable mod.json naming
// that id (a partial extraction) is deleted instead (applied = false); unfinished `.<id>.tmp` folders are deleted.
int applyStagedInstallsIn(const std::wstring& modsRoot,
                          const std::function<void(const std::string& id, bool applied, const std::string& detail)>& onEntry = {});

// Uninstall: `modsRoot\<id>` is moved to `modsRoot\.trash\<id>-<tick>-<pid>` and deleted there (a junction or
// symlink inside is unlinked, never followed), and a staged update `modsRoot\.staging\<id>` is dropped so the next
// start does not bring the mod back. Removed: the folder is gone (or was not there: `wasMissing`). InUse: it could not be
// moved (a file in it is open): nothing changed but the staged update; try again later (next start). Leftovers that
// could not be deleted after the move stay in `.trash` (`leftover`), out of the Mods folder. `error` says what failed.
enum class RemoveResult { Removed, InUse, Invalid };
struct RemoveOutcome {
    RemoveResult result = RemoveResult::Invalid;
    bool wasMissing = false;
    bool stagedDropped = false;      // a staged update was there and is gone
    bool leftover = false;
    std::string error;
};
RemoveOutcome removeModFolder(const std::wstring& modsRoot, const std::string& id, const MoveDirFn& moveFn = {});
// Only the staged update part of it (a mod that keeps running until the next start): true when none is left.
bool dropStagedUpdate(const std::wstring& modsRoot, const std::string& id);

// Does an install of a mod that was already there leave it switched off? Only when the user switched it off (mods.json
// "disabled") and it is not an uninstalled mod: an uninstall also puts the mod on "disabled" (and on "uninstall", so its folder
// is deleted at the next start), but installing it again is the opposite choice, so it is switched on and stays.
inline bool installKeepsDisabled(bool replaced, bool userDisabled, bool uninstallPending)
{
    return replaced && userDisabled && !uninstallPending;
}

// Formats localized feedback for Settings -> Mods (Cubase alert) and the Lower
// Zone Mods tab footer. `existingNeedsRestart` is true when an already-loaded
// mod uses hooks/patches or has hotReload=false. `keptDisabled` is true when the replaced mod was switched off by the
// user and stays off.
InstallFeedback formatInstallFeedback(const InstallZipResult& res, bool existingNeedsRestart, bool zh,
                                      bool keptDisabled = false);

} // namespace cucu::manager
