#pragma once
// Update check: GitHub Releases of the core (update_logic.h kCoreRepo) and of each mod that names its repo in mod.json.
// , "Addendum 2026-12-14: update check". Pure rules: update_logic.h.
// One worker thread at a time (a check or a download); it holds a reference on the core DLL and lets it go when it ends
// (FreeLibraryAndExitThread), so the core is never unmapped under it. Callbacks run on the worker thread: post to the
// UI thread from them (runtime.h postToUi). State: %APPDATA%\Cubays\update-state.json (last check, rate limit, ETags).
#include <atomic>
#include <functional>
#include <string>
#include <vector>
#include "update_logic.h"

namespace cucu::update {

struct Target {
    std::string key;                // "core" or "mod:<id>" (as notice.h keys)
    std::string modId;              // empty for the core
    std::string repo;               // "<owner>/<name>"
    std::string installedVersion;
    bool core = false;
};

enum class Status {
    UpToDate,                       // the latest release is not newer than what is installed
    Available,                      // a newer release: see Found
    NoRelease,                      // 404: the repo has no published release, or is not public
    RateLimited,                    // GitHub's unauthenticated limit; Outcome::retryAt says until when
    Failed,                         // no usable answer: error says why
};

struct Found {
    Target target;
    Status status = Status::Failed;
    Release release;                // the latest release (Available, UpToDate)
    std::string notes;              // changelog sections from installed to latest (Available), zh-CN when asked
    Asset package;                  // the mod zip / core installer; name empty when the release has none
    Asset checksum;                 // "<package>.sha256"; name empty when the release has none
    std::string error;
};

struct Outcome {
    std::vector<Found> items;       // in the order of the targets
    int available = 0;
    int failed = 0;                 // Failed or RateLimited
    bool reached = false;           // at least one answer from GitHub
    bool cancelled = false;         // shutdown cut it short
    int64_t retryAt = 0;            // RateLimited: unix seconds when GitHub takes requests again
};

// UI thread. Whether the automatic check should run now (update_logic automaticDue with the state file's last check).
bool automaticDue(Frequency f);
// Any thread. Starts a check on the worker thread; false when a check or a download is running (nothing started).
// `zh`: pick CHANGELOG.zh-CN.md notes. The state file's last check is set to now when it starts. `done` runs once, on the
// worker thread. `mirrors` (update_logic parseMirrors): release data and the changelog come from GitHub direct, and from a
// mirror only when direct fails (UrlUse::Metadata).
bool checkAsync(std::vector<Target> targets, bool zh, std::vector<std::string> mirrors, std::function<void(const Outcome&)> done);
// Any thread. Downloads `f.package` to `dest` and checks it against `f.checksum` (parseSha256File); the file is written
// as "<dest>.part" and renamed only when the digest matches. No checksum asset = refused. `done(ok, error)` runs once,
// on the worker thread. false when the worker is busy (nothing started). The .sha256 is fetched like metadata (GitHub
// direct first); the package from the mirrors in order, then GitHub direct (UrlUse::Download); a package that does not
// match the digest counts as a failed try and the next one is used.
// `after` (optional): a step run on the worker once the package is there and checked, before `done` (the automatic install stages
// the mod in it, so the unpacking is never on the UI thread). It returns the error text, empty = fine, and should stop early
// when `cancel` is set. cancelJob() stops the job at the next read (a stalled connection ends at its timeout): `done` then gets
// ok = false with kCancelledError.
constexpr char kCancelledError[] = "cancelled";
using AfterFn = std::function<std::string(const std::wstring& zipPath, const std::atomic<bool>& cancel)>;
bool downloadAsync(const Found& f, const std::wstring& dest, std::vector<std::string> mirrors,
                   std::function<void(bool ok, const std::string& error)> done, AfterFn after = {});

// Where the running download job is (any thread), for a progress popup: downloading `bytes` of `total` (the release's size for
// the package; 0 = unknown), or in its `after` step.
enum class JobPhase { None, Download, Stage };
struct JobProgress {
    JobPhase phase = JobPhase::None;
    uint64_t bytes = 0, total = 0;
};
JobProgress jobProgress();
void cancelJob();                   // any thread: the running download job ends (see downloadAsync); no effect on a check

// The releases of one repo as a version list (update_logic buildVersionChoices), at most kVersionListMax: one request for
// the list, and for a mod one for the mod.json of each release that has a package (its "minCubays"; a file that cannot be read
// leaves that version enabled: the install itself refuses a zip the core is too old for).
constexpr size_t kVersionListMax = 15;
struct Versions {
    std::vector<VersionChoice> choices;
    bool reached = false;           // GitHub (or a mirror) answered
    bool cancelled = false;
    int64_t retryAt = 0;            // the rate limit: unix seconds
    std::string error;              // empty: the list is there (it may be empty)
};
bool versionsAsync(Target t, std::string coreVersion, std::vector<std::string> mirrors, std::function<void(const Versions&)> done);
bool busy();
// Shutdown (UI thread): cancels the running request and waits up to `waitMs` for the worker to end. A worker still
// running afterwards keeps the core mapped until it ends.
void shutdown(unsigned waitMs = 2000);

} // namespace cucu::update
