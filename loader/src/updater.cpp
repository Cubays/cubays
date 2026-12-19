#include <windows.h>
#include <shellapi.h>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>
#include "changelog_logic.h"
#include "coreprefs.h"
#include "cubase.h"
#include "i18n.h"
#include "log.h"
#include "manager.h"
#include "manager_zip.h"
#include "mods.h"
#include "notice.h"
#include "projectdata_logic.h"
#include "runtime.h"
#include "safestart.h"
#include "update.h"
#include "update_logic.h"
#include "updater.h"

namespace cucu::updater {

namespace {

constexpr ULONGLONG kStartDelayMs = 20000;       // the automatic check waits this long after the start: Cubase is busy until then

struct Entry {
    update::Found found;                         // the last check's answer
    bool have = false;
    update::Found job;                           // what is downloading / installing: the latest release, or a version chosen from the list
    bool working = false;                        // downloading / installing
    std::string installedTo;                     // the mod version installed this session
    bool restart = false;
    bool setupStarted = false;                   // the core: its setup was started (it may still be cancelled)
    bool staged = false;                         // a mod: the automatic install staged `stagedVersion` for the next start
    std::string stagedVersion;
    std::string error;                           // the last attempt's failure
    ListState listState = ListState::None;       // the version choice
    std::vector<update::VersionChoice> choices;
    std::string listError;
};
std::map<std::string, Entry> g_entries;          // by update::Target::key ("core", "mod:<id>")

struct Last {
    bool checked = false, reached = false;
    int available = 0, failed = 0;
    int64_t at = 0, retryAt = 0;
    std::string error;
} g_last;
bool g_checking = false;
int g_ticker = 0;
ULONGLONG g_startedAt = 0;

// The automatic install of mod updates after an automatic check (mode "install"): one job at a time (the download, then the staging
// step on the update worker: update.h AfterFn), each staged for the next start, with a popup that says what is going on and has a
// Cancel button. `queue` holds the entry keys still to do.
struct Auto {
    std::vector<std::string> queue;
    update::AutoInstallSummary summary;
    bool active = false;
    bool cancelling = false;                     // Cancel was pressed: the running job ends, the rest of the queue is dropped
    std::string modId;                           // the mod whose job runs
    bool jobRunning = false;                     // the worker is on this install's job, not yet answered (Cancel must not stop another job)
    std::string shown;                           // what the popup says now (it is touched only when this changes)
    std::shared_ptr<manager::UpdateResult> stage;   // the running job's staging answer: written by the worker, read once it is done
} g_auto;
int g_autoTicker = 0;                            // waits for the worker to be free between two downloads
int g_progTicker = 0;                            // feeds the progress popup while a job runs

bool zh() { return !strcmp(i18n::uiLanguage(), "zh"); }
const char* T(const char* en, const char* zhs) { return zh() ? zhs : en; }
std::string keyOf(const std::string& modId) { return modId.empty() ? "core" : "mod:" + modId; }

std::wstring updatesDir() { return dataDir() + L"\\updates"; }

// "14:05" in the local time zone.
std::string clockText(int64_t unixSeconds)
{
    time_t t = (time_t)unixSeconds;
    tm lt{};
    if (localtime_s(&lt, &t) != 0) return {};
    char b[16];
    snprintf(b, sizeof b, "%02d:%02d", lt.tm_hour, lt.tm_min);
    return b;
}

std::string displayName(const std::string& modId)
{
    if (modId.empty()) return "Cubays";
    if (const ModInfo* m = findMod(modId)) return m->nameFor(i18n::uiLanguage());
    return modId;
}

// One line, at most ~120 characters (an error text that went into a notice).
std::string oneLine(std::string s)
{
    for (char& c : s) if (c == '\r' || c == '\n' || c == '\t') c = ' ';
    if (s.size() > 120) {
        s.resize(117);
        while (!s.empty() && ((unsigned char)s.back() & 0xC0) == 0x80) s.pop_back();   // not inside a UTF-8 character
        if (!s.empty() && (unsigned char)s.back() >= 0xC0) s.pop_back();
        s += "...";
    }
    return s;
}

std::string currentVersion(const std::string& modId)
{
    if (modId.empty()) return coreVersion();
    const ModInfo* m = findMod(modId);
    return m ? m->version : std::string();
}

std::vector<std::string> mirrors() { return update::parseMirrors(coreprefs::downloadMirrors()); }

// The version the row counts as installed: a mod's from this session's install when there was one, else the running one.
std::string installedFor(const std::string& modId)
{
    auto f = g_entries.find(keyOf(modId));
    if (f != g_entries.end() && !f->second.installedTo.empty()) return f->second.installedTo;
    return currentVersion(modId);
}

bool targetFor(const std::string& modId, update::Target& t)
{
    if (modId.empty()) { t = { "core", "", update::kCoreRepo, coreVersion(), true }; return true; }
    const ModInfo* m = findMod(modId);
    if (!m || m->builtin || m->repo.empty() || m->uninstallPending) return false;
    t = { "mod:" + m->id, m->id, m->repo, m->version, false };
    return true;
}

// Mod updates the automatic install staged: "<id> <version>" per line until the next start says so (announceStaged).
std::wstring autoStagedPath() { return dataDir() + L"\\auto-staged.txt"; }

void recordAutoStaged(const std::string& id, const std::string& version)
{
    std::string text;
    pdata::readFile(autoStagedPath(), text);
    if (!pdata::writeAtomic(autoStagedPath(), text + id + " " + version + "\n"))
        CU_LOGW("update: could not write %s", narrow(autoStagedPath()).c_str());
}

std::vector<update::Target> buildTargets()
{
    std::vector<update::Target> t;
    t.push_back({ "core", "", update::kCoreRepo, coreVersion(), true });
    for (auto& m : mods()) {
        if (m.builtin || m.repo.empty() || m.uninstallPending) continue;     // an uninstalled mod is offered no update
        t.push_back({ "mod:" + m.id, m.id, m.repo, m.version, false });
    }
    return t;
}

void refreshPage() { manager::refresh(); }

bool startAutoInstall(const update::Outcome& o);

void onChecked(const update::Outcome& o, bool automatic)
{
    g_checking = false;
    if (o.cancelled && !o.reached) return;                           // shutdown cut it short
    update::CheckSummary s;
    std::string firstError;
    for (const update::Found& f : o.items) {
        Entry& e = g_entries[f.target.key];
        if (!e.working) { e.found = f; e.have = true; e.error.clear(); e.setupStarted = false; }   // a new answer: a cancelled setup is offered again
        if (f.status == update::Status::Available) s.available.push_back(displayName(f.target.modId) + " " + f.release.version);
        if (firstError.empty() && f.status == update::Status::Failed) firstError = f.error;
    }
    s.failed = o.failed;
    s.reached = o.reached;
    s.error = oneLine(firstError);
    if (o.retryAt > 0) s.retryAtText = clockText(o.retryAt);
    g_last.checked = true;
    g_last.reached = o.reached;
    g_last.available = o.available;
    g_last.failed = o.failed;
    g_last.at = (int64_t)time(nullptr);
    g_last.retryAt = o.reached ? 0 : o.retryAt;
    g_last.error = s.error;
    CU_LOGI("update: %s check done - %d update(s), %d failed, GitHub %s", automatic ? "automatic" : "manual", o.available, o.failed,
            o.reached ? "reached" : "not reached");
    // The notice for the automatic check; the page answers the button. With the install mode the mods the target allows are
    // downloaded first and the notice says what was staged (startAutoInstall).
    if (automatic && !(coreprefs::updateMode() == update::Mode::Install && startAutoInstall(o))) {
        update::NoticeText n = update::checkNotice(s, zh());
        notice::flash(n.title, n.lines, n.failure, update::checkNoticeMs(coreprefs::updateMode()));
    }
    refreshPage();
}

bool runCheck(bool automatic)
{
    if (g_checking || update::busy()) {
        CU_LOGI("update: %s check not started - a check or an install is running", automatic ? "automatic" : "manual");
        if (!automatic)
            notice::flash(T("Cubays updates", "Cubays 更新"),
                          { T("An update check or install is already running.", "已有更新检查或安装正在进行。") }, false);
        return false;
    }
    std::vector<update::Target> targets = buildTargets();
    CU_LOGI("update: %s check of %d item(s)", automatic ? "automatic" : "manual", (int)targets.size());
    g_checking = true;
    bool ok = update::checkAsync(std::move(targets), zh(), mirrors(), [automatic](const update::Outcome& o) {
        postToUi([o, automatic] { onChecked(o, automatic); });        // the worker thread ends here: the UI thread goes on
    });
    if (!ok) g_checking = false;
    refreshPage();
    return ok;
}

// Mod updates the automatic install staged in an earlier session and the start moved in (before any mod loaded): said once.
void announceStaged()
{
    std::string text;
    if (!pdata::readFile(autoStagedPath(), text)) return;
    DeleteFileW(autoStagedPath().c_str());
    std::vector<std::string> done;
    for (size_t pos = 0; pos < text.size();) {
        size_t e = text.find('\n', pos);
        if (e == std::string::npos) e = text.size();
        std::string line = text.substr(pos, e - pos);
        pos = e + 1;
        size_t sp = line.find(' ');
        if (sp == std::string::npos) continue;
        const std::string id = line.substr(0, sp), version = line.substr(sp + 1);
        const ModInfo* m = findMod(id);
        if (m && m->version == version) done.push_back(displayName(id) + " " + version);    // it went in, and is still this version
    }
    CU_LOGI("update: %d automatic install(s) went in at this start", (int)done.size());
    if (done.empty()) return;
    update::NoticeText n = update::autoInstalledNotice(done, zh());
    notice::flash(n.title, n.lines, n.failure, 8000);
}

void tick()
{
    if (GetTickCount64() - g_startedAt < kStartDelayMs) return;
    removeTicker(g_ticker);                                            // once per session
    g_ticker = 0;
    announceStaged();
    if (safestart::safeMode() != safestart::Safe::No) { CU_LOGI("update: automatic check skipped (safe mode)"); return; }
    if (coreprefs::updateMode() == update::Mode::Off) { CU_LOGI("update: automatic check is turned off"); return; }
    const update::Frequency f = coreprefs::updateFrequency();
    if (!update::automaticDue(f)) { CU_LOGI("update: automatic check not due (%s)", update::frequencyName(f)); return; }
    runCheck(true);
}

void alertFailure(const std::string& modId, const std::string& error)
{
    std::string name = displayName(modId);
    std::string text = zh() ? "无法更新“" + name + "”：" + error : "Could not update \"" + name + "\": " + error;
    int a = cb::alertChoose(widen(text).c_str(), widen(T("OK", "确定")).c_str(), widen(T("Open Log", "打开日志")).c_str());
    if (a == 2) {
        logFlush();
        ShellExecuteW(nullptr, L"open", logPath().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else if (a == -1) {
        notice::flash(T("Cubays updates", "Cubays 更新"), { oneLine(text) }, true);   // Cubase's own box is not available on this build
    }
}

void failInstall(Entry& e, const std::string& modId, const std::string& error)
{
    e.working = false;
    e.error = error;
    CU_LOGW("update: %s: install failed: %s", keyOf(modId).c_str(), error.c_str());
    refreshPage();
    alertFailure(modId, error);
}

// The core's package is its setup: started as administrator (setup asks for it anyway). It needs Cubase closed to replace the
// stub when that changed, and says so itself; the installed core is then picked up by the restart notice (notice.cpp checkCore).
void finishCore(Entry& e, const std::wstring& setupExe)
{
    SHELLEXECUTEINFOW sei{ sizeof sei };
    sei.lpVerb = L"runas";
    sei.lpFile = setupExe.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) {
        DWORD err = GetLastError();
        if (err == ERROR_CANCELLED) {
            e.working = false;
            e.error = T("The administrator prompt was declined, so setup did not start.", "管理员权限提示被拒绝，安装程序没有启动。");
            CU_LOGI("update: core: the administrator prompt was declined");
            refreshPage();
            return;
        }
        failInstall(e, "", "could not start the setup (error " + std::to_string(err) + ")");
        return;
    }
    // Started, not done: the user may cancel at "close Cubase". Nothing says "updated" here; the new version is the running
    // one after the restart, and the version check then finds nothing newer.
    e.working = false;
    e.setupStarted = true;
    e.error.clear();
    CU_LOGI("update: core %s: setup started", e.job.release.version.c_str());
    update::NoticeText n = update::setupStartedNotice(zh());
    notice::flash(n.title, n.lines, n.failure, 8000);
    refreshPage();
}

void onDownloaded(const std::string& key, const std::string& modId, const std::wstring& dest, bool ok, const std::string& error)
{
    Entry& e = g_entries[key];
    if (!ok) { failInstall(e, modId, error); return; }
    if (modId.empty()) { finishCore(e, dest); return; }
    manager::UpdateResult r = manager::installUpdateZip(dest, modId);
    DeleteFileW(dest.c_str());
    if (!r.error.empty()) { failInstall(e, modId, r.error); return; }
    e.working = false;
    e.installedTo = r.version.empty() ? e.job.release.version : r.version;
    e.restart = r.restart;
    e.error.clear();
    e.staged = false;                       // the install reused mods\.staging\<id>: an earlier automatic staging is gone
    e.stagedVersion.clear();
    CU_LOGI("update: %s: installed %s (was %s)%s%s", key.c_str(), e.installedTo.c_str(), r.previousVersion.c_str(),
            r.restart ? ", restart needed" : "", r.keptDisabled ? ", stays disabled" : "");
    std::string name = (zh() && !r.nameZh.empty()) ? r.nameZh : r.name.empty() ? displayName(modId) : r.name;
    std::vector<std::string> lines;
    const bool older = update::relationTo(e.installedTo, r.previousVersion) == update::Relation::Older;   // a version chosen from the list
    if (older) lines.push_back(zh() ? name + " 已改为 " + e.installedTo + " 版" : name + " was changed to " + e.installedTo);
    else lines.push_back(zh() ? name + " 已更新到 " + e.installedTo : name + " was updated to " + e.installedTo);
    if (older && !modId.empty()) {          // a downgrade is a choice the next automatic install must not undo
        coreprefs::setModAutoUpdate(modId, false);
        lines.push_back(T("Auto update for it is turned off.", "已关闭它的自动更新。"));
    }
    if (r.keptDisabled) lines.push_back(T("It stays switched off.", "它保持关闭。"));
    else if (r.restart) lines.push_back(T("Restart Cubase to load it.", "重启 Cubase 后加载。"));
    notice::flash(T("Cubays updates", "Cubays 更新"), lines, false);
    refreshPage();
}

// Starts the download of `f` on the worker: the latest release (the Install button) or a version chosen from the list. The answer
// comes back to the UI thread, which installs it (onDownloaded).
bool beginDownload(const std::string& key, const std::string& modId, const update::Found& f)
{
    Entry& e = g_entries[key];
    CreateDirectoryW(dataDir().c_str(), nullptr);
    CreateDirectoryW(updatesDir().c_str(), nullptr);
    const std::wstring dest = updatesDir() + L"\\" + widen(f.package.name);
    e.job = f;
    e.working = true;
    e.error.clear();
    e.staged = false;                       // the install reuses mods\.staging\<id>: an earlier automatic staging is gone
    e.stagedVersion.clear();
    CU_LOGI("update: %s: downloading %s", key.c_str(), f.package.name.c_str());
    bool started = update::downloadAsync(f, dest, mirrors(), [key, modId, dest](bool ok, const std::string& error) {
        postToUi([key, modId, dest, ok, error] { onDownloaded(key, modId, dest, ok, error); });
    });
    if (!started) {
        e.working = false;
        CU_LOGW("update: %s: the worker is busy", key.c_str());
    }
    return started;
}

void autoNext();

void autoPoll()
{
    if (update::busy()) return;
    removeTicker(g_autoTicker);
    g_autoTicker = 0;
    autoNext();
}

// The popup of the automatic install: "Installing update for <mod>…", how far, Cancel. Touched only when its text changes.
void cancelAutoInstall();

void updateProgress(bool force)
{
    if (!g_auto.active || g_auto.modId.empty()) return;
    const update::JobProgress p = update::jobProgress();
    const update::InstallingText t = update::installingText(displayName(g_auto.modId), p.phase == update::JobPhase::Stage ? update::Phase::Stage : update::Phase::Download,
                                                            p.bytes, p.total, g_auto.cancelling, zh());
    const std::string sig = t.line + "\n" + t.detail;
    if (!force && sig == g_auto.shown) return;
    g_auto.shown = sig;
    if (notice::progressActive()) notice::progressUpdate(t.line, t.detail, t.fraction);
    else notice::progressStart(t.title, t.line, t.detail, t.fraction, [] { cancelAutoInstall(); });
}

void progressTick() { updateProgress(false); }

// Cancel on the popup: the running job stops (the download at its next read, the staging before its next file; nothing of the
// installed mod was touched) and the rest of the queue is dropped.
void cancelAutoInstall()
{
    if (!g_auto.active || g_auto.cancelling) return;
    g_auto.cancelling = true;
    g_auto.summary.cancelled = true;
    g_auto.queue.clear();
    if (g_auto.jobRunning) update::cancelJob();           // between two jobs the worker may be on a download of the user's own
    CU_LOGI("update: automatic install cancelled by the user");
    updateProgress(true);
}

void autoFinish()
{
    if (g_progTicker) { removeTicker(g_progTicker); g_progTicker = 0; }
    notice::progressEnd();
    update::NoticeText n = update::autoInstallNotice(g_auto.summary, zh());
    g_auto = {};
    CU_LOGI("update: automatic install done");
    notice::flash(n.title, n.lines, n.failure, 8000);
    refreshPage();
}

// Starts one job of the automatic install: the download and, on the worker right after it, the staging into mods\.staging\<id>
// (the installed mod is not touched). The answer comes back to the UI thread (onAutoDone).
void onAutoDone(const std::string& key, const std::string& modId, const std::wstring& dest, bool ok, const std::string& error,
                const std::shared_ptr<manager::UpdateResult>& stage);

bool beginAutoJob(const std::string& key, const std::string& modId, const update::Found& f)
{
    Entry& e = g_entries[key];
    CreateDirectoryW(dataDir().c_str(), nullptr);
    CreateDirectoryW(updatesDir().c_str(), nullptr);
    const std::wstring dest = updatesDir() + L"\\" + widen(f.package.name);
    auto stage = std::make_shared<manager::UpdateResult>();
    update::AfterFn after = [stage, modId](const std::wstring& zip, const std::atomic<bool>& cancel) -> std::string {
        *stage = manager::stageUpdateZip(zip, modId, &cancel);
        return stage->cancelled ? std::string(update::kCancelledError) : stage->error;
    };
    e.job = f;
    e.working = true;
    e.error.clear();
    CU_LOGI("update: %s: downloading %s (automatic install)", key.c_str(), f.package.name.c_str());
    const bool started = update::downloadAsync(f, dest, mirrors(), [key, modId, dest, stage](bool ok, const std::string& error) {
        postToUi([key, modId, dest, ok, error, stage] { onAutoDone(key, modId, dest, ok, error, stage); });
    }, std::move(after));
    if (!started) {
        e.working = false;
        CU_LOGW("update: %s: the worker is busy", key.c_str());
        return false;
    }
    g_auto.modId = modId;
    g_auto.stage = stage;
    g_auto.jobRunning = true;
    updateProgress(true);
    if (!g_progTicker) g_progTicker = addTicker(&progressTick, "update progress");
    return true;
}

// The next job of the automatic install, once the worker is free (it may still be ending the job whose answer started this one).
void autoNext()
{
    if (!g_auto.active) return;
    while (!g_auto.queue.empty() && !g_auto.cancelling) {
        if (update::busy() || manager::busy()) {
            if (!g_autoTicker) g_autoTicker = addTicker(&autoPoll, "update auto install");
            return;
        }
        const std::string key = g_auto.queue.front();
        g_auto.queue.erase(g_auto.queue.begin());
        const std::string modId = key.substr(4);
        update::Target t;
        if (!targetFor(modId, t)) {                       // uninstalled (or gone) since the check: not brought back
            CU_LOGI("update: %s: not installed any more - skipped", key.c_str());
            continue;
        }
        if (beginAutoJob(key, modId, g_entries[key].found)) { refreshPage(); return; }
        ++g_auto.summary.failed;
    }
    autoFinish();
}

void onAutoDone(const std::string& key, const std::string& modId, const std::wstring& dest, bool ok, const std::string& error,
                const std::shared_ptr<manager::UpdateResult>& stage)
{
    Entry& e = g_entries[key];
    e.working = false;
    g_auto.jobRunning = false;
    DeleteFileW(dest.c_str());
    update::Target t;
    const bool stillThere = targetFor(modId, t);
    if (ok && !stillThere) {
        // Uninstalled while it downloaded or staged (the uninstall waits for a staging step, but not for a download): the staged
        // copy must not bring the mod back at the next start.
        if (!manager::dropStaged(modId)) CU_LOGW("update: %s: its staged copy could not be deleted", key.c_str());
        CU_LOGI("update: %s: not installed any more - the staged update was dropped", key.c_str());
    } else if (ok) {
        e.staged = true;
        e.stagedVersion = stage->version.empty() ? e.job.release.version : stage->version;
        e.error.clear();
        recordAutoStaged(modId, e.stagedVersion);
        const std::string name = (zh() && !stage->nameZh.empty()) ? stage->nameZh : stage->name.empty() ? displayName(modId) : stage->name;
        g_auto.summary.staged.push_back(name + " " + e.stagedVersion);
        CU_LOGI("update: %s: %s staged for the next start", key.c_str(), e.stagedVersion.c_str());
    } else if (error == update::kCancelledError) {
        CU_LOGI("update: %s: cancelled - the installed version is untouched", key.c_str());
    } else if (stillThere) {
        e.error = error;
        ++g_auto.summary.failed;
        CU_LOGW("update: %s: automatic install failed: %s", key.c_str(), error.c_str());
    }
    refreshPage();
    autoNext();
}

// The automatic install after an automatic check in the install mode: the mod updates the target allows are downloaded one after
// the other and staged for the next start (never swapped in now); the core, and what the target holds back (a new minor or major
// with "fixes only"), is only named in the notice. False: nothing to download, so the plain notice of the check shows.
bool startAutoInstall(const update::Outcome& o)
{
    if (g_auto.active) return false;
    const update::AutoTarget target = coreprefs::updateTarget();
    g_auto = {};
    for (const update::Found& f : o.items) {
        if (f.status != update::Status::Available) continue;
        Entry& e = g_entries[f.target.key];
        if (e.staged && manager::compareModVersions(f.release.version, e.stagedVersion) != manager::VersionOrder::Newer) continue;   // already staged
        const bool take = update::autoInstallTakes(update::Mode::Install, target, f.target.core,
                                                   f.target.core || coreprefs::modAutoUpdate(f.target.modId), f.package, f.checksum,
                                                   f.target.installedVersion, f.release.version);
        if (take) g_auto.queue.push_back(f.target.key);
        else g_auto.summary.others.push_back(displayName(f.target.modId) + " " + f.release.version);
    }
    if (g_auto.queue.empty()) { g_auto = {}; return false; }
    CU_LOGI("update: automatic install of %d mod update(s) (%s)", (int)g_auto.queue.size(), update::targetName(target));
    g_auto.active = true;
    autoNext();
    return true;
}

void onVersions(const std::string& key, const update::Versions& v)
{
    Entry& e = g_entries[key];
    if (v.cancelled && !v.reached) { e.listState = ListState::None; return; }
    if (v.error.empty()) {
        e.listState = ListState::Ready;
        e.choices = v.choices;
        e.listError.clear();
    } else {
        e.listState = ListState::Failed;
        e.choices.clear();
        if (v.retryAt > 0)
            e.listError = zh() ? "已达到 GitHub 的请求上限，请在 " + clockText(v.retryAt) + " 之后再试。"
                               : "GitHub's request limit is reached. Try again after " + clockText(v.retryAt) + ".";
        else if (!v.reached)
            e.listError = (zh() ? "无法连接 GitHub：" : "Could not reach GitHub: ") + oneLine(v.error);
        else
            e.listError = oneLine(v.error);
    }
    refreshPage();
}

std::string readChangelogFile(const std::wstring& dir)
{
    std::string text;
    if (zh() && pdata::readFile(dir + L"\\CHANGELOG.zh-CN.md", text)) return text;
    if (pdata::readFile(dir + L"\\CHANGELOG.md", text)) return text;
    return {};
}

} // namespace

void start()
{
    // Downloads of an earlier session (a setup that was started, a download that was cut off) are not needed any more.
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((updatesDir() + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileW((updatesDir() + L"\\" + fd.cFileName).c_str());
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    g_startedAt = GetTickCount64();
    if (!g_ticker) g_ticker = addTicker(&tick, "update check");
}

void stop()
{
    if (g_ticker) { removeTicker(g_ticker); g_ticker = 0; }
    if (g_autoTicker) { removeTicker(g_autoTicker); g_autoTicker = 0; }
    if (g_progTicker) { removeTicker(g_progTicker); g_progTicker = 0; }
    g_auto = {};
    update::shutdown();
}

Item itemFor(const std::string& modId)
{
    Item it;
    auto f = g_entries.find(keyOf(modId));
    if (f == g_entries.end()) return it;
    const Entry& e = f->second;
    if (!modId.empty()) {
        const ModInfo* m = findMod(modId);
        if (!m || m->builtin || m->uninstallPending) return it;
    }
    const std::string latest = e.found.release.version;
    using manager::VersionOrder;
    if (e.working) {
        it.state = State::Working;
        it.version = e.job.release.version;
        return it;
    }
    if (e.setupStarted) {
        it.state = State::SetupStarted;
        it.version = e.job.release.version;
        return it;
    }
    if (e.staged && manager::compareModVersions(latest, e.stagedVersion) != VersionOrder::Newer) {
        it.state = State::Staged;
        it.version = e.stagedVersion;
        return it;
    }
    if (!e.installedTo.empty() && manager::compareModVersions(latest, e.installedTo) != VersionOrder::Newer) {
        it.state = State::Installed;
        it.version = e.installedTo;
        it.restart = e.restart;
        return it;
    }
    if (!e.have) return it;
    if (e.found.status == update::Status::Available && manager::compareModVersions(latest, currentVersion(modId)) == VersionOrder::Newer) {
        it.state = State::Available;
        it.version = latest;
        it.canInstall = !e.found.package.name.empty() && !e.found.checksum.name.empty() && update::isSafeAssetName(e.found.package.name);
        if (!e.error.empty()) it.error = e.error;
        else if (e.found.package.name.empty()) it.error = "the release has no package to install";
        else if (e.found.checksum.name.empty()) it.error = "the release has no " + e.found.package.name + ".sha256 file to check it against";
        return it;
    }
    if (e.found.status == update::Status::Available || e.found.status == update::Status::UpToDate) {
        it.state = State::UpToDate;
        it.version = latest;
    }
    return it;
}

Status status()
{
    Status s;
    s.checking = g_checking;
    for (auto& [k, e] : g_entries) s.working |= e.working;
    s.checked = g_last.checked;
    s.reached = g_last.reached;
    s.available = 0;
    // the count follows the items now (an update installed since the check no longer counts)
    for (auto& [k, e] : g_entries)
        if (itemFor(k == "core" ? std::string() : k.substr(4)).state == State::Available) ++s.available;
    s.failed = g_last.failed;
    s.checkedAt = g_last.at;
    s.retryAt = g_last.retryAt;
    s.error = g_last.error;
    return s;
}

void checkNow() { runCheck(false); }

void installUpdate(const std::string& modId)
{
    const std::string key = keyOf(modId);
    Item it = itemFor(modId);
    if (it.state != State::Available || !it.canInstall) {
        CU_LOGW("update: %s: nothing to install now", key.c_str());
        return;
    }
    if (g_checking || update::busy() || manager::busy()) {
        CU_LOGI("update: %s: not started - a check, an install or an uninstall is running", key.c_str());
        notice::flash(T("Cubays updates", "Cubays 更新"),
                      { T("Another update task is running. Try again in a moment.", "另一个更新任务正在进行，请稍后再试。") }, false);
        return;
    }
    beginDownload(key, modId, g_entries[key].found);
    refreshPage();
}

// --- the version choice -------------------------------------------------------------------------------------------------

VersionList versionsFor(const std::string& modId)
{
    VersionList v;
    update::Target t;
    if (!targetFor(modId, t)) { v.state = ListState::Unavailable; return v; }
    auto f = g_entries.find(t.key);
    if (f == g_entries.end()) return v;
    const Entry& e = f->second;
    v.state = e.listState;
    v.error = e.listError;
    if (e.listState != ListState::Ready) return v;
    const std::string installed = installedFor(modId);
    for (const update::VersionChoice& c : e.choices) {
        VersionRow r;
        r.version = c.version;
        const update::Relation rel = update::relationTo(c.version, installed);
        r.relation = rel == update::Relation::Older ? -1 : rel == update::Relation::Same ? 0 : 1;
        r.why = c.why;
        r.minCubays = c.minCubays;
        v.rows.push_back(std::move(r));
    }
    return v;
}

void loadVersions(const std::string& modId)
{
    update::Target t;
    if (!targetFor(modId, t)) return;
    Entry& e = g_entries[t.key];
    if (e.listState == ListState::Loading) return;
    if (g_checking || update::busy() || manager::busy()) {
        notice::flash(T("Cubays updates", "Cubays 更新"),
                      { T("Another update task is running. Try again in a moment.", "另一个更新任务正在进行，请稍后再试。") }, false);
        return;
    }
    e.listState = ListState::Loading;
    e.listError.clear();
    e.choices.clear();
    const std::string key = t.key;
    CU_LOGI("update: %s: listing versions of %s", key.c_str(), t.repo.c_str());
    if (!update::versionsAsync(t, coreVersion(), mirrors(), [key](const update::Versions& v) {
            postToUi([key, v] { onVersions(key, v); });
        })) {
        e.listState = ListState::None;
        CU_LOGW("update: %s: the worker is busy", key.c_str());
    }
    refreshPage();
}

void hideVersions(const std::string& modId)
{
    auto f = g_entries.find(keyOf(modId));
    if (f == g_entries.end() || f->second.listState == ListState::Loading) return;
    f->second.listState = ListState::None;
    f->second.choices.clear();
    f->second.listError.clear();
    refreshPage();
}

void installVersion(const std::string& modId, const std::string& version)
{
    update::Target t;
    if (!targetFor(modId, t)) return;
    auto f = g_entries.find(t.key);
    if (f == g_entries.end() || f->second.listState != ListState::Ready) return;
    const update::VersionChoice* found = nullptr;
    for (const update::VersionChoice& c : f->second.choices) if (c.version == version) found = &c;
    if (!found || found->why != update::Why::Ok) {
        CU_LOGW("update: %s: version %s cannot be installed", t.key.c_str(), version.c_str());
        return;
    }
    const update::VersionChoice chosen = *found;      // a copy: the list may change while a box is open
    auto busyNow = [&] { return f->second.working || g_checking || update::busy() || manager::busy(); };
    auto tryAgain = [] {
        notice::flash(T("Cubays updates", "Cubays 更新"),
                      { T("Another update task is running. Try again in a moment.", "另一个更新任务正在进行，请稍后再试。") }, false);
    };
    if (busyNow()) { tryAgain(); return; }
    const std::string installed = installedFor(modId);
    const update::Relation rel = update::relationTo(version, installed);
    if (rel == update::Relation::Same) {
        CU_LOGI("update: %s: %s is installed already", t.key.c_str(), version.c_str());
        return;
    }
    if (rel == update::Relation::Older) {
        update::Question q = update::downgradeQuestion(displayName(modId), installed, version, zh(), !modId.empty());
        int a = cb::alertChoose(widen(q.text).c_str(), widen(q.cancel).c_str(), widen(q.confirm).c_str());
        CU_LOGI("update: %s: downgrade %s -> %s: %s", t.key.c_str(), installed.c_str(), version.c_str(),
                a == 2 ? "confirmed" : a == 1 ? "cancelled (Cancel)" : a == 0 ? "cancelled (box closed)" : "no question box on this build, nothing done");
        if (a == -1)
            notice::flash(T("Cubays updates", "Cubays 更新"),
                          { T("An older version needs your confirmation, and Cubase's question box is not available here. Nothing was installed.",
                              "安装旧版本需要你确认，而这里无法显示 Cubase 的询问框，所以没有安装。") }, true);
        if (a != 2) return;
        if (busyNow()) { tryAgain(); return; }          // the box is modal: a check may have started meanwhile
    }
    update::Found job;
    job.target = t;
    job.status = update::Status::Available;
    job.release = chosen.release;
    job.package = chosen.package;
    job.checksum = chosen.checksum;
    beginDownload(t.key, modId, job);
    refreshPage();
}

std::string changelogFor(const std::string& modId)
{
    std::wstring dir;
    std::string installed;
    if (modId.empty()) {
        dir = dataDir() + L"\\runtime";
        installed = coreVersion();
    } else {
        const ModInfo* m = findMod(modId);
        if (!m || m->builtin) return {};
        dir = m->dir;
        installed = m->version;
    }
    Item it = itemFor(modId);
    std::string notes, latest;
    if (it.state == State::Installed) {
        installed = it.version;                       // the files on disk are the new version's: its history is installed history
    } else if (it.state == State::Available || it.state == State::Working || it.state == State::SetupStarted || it.state == State::Staged) {
        auto f = g_entries.find(keyOf(modId));
        if (f != g_entries.end()) {
            const Entry& e = f->second;
            // the notes are the latest release's; a version chosen from the list has none of its own
            if (e.job.release.tag.empty() || e.job.release.tag == e.found.release.tag) notes = e.found.notes;
        }
        latest = it.version;
    }
    return changelog::viewText(readChangelogFile(dir), installed, notes, latest);
}

} // namespace cucu::updater
