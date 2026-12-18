#include <windows.h>
#include <algorithm>
#include <atomic>
#include <ctime>
#include <memory>
#include <mutex>
#include "update.h"
#include "http.h"
#include "json.h"
#include "log.h"
#include "manager_zip.h"
#include "projectdata_logic.h"

namespace cucu::update {

namespace {

std::atomic<bool> g_busy{ false };
std::atomic<bool> g_cancel{ false };   // set by shutdown(); stays set
std::atomic<bool> g_jobCancel{ false };   // cancelJob() (and shutdown): the running download job stops; cleared when the next one starts
std::atomic<int> g_phase{ 0 };         // JobPhase of the running download job
std::atomic<uint64_t> g_bytes{ 0 }, g_total{ 0 };   // its package download: received, expected
std::mutex g_threadLock;
HANDLE g_thread = nullptr;
std::mutex g_stateLock;                // load-modify-save of the state file

int64_t now() { return (int64_t)time(nullptr); }

std::wstring statePath() { return dataDir() + L"\\update-state.json"; }

State loadState()
{
    State s;
    std::string text;
    if (pdata::readFile(statePath(), text) && !parseState(text, s)) CU_LOGW("update: %s is not readable - starting over",
                                                                           narrow(statePath()).c_str());
    return s;
}

void saveState(const State& s)
{
    if (!pdata::writeAtomic(statePath(), writeState(s))) CU_LOGW("update: could not write %s", narrow(statePath()).c_str());
}

// --- worker -------------------------------------------------------------------------------------------------------------

struct Job {
    std::function<void()> run;
    HMODULE pin = nullptr;              // a reference on this DLL, given back by FreeLibraryAndExitThread
};

DWORD WINAPI workerMain(void* p)
{
    Job* job = static_cast<Job*>(p);
    HMODULE pin = job->pin;
    try {
        job->run();
    } catch (const std::exception& e) {
        CU_LOGE("update: worker stopped: %s", e.what());
    } catch (...) {
        CU_LOGE("update: worker stopped by an exception");
    }
    delete job;
    g_busy = false;
    FreeLibraryAndExitThread(pin, 0);
}

// `prepare` runs on the calling thread once the worker is ours and before it starts: state the job's first step reads (a cancel
// that arrives after this call is never lost).
bool startWorker(std::function<void()> fn, const std::function<void()>& prepare = {})
{
    if (g_cancel) return false;
    bool idle = false;
    if (!g_busy.compare_exchange_strong(idle, true)) return false;
    HMODULE pin = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&workerMain), &pin)) {
        g_busy = false;
        CU_LOGW("update: could not pin the core module (%lu)", GetLastError());
        return false;
    }
    Job* job = new Job{ std::move(fn), pin };
    if (prepare) prepare();
    HANDLE t = CreateThread(nullptr, 0, &workerMain, job, 0, nullptr);
    if (!t) {
        g_phase = (int)JobPhase::None;
        CU_LOGW("update: CreateThread failed %lu", GetLastError());
        delete job;
        FreeLibrary(pin);
        g_busy = false;
        return false;
    }
    std::lock_guard<std::mutex> g(g_threadLock);
    if (g_thread) CloseHandle(g_thread);
    g_thread = t;
    return true;
}

// --- requests -----------------------------------------------------------------------------------------------------------

http::Request apiRequest(const std::string& url)
{
    http::Request r;
    r.url = url;
    r.headers = { { "Accept", "application/vnd.github+json" }, { "X-GitHub-Api-Version", "2022-11-28" } };
    r.readHeaders = { "etag", "x-ratelimit-remaining", "x-ratelimit-reset", "retry-after" };
    r.maxBytes = 2ULL * 1024 * 1024;
    r.cancel = &g_cancel;
    return r;
}

// A GET with the mirrors (update_logic.h metaAnswer): GitHub direct first; only when that gives no answer or a server error, the
// mirrors in order, and a mirror's answer counts only when it is a 200 (a 404 from a mirror that does not know the path says
// nothing about the release). Without such an answer: GitHub's own. `answered` (optional) gets the index of the candidate whose
// answer this is: 0 = GitHub's own; anything else came from a mirror and must not be kept (mayCacheMetaAnswer).
http::Response getMeta(http::Request r, const std::vector<std::string>& mirrors, size_t* answered = nullptr)
{
    const std::vector<std::string> urls = candidateUrls(r.url, mirrors, UrlUse::Metadata);
    std::vector<http::Response> got(urls.size());
    auto what = [](const http::Response& x) { return x.status ? "HTTP " + std::to_string(x.status) : x.error; };
    const size_t at = metaAnswer(urls.size(), [&](size_t i) {
        r.url = urls[i];
        got[i] = http::get(r);
        if (i > 0) CU_LOGI("update: GitHub did not answer (%s) - mirror %d: %s", what(got[0]).c_str(), (int)i, what(got[i]).c_str());
        return MetaTry{ got[i].status, got[i].cancelled || g_cancel || (r.cancel && *r.cancel) };
    });
    if (answered) *answered = at;
    return std::move(got[at]);
}

// The changelog slice of one language at the release's tag; empty when the repo has no such file or it is unreachable
// (the notes then fall back to the other language or the release body).
std::string fetchSlice(const Found& f, bool zh, const std::vector<std::string>& mirrors)
{
    http::Request r;
    r.url = changelogUrl(f.target.repo, f.release.tag, zh);
    r.maxBytes = 1024 * 1024;
    r.cancel = &g_cancel;
    http::Response rs = getMeta(r, mirrors);
    if (rs.status != 200) {
        CU_LOGD("update: %s: %s", r.url.c_str(), rs.status ? std::to_string(rs.status).c_str() : rs.error.c_str());
        return {};
    }
    return sliceChangelog(rs.body, f.target.installedVersion, f.release.version);
}

Found checkOne(const Target& t, bool zh, State& st, Outcome& out, const std::vector<std::string>& mirrors)
{
    Found f;
    f.target = t;
    if (!validRepo(t.repo)) {
        f.error = "invalid repo \"" + t.repo + "\"";
        return f;
    }
    if (st.rateLimitedUntil > now()) {
        f.status = Status::RateLimited;
        out.retryAt = st.rateLimitedUntil;
        return f;
    }
    std::string key = repoKey(t.repo);
    auto cached = st.repos.find(key);
    http::Request rq = apiRequest(latestReleaseUrl(t.repo));
    if (cached != st.repos.end() && !cached->second.etag.empty()) rq.headers.push_back({ "If-None-Match", cached->second.etag });
    size_t answeredBy = 0;
    http::Response rs = getMeta(rq, mirrors, &answeredBy);
    if (!rs.status) {
        out.cancelled = out.cancelled || rs.cancelled;
        f.error = rs.error;
        return f;
    }
    out.reached = true;
    if (rs.status == 304 && cached != st.repos.end()) {
        f.release = cached->second.release;
    } else if (rs.status == 200) {
        json::Value v;
        std::string err;
        if (!json::parse(rs.body, v, err) || !parseRelease(v, f.release, t.repo)) {
            f.error = "GitHub's answer is not a release (" + (err.empty() ? std::string("no tag") : err) + ")";
            return f;
        }
        if (mayCacheMetaAnswer(answeredBy)) {
            auto e = rs.headers.find("etag");
            st.repos[key] = RepoCache{ e == rs.headers.end() ? std::string() : e->second, f.release };
        } else {
            CU_LOGI("update: %s: the release came from mirror %d - used for this check, not kept", t.key.c_str(), (int)answeredBy);
        }
    } else if (rs.status == 404) {
        st.repos.erase(key);
        f.status = Status::NoRelease;
        return f;
    } else if (int64_t until = rateLimitUntil(rs.status, rs.headers["x-ratelimit-remaining"], rs.headers["x-ratelimit-reset"],
                                              rs.headers["retry-after"], now())) {
        st.rateLimitedUntil = until;
        out.retryAt = until;
        f.status = Status::RateLimited;
        return f;
    } else {
        f.error = "GitHub answered HTTP " + std::to_string(rs.status);
        return f;
    }

    switch (manager::compareModVersions(f.release.version, t.installedVersion)) {
    case manager::VersionOrder::Newer: break;
    case manager::VersionOrder::Same:
    case manager::VersionOrder::Older: f.status = Status::UpToDate; return f;
    default: f.error = "release tag \"" + f.release.tag + "\" is not a version"; return f;
    }
    f.status = Status::Available;
    const Asset* pkg = t.core ? pickCoreInstaller(f.release) : pickModZip(f.release, t.modId);
    if (pkg) {
        f.package = *pkg;
        if (const Asset* sum = pickChecksum(f.release, *pkg)) f.checksum = *sum;
    }
    std::string zhSlice = zh ? fetchSlice(f, true, mirrors) : std::string();
    std::string enSlice = zhSlice.empty() ? fetchSlice(f, false, mirrors) : std::string();
    f.notes = chooseNotes(zhSlice, enSlice, f.release.body, zh);
    return f;
}

const char* statusName(Status s)
{
    switch (s) {
    case Status::UpToDate: return "up to date";
    case Status::Available: return "update available";
    case Status::NoRelease: return "no release";
    case Status::RateLimited: return "rate limited";
    default: return "failed";
    }
}

} // namespace

bool automaticDue(Frequency f)
{
    std::lock_guard<std::mutex> g(g_stateLock);
    return automaticDue(f, loadState().lastCheck, now());
}

bool busy() { return g_busy; }

bool checkAsync(std::vector<Target> targets, bool zh, std::vector<std::string> mirrors, std::function<void(const Outcome&)> done)
{
    return startWorker([targets = std::move(targets), zh, mirrors = std::move(mirrors), done = std::move(done)] {
        Outcome out;
        State st;
        {
            std::lock_guard<std::mutex> g(g_stateLock);
            st = loadState();
            st.lastCheck = now();
            saveState(st);
        }
        for (const Target& t : targets) {
            if (g_cancel) { out.cancelled = true; break; }
            Found f = checkOne(t, zh, st, out, mirrors);
            CU_LOGI("update: %s (%s) %s -> %s: %s%s%s", t.key.c_str(), t.repo.c_str(), t.installedVersion.c_str(),
                    f.release.version.empty() ? "?" : f.release.version.c_str(), statusName(f.status),
                    f.error.empty() ? "" : " - ", f.error.c_str());
            if (f.status == Status::Available) ++out.available;
            if (f.status == Status::Failed || f.status == Status::RateLimited) ++out.failed;
            out.items.push_back(std::move(f));
        }
        {
            std::lock_guard<std::mutex> g(g_stateLock);
            State disk = loadState();   // keep a lastCheck written meanwhile; ours is the newer cache
            st.lastCheck = std::max(st.lastCheck, disk.lastCheck);
            saveState(st);
        }
        if (done) done(out);
    });
}

bool downloadAsync(const Found& f, const std::wstring& dest, std::vector<std::string> mirrors,
                   std::function<void(bool ok, const std::string& error)> done, AfterFn after)
{
    return startWorker([f, dest, mirrors = std::move(mirrors), done = std::move(done), after = std::move(after)] {
        auto finish = [&](const std::string& error) {
            g_phase = (int)JobPhase::None;
            if (error == kCancelledError) CU_LOGI("update: %s: download cancelled", f.target.key.c_str());
            else if (!error.empty()) CU_LOGW("update: %s: download failed: %s", f.target.key.c_str(), error.c_str());
            else CU_LOGI("update: %s: %s downloaded and verified", f.target.key.c_str(), f.package.name.c_str());
            if (done) done(error.empty(), error);
        };
        auto stopped = [&] { return g_cancel.load() || g_jobCancel.load(); };
        if (f.package.name.empty()) return finish("the release has no package to install");
        if (f.checksum.name.empty()) return finish("the release has no " + f.package.name + ".sha256 file to check it against");
        if (stopped()) return finish(kCancelledError);

        http::Request sr;
        sr.url = f.checksum.url;
        sr.maxBytes = kChecksumFileMax;
        sr.cancel = &g_jobCancel;
        http::Response srs = getMeta(sr, mirrors);
        if (srs.cancelled || stopped()) return finish(kCancelledError);
        if (srs.status != 200) return finish(srs.status ? "HTTP " + std::to_string(srs.status) + " for " + f.checksum.name : srs.error);
        std::string want;
        if (!parseSha256File(srs.body, f.package.name, want)) return finish(f.checksum.name + " does not name a sha256 for " + f.package.name);

        // The mirrors in order, then GitHub; each try is checked against the digest, so a mirror that serves something else
        // costs the next try, not the install.
        const std::wstring part = dest + L".part";
        const std::vector<std::string> urls = candidateUrls(f.package.url, mirrors, UrlUse::Download);
        std::string error;
        for (size_t i = 0; i < urls.size(); ++i) {
            const bool mirror = i < mirrors.size();     // the last address is GitHub's own
            const std::string from = mirror ? "mirror " + std::to_string(i + 1) : "GitHub";
            http::Request pr;
            pr.url = urls[i];
            pr.saveTo = part;
            pr.maxBytes = f.package.size ? f.package.size : manager::kDefaultMaxUncompressedBytes;
            pr.cancel = &g_jobCancel;
            pr.progress = &g_bytes;
            http::Response prs = http::get(pr);
            if (prs.cancelled || stopped()) { DeleteFileW(part.c_str()); return finish(kCancelledError); }
            if (prs.status != 200) {
                DeleteFileW(part.c_str());
                error = prs.status ? "HTTP " + std::to_string(prs.status) + " for " + f.package.name : prs.error;
                CU_LOGW("update: %s: %s: %s", f.target.key.c_str(), from.c_str(), error.c_str());
                continue;
            }
            std::string got;
            if (!sha256File(part, got)) { DeleteFileW(part.c_str()); error = "could not read the download back"; continue; }
            if (got != want) {
                DeleteFileW(part.c_str());
                error = "checksum mismatch for " + f.package.name + " (expected " + want + ", got " + got + ")";
                CU_LOGW("update: %s: %s: %s", f.target.key.c_str(), from.c_str(), error.c_str());
                continue;
            }
            if (!MoveFileExW(part.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                DeleteFileW(part.c_str());
                return finish("could not move the download to " + narrow(dest));
            }
            if (mirror) CU_LOGI("update: %s: taken from mirror %d", f.target.key.c_str(), (int)i + 1);
            if (after) {
                g_phase = (int)JobPhase::Stage;
                const std::string stageError = after(dest, g_jobCancel);
                if (!stageError.empty()) return finish(stageError);
            }
            return finish({});
        }
        finish(error.empty() ? "no download address" : error);
    }, [&f] {
        g_jobCancel = false;
        g_bytes = 0;
        g_total = f.package.size;
        g_phase = (int)JobPhase::Download;
    });
}

JobProgress jobProgress()
{
    JobProgress p;
    p.phase = (JobPhase)g_phase.load();
    p.bytes = g_bytes;
    p.total = g_total;
    return p;
}

void cancelJob() { g_jobCancel = true; }

bool versionsAsync(Target t, std::string coreVersion, std::vector<std::string> mirrors, std::function<void(const Versions&)> done)
{
    return startWorker([t = std::move(t), coreVersion = std::move(coreVersion), mirrors = std::move(mirrors), done = std::move(done)] {
        Versions v;
        auto finish = [&](const std::string& error) {
            v.error = error;
            CU_LOGI("update: %s: %d version(s) listed%s%s", t.key.c_str(), (int)v.choices.size(), error.empty() ? "" : " - ", error.c_str());
            if (done) done(v);
        };
        if (!validRepo(t.repo)) return finish("invalid repo \"" + t.repo + "\"");
        State st;
        {
            std::lock_guard<std::mutex> g(g_stateLock);
            st = loadState();
        }
        if (st.rateLimitedUntil > now()) { v.retryAt = st.rateLimitedUntil; return finish("GitHub's request limit is reached"); }
        http::Response rs = getMeta(apiRequest(releaseListUrl(t.repo)), mirrors);
        v.cancelled = rs.cancelled || g_cancel;
        if (!rs.status) return finish(rs.error.empty() ? "no answer" : rs.error);
        v.reached = true;
        if (rs.status != 200) {
            if (int64_t until = rateLimitUntil(rs.status, rs.headers["x-ratelimit-remaining"], rs.headers["x-ratelimit-reset"],
                                               rs.headers["retry-after"], now())) {
                std::lock_guard<std::mutex> g(g_stateLock);
                State disk = loadState();
                disk.rateLimitedUntil = until;
                saveState(disk);
                v.retryAt = until;
                return finish("GitHub's request limit is reached");
            }
            return finish(rs.status == 404 ? "the repository has no releases (or is not public)" : "GitHub answered HTTP " + std::to_string(rs.status));
        }
        json::Value jv;
        std::string err;
        std::vector<Release> releases;
        if (!json::parse(rs.body, jv, err) || !parseReleaseList(jv, releases, t.repo)) return finish("GitHub's answer is not a list of releases");
        std::map<std::string, std::string> minByTag;
        v.choices = buildVersionChoices(releases, t.core, t.modId, minByTag, coreVersion, kVersionListMax);
        if (!t.core) {
            for (const VersionChoice& c : v.choices) {
                if (g_cancel) { v.cancelled = true; return finish("cancelled"); }
                if (c.package.name.empty()) continue;
                http::Request mr;
                mr.url = rawFileUrl(t.repo, c.release.tag, "mod.json");
                mr.maxBytes = manager::kMaxModJsonBytes;
                mr.cancel = &g_cancel;
                http::Response ms = getMeta(mr, mirrors);
                json::Value mj;
                if (ms.status == 200 && json::parse(ms.body, mj, err) && mj.kind == json::Value::Obj) minByTag[c.release.tag] = manifestMinCubays(mj);
            }
            v.choices = buildVersionChoices(releases, t.core, t.modId, minByTag, coreVersion, kVersionListMax);
        }
        finish({});
    });
}

void shutdown(unsigned waitMs)
{
    g_cancel = true;
    g_jobCancel = true;
    http::abortAll();
    HANDLE t = nullptr;
    {
        std::lock_guard<std::mutex> g(g_threadLock);
        std::swap(t, g_thread);
    }
    if (!t) return;
    if (WaitForSingleObject(t, waitMs) != WAIT_OBJECT_0) CU_LOGW("update: worker still running at shutdown; it keeps the core mapped");
    CloseHandle(t);
}

} // namespace cucu::update
