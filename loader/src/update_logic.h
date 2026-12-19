#pragma once
// Update check: the pure part (no network, no Cubase), checked offline by build/cubays-update-selftest.exe.
// , "Addendum 2026-12-14: update check". A mod names its public GitHub
// repo in mod.json "repo"; the core's is kCoreRepo. One "latest release" request per repo and check, conditional on the
// ETag of the last answer (a 304 does not count against GitHub's unauthenticated limit of 60 requests an hour); the
// automatic check runs as often as the Frequency setting says. Versions rank with manager::compareModVersions (SemVer).
// Update settings (mode, target, frequency, mirrors, version choice): "Addendum 2026-12-15 (afternoon)" of the same note.
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace cucu::json { struct Value; }

namespace cucu::update {

constexpr char kCoreRepo[] = "Cubays/cubays";
constexpr int64_t kCheckInterval = 24 * 60 * 60;    // seconds between automatic checks (Frequency::Daily)
constexpr int64_t kWeekInterval = 7 * kCheckInterval;   // Frequency::Weekly
constexpr size_t kNotesMax = 64 * 1024;             // changelog text kept for one row (whole sections only)
constexpr size_t kChecksumFileMax = 64 * 1024;      // a .sha256 asset larger than this is not one

// --- settings (Settings > Mods > Cubays; stored by coreprefs) -------------------------------------------------------------
// Mode: Off = no automatic check; Notify = check and say what is new (the default); Install = also download new mod versions
// and stage them for the next Cubase start (the core is never installed by itself: its setup needs administrator rights
// and a restart). Target setting (for Install): Latest = any newer release; FixesOnly = only a patch release inside the installed
// major.minor, the rest is notified. Frequency: how often the check runs at Cubase start.
enum class Mode { Off, Notify, Install };
enum class AutoTarget { Latest, FixesOnly };
enum class Frequency { EveryStart, Daily, Weekly };
constexpr Mode kDefaultMode = Mode::Notify;
constexpr AutoTarget kDefaultAutoTarget = AutoTarget::Latest;
constexpr Frequency kDefaultFrequency = Frequency::Daily;

// The stored names (cubays.json); an unknown or empty name is the default.
inline const char* modeName(Mode m) { return m == Mode::Off ? "off" : m == Mode::Install ? "install" : "notify"; }
inline Mode modeFromName(std::string_view s) { return s == "off" ? Mode::Off : s == "install" ? Mode::Install : s == "notify" ? Mode::Notify : kDefaultMode; }
inline const char* targetName(AutoTarget t) { return t == AutoTarget::FixesOnly ? "fixes" : "latest"; }
inline AutoTarget targetFromName(std::string_view s) { return s == "fixes" ? AutoTarget::FixesOnly : s == "latest" ? AutoTarget::Latest : kDefaultAutoTarget; }
inline const char* frequencyName(Frequency f) { return f == Frequency::EveryStart ? "start" : f == Frequency::Weekly ? "weekly" : "daily"; }
inline Frequency frequencyFromName(std::string_view s) { return s == "start" ? Frequency::EveryStart : s == "weekly" ? Frequency::Weekly : s == "daily" ? Frequency::Daily : kDefaultFrequency; }

// May the automatic install take `candidate` (a version newer than `installed`) under the target? Latest: any newer one.
// FixesOnly: only when major and minor are the installed ones (1.2.0 -> 1.2.1, not 1.3.0 or 2.0.0); a version that cannot be
// ranked, or has no minor, is not a fix.
bool targetAllows(AutoTarget t, const std::string& installed, const std::string& candidate);

// --- mod.json ---------------------------------------------------------------------------------------------------------
// "<owner>/<name>" as GitHub allows it: owner [A-Za-z0-9-] 1..39, no leading or trailing '-'; name [A-Za-z0-9._-]
// 1..100, not "." or "..".
bool validRepo(std::string_view repo);
std::string manifestRepo(const json::Value& manifest);        // mod.json "repo"; empty when missing or not valid
std::string manifestMinCubays(const json::Value& manifest);   // mod.json "minCubays": the oldest core it runs on
// The running core satisfies a mod.json "minCubays": empty = any core; a version that cannot be ranked = not satisfied.
bool coreSatisfies(const std::string& minCubays, const std::string& coreVersion);

// --- GitHub releases --------------------------------------------------------------------------------------------------
struct Asset {
    std::string name;
    std::string url;                // browser_download_url
    uint64_t size = 0;
};
// An asset address is accepted only on GitHub's own hosts: github.com (what browser_download_url really is:
// https://github.com/<owner>/<repo>/releases/download/<tag>/<name>), and raw / objects / release-assets .githubusercontent.com
// (where GitHub sends the download on to). https only, no user name or port. Release data that came from a mirror (only when
// GitHub itself was unreachable) can therefore not point the download at another server. With `repo` ("<owner>/<name>", case does
// not matter) the address must also be that repo's own release download: https://github.com/<repo>/releases/download/..., so
// release data cannot name an asset of some other repo either. Empty `repo`: any repo.
bool isGithubAssetUrl(std::string_view url, std::string_view repo = {});
// A name that is one plain file name (manager::validPathSegment, which alone lets '/' and '\\' through because it checks one piece of a
// path): the download is written to <updates folder>\<name>, so a name with a separator would leave that folder.
bool isSafeAssetName(std::string_view name);

struct Release {
    std::string tag;                // tag_name
    std::string version;            // tag without a leading "v"
    std::string name;
    std::string body;               // release notes (Markdown)
    std::string htmlUrl;
    bool prerelease = false;
    std::vector<Asset> assets;
};

std::string versionFromTag(std::string_view tag);             // "v1.2.3" -> "1.2.3"; other tags unchanged
// The version a changelog heading line ("## 1.2.3 - date", "## [1.2.3] - date", "## v1.2.3") names; empty when the line is
// no version heading ("## Unreleased"). The first two characters are skipped, whatever they are.
std::string headingVersion(std::string_view line);
bool parseRelease(const json::Value& v, Release& out, std::string_view repo = {});   // a GitHub REST release object; false: no tag_name
                                                                                          // (assets of another repo than `repo` are dropped, see isGithubAssetUrl)

std::string latestReleaseUrl(const std::string& repo);        // https://api.github.com/repos/<repo>/releases/latest
constexpr int kReleaseListSize = 30;                          // releases asked for when listing versions
std::string releaseListUrl(const std::string& repo);          // https://api.github.com/repos/<repo>/releases?per_page=30
bool parseReleaseList(const json::Value& v, std::vector<Release>& out, std::string_view repo = {});   // a JSON array of releases; entries without a tag are skipped
// A file of the repo at a tag, from raw.githubusercontent.com (a mod's mod.json: its "minCubays").
std::string rawFileUrl(const std::string& repo, const std::string& tag, const std::string& path);
// CHANGELOG.md (or CHANGELOG.zh-CN.md) of the repo at a tag, from raw.githubusercontent.com (no API request).
std::string changelogUrl(const std::string& repo, const std::string& tag, bool zh);

// The package to install: a mod's "<id>-<version>.zip", else its only "<id>-<digit or v+digit>*.zip"; the core's
// "Cubays-Setup-<version>.exe", else its only "Cubays-Setup-<digit or v+digit>*.exe". Names compare without case.
// nullptr: none, or more than one candidate.
const Asset* pickModZip(const Release& r, const std::string& modId);
const Asset* pickCoreInstaller(const Release& r);
const Asset* pickChecksum(const Release& r, const Asset& package);   // "<package name>.sha256"

// Does the automatic install take this update? Only in the install mode, only a mod (the core is only ever notified), only a mod
// whose own "Auto update" switch is on (coreprefs modAutoUpdate; a mod with it off is only named in the notice), only a release
// with a package and its .sha256 under a name that is safe to write, and only a version the target allows.
bool autoInstallTakes(Mode mode, AutoTarget target, bool core, bool modSwitchOn, const Asset& package, const Asset& checksum,
                      const std::string& installed, const std::string& candidate);

// Until when GitHub refuses unauthenticated requests (unix seconds), from an answer's status and headers: 403 / 429
// with x-ratelimit-remaining 0 -> x-ratelimit-reset; 403 / 429 with retry-after -> now + that. 0: not a rate limit.
int64_t rateLimitUntil(int status, std::string_view remaining, std::string_view reset, std::string_view retryAfter,
                       int64_t now);

// --- changelog --------------------------------------------------------------------------------------------------------
// The sections of a Keep a Changelog file ("## 1.2.3 - date", also "## [1.2.3] - date" and "## v1.2.3") whose version
// is above `installed` and at most `latest`, newest first as in the file, each with its heading; text before the first
// section, "## Unreleased" and headings that are no version are left out. Line ends become "\n". Whole sections only,
// up to kNotesMax (at least the first). Empty when no section matches.
std::string sliceChangelog(std::string_view text, const std::string& installed, const std::string& latest);
// The notes for a row: the zh-CN slice when Cubase shows Chinese and it has one, else the English slice, else the
// release body (cut to kNotesMax).
std::string chooseNotes(const std::string& zhSlice, const std::string& enSlice, const std::string& releaseBody, bool zh);

// --- download mirrors -------------------------------------------------------------------------------------------------------
// The setting is text with one URL prefix per line (the Settings field is one line: spaces separate them there). A download URL
// becomes "<prefix><original GitHub URL>". Empty by default and no list of our own: a mirror is something the user chose and
// trusts for what it serves when GitHub itself cannot be reached (the package is checked against the .sha256, but that file
// comes from the mirror too when GitHub is down).
constexpr size_t kMirrorsMax = 8;
constexpr size_t kMirrorLenMax = 300;
// The prefixes in the text, in order: split at white space; only https:// addresses with a host, no control characters, quotes
// or angle brackets, at most kMirrorLenMax bytes; a prefix that does not end in '/', '=', '?' or '&' gets a '/' (so
// "https://m.example" works); repeated ones (without case) and those past kMirrorsMax are dropped.
std::vector<std::string> parseMirrors(std::string_view text);
std::string mirrorUrl(const std::string& prefix, const std::string& url);   // prefix + url (prefix from parseMirrors)
// Download: the package. The mirrors in order, then GitHub direct. Metadata: release data, the changelog, a mod.json and the
// .sha256. GitHub direct first, the mirrors in order only when it failed.
enum class UrlUse { Download, Metadata };
std::vector<std::string> candidateUrls(const std::string& url, const std::vector<std::string>& mirrors, UrlUse use);
// Does an answer (HTTP status, 0 = none at all) send the request on to the next candidate? Download: anything but 200.
// Metadata: no answer or a server error: an answer such as 404 or 304, or a rate limit, is GitHub's own.
bool tryNextCandidate(UrlUse use, int status);
// One metadata request through its candidates (candidateUrls Metadata: GitHub, then each mirror): `get(i)` asks candidate i and
// says what came back. The result is the index whose answer counts: 0 (GitHub's own) when that is final (tryNextCandidate says no) or
// when no mirror gave a 200; else the first mirror that did (a mirror counts only with a 200). A cancelled try ends the walk
// (its index is returned, the caller sees the cancel). Every index up to the result was asked, in order, and none after it.
struct MetaTry {
    int status = 0;                 // HTTP status, 0 = no answer
    bool cancelled = false;
};
size_t metaAnswer(size_t candidates, const std::function<MetaTry(size_t index)>& get);
// Only GitHub's own answer (index 0) may go into the state file (ETag, release): what a mirror served is used for this request and
// never kept, so a mirror cannot plant data that later checks would trust without asking GitHub.
inline bool mayCacheMetaAnswer(size_t index) { return index == 0; }

// --- choosing a version ---------------------------------------------------------------------------------------------------
// The list a row offers: the repo's releases (no prereleases), newest first, one per version; a tag that is not a version is
// left out. Each says what it needs: the package and its .sha256, and for a mod the "minCubays" of its mod.json at that tag.
enum class Why { Ok, NeedsNewerCore, NoPackage };
struct VersionChoice {
    Release release;
    std::string version;
    std::string minCubays;          // a mod: the release's mod.json "minCubays" (empty: none, or not known)
    Asset package, checksum;        // empty names: the release has none (Why::NoPackage)
    Why why = Why::Ok;              // disabled in the list unless Ok
};
// `minCubaysByTag`: what the mod.json of a tag said (tags without an entry: not known, which does not disable). At most `max`.
std::vector<VersionChoice> buildVersionChoices(const std::vector<Release>& releases, bool core, const std::string& modId,
                                               const std::map<std::string, std::string>& minCubaysByTag,
                                               const std::string& coreVersion, size_t max);
// How a version ranks against the installed one; Unknown when either cannot be ranked.
enum class Relation { Unknown, Older, Same, Newer };
Relation relationTo(const std::string& version, const std::string& installed);
// The question before an install of an older version: Cancel first (Enter cancels), then the install; it says that settings
// saved by the newer version may not be understood. `name` is the mod's name or "Cubays". `turnsOffAuto` (a mod): it also says
// that the mod's Auto update switch is turned off, so the next automatic install does not undo the downgrade.
struct Question {
    std::string text, cancel, confirm;
};
Question downgradeQuestion(const std::string& name, const std::string& installed, const std::string& chosen, bool zh,
                           bool turnsOffAuto = false);

// --- sha256 -----------------------------------------------------------------------------------------------------------
// A .sha256 asset: one bare digest, or sha256sum lines "<digest>  <name>" / "<digest> *<name>" (the line naming
// `fileName`, without case; a single line naming another file is refused). Hex either case, BOM, CRLF and blank lines
// allowed. `hex` gets the 64 lowercase hex digits.
bool parseSha256File(std::string_view text, std::string_view fileName, std::string& hex);
std::string sha256Hex(std::string_view bytes);              // lowercase; empty on a CNG failure
bool sha256File(const std::wstring& path, std::string& hex);  // streams the file; false: unreadable

// --- the result of a check, as a short notice ----------------------------------------------------------------------------
struct CheckSummary {
    std::vector<std::string> available;   // "<name> <version>" per item with an update, in order
    int failed = 0;                       // items that could not be checked (an error or the rate limit; not "no release")
    bool reached = false;                 // GitHub answered at least once
    std::string retryAtText;              // the rate limit: the local time GitHub takes requests again ("14:05"); empty = none
    std::string error;                    // the first error, for a check that reached nothing (cut for display)
};
struct NoticeText {
    std::string title;
    std::vector<std::string> lines;       // the first line is the answer; the rest name what has an update
    bool failure = false;                 // the check could not be made (the notice carries the warning icon)
};
// The bottom-right notice after a check: updates found (how many, which), everything up to date, or what failed. At most
// `kNoticeNames` names, then "and N more".
constexpr size_t kNoticeNames = 4;
NoticeText checkNotice(const CheckSummary& s, bool zh);
// How long that notice stays up after the automatic check: 30 s under Notify only, where it is the whole answer; otherwise
// (Install with nothing staged) the notice default of 5 s.
inline unsigned checkNoticeMs(Mode mode) { return mode == Mode::Notify ? 30000u : 5000u; }
// The notice after the core's setup was started: only that, nothing is installed yet (the user may still cancel it at the
// "close Cubase" prompt); the update shows as installed after the restart, from the version check.
NoticeText setupStartedNotice(bool zh);

// --- state file (%APPDATA%\Cubays\update-state.json) --------------------------------------------------------------------
struct RepoCache {
    std::string etag;               // of the last 200 answer to latestReleaseUrl
    Release release;                // that answer, for a 304
};

struct State {
    int64_t lastCheck = 0;          // unix seconds of the last check (automatic or by hand, reached GitHub or not)
    int64_t rateLimitedUntil = 0;   // no request to api.github.com before this
    std::map<std::string, RepoCache> repos;   // by repo, lower case
};

bool parseState(std::string_view text, State& out);   // false: not the format (out is then empty)
std::string writeState(const State& s);
std::string repoKey(const std::string& repo);         // lower case: GitHub repo names do not depend on case

// The automatic check (when the mode is not Off) runs at Cubase start when its frequency says so: every start, or when the last
// check was a day / a week or more ago, never ran, or lies more than an hour in the future (the clock was set back).
bool automaticDue(Frequency f, int64_t lastCheck, int64_t now);
// The notice after the automatic install staged new mod versions: they install when Cubase starts next. `staged` and `others`
// are "<name> <version>"; `others` have an update that was not taken (a newer minor or major with the Fixes only target, or
// the core, which is never installed by itself), `failed` could not be downloaded. Same shape as checkNotice.
struct AutoInstallSummary {
    std::vector<std::string> staged, others;
    int failed = 0;
    bool cancelled = false;           // the user pressed Cancel: what was staged before stays, the rest was dropped
};
NoticeText autoInstallNotice(const AutoInstallSummary& s, bool zh);
// The popup while the automatic install downloads or stages one mod: "Installing update for <name>…", a detail line and how far
// (0..1; -1 = not known). Phase Download: bytes of total (total 0 = unknown); Stage: unpacking, the download is complete.
// `cancelling`: Cancel was pressed, the job is ending.
enum class Phase { Download, Stage };
struct InstallingText {
    std::string title, line, detail;
    float fraction = -1;
};
InstallingText installingText(const std::string& name, Phase phase, uint64_t bytes, uint64_t total, bool cancelling, bool zh);
// The notice at the start after staged versions went in: "<name> <version>" each.
NoticeText autoInstalledNotice(const std::vector<std::string>& installed, bool zh);

} // namespace cucu::update
