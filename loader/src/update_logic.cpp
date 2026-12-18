#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include "update_logic.h"
#include "json.h"
#include "manager_zip.h"
#include "projectdata_logic.h"

#pragma comment(lib, "bcrypt.lib")

namespace cucu::update {

namespace {

bool isAlnum(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); }
bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
bool isHex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

std::string lower(std::string_view s)
{
    std::string o(s);
    for (char& c : o) c = (char)std::tolower((unsigned char)c);
    return o;
}

std::string_view trim(std::string_view s)
{
    while (!s.empty() && isSpace(s.front())) s.remove_prefix(1);
    while (!s.empty() && isSpace(s.back())) s.remove_suffix(1);
    return s;
}

bool iequals(std::string_view a, std::string_view b) { return a.size() == b.size() && lower(a) == lower(b); }
bool istarts(std::string_view s, std::string_view p) { return s.size() >= p.size() && iequals(s.substr(0, p.size()), p); }
bool iends(std::string_view s, std::string_view p) { return s.size() >= p.size() && iequals(s.substr(s.size() - p.size()), p); }

// Digits only, at most 18 of them; false otherwise (a header value we cannot use).
bool parseInt(std::string_view s, int64_t& out)
{
    s = trim(s);
    if (s.empty() || s.size() > 18) return false;
    out = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        out = out * 10 + (c - '0');
    }
    return true;
}

// Path part of a URL: unreserved bytes and '/' as they are, the rest %XX.
std::string escapePath(std::string_view s)
{
    std::string o;
    for (unsigned char c : s) {
        if (isAlnum((char)c) || c == '-' || c == '.' || c == '_' || c == '~' || c == '/') o += (char)c;
        else { char b[4]; snprintf(b, sizeof b, "%%%02X", c); o += b; }
    }
    return o;
}

// After "<prefix>-" comes a version ("1...", "v1..."): "insert-rack-1.0.0.zip" is no package of a mod "insert".
bool versionAfter(std::string_view name, size_t at)
{
    if (at < name.size() && (name[at] == 'v' || name[at] == 'V')) ++at;
    return at < name.size() && std::isdigit((unsigned char)name[at]);
}

// Cuts UTF-8 text to at most `max` bytes without splitting a character.
void cutUtf8(std::string& s, size_t max)
{
    if (s.size() <= max) return;
    s.resize(max);
    size_t lead = s.size();
    while (lead > 0 && s.size() - lead < 4 && ((unsigned char)s[lead - 1] & 0xC0) == 0x80) --lead;
    if (lead == 0) return;
    unsigned char c = (unsigned char)s[lead - 1];
    size_t len = c < 0x80 ? 1 : c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    if (lead - 1 + len > s.size()) s.resize(lead - 1);
}

void appendCapped(std::string& out, const std::string& section, size_t cap)
{
    if (!out.empty() && out.size() + section.size() > cap) return;
    out += section;
}

int64_t numField(const json::Value& v, const char* key)
{
    const json::Value& x = v[key];
    return x.kind == json::Value::Num && x.n >= 0 && x.n < 9.0e15 ? (int64_t)x.n : 0;
}

} // namespace

// --- mod.json ---------------------------------------------------------------------------------------------------------

bool validRepo(std::string_view repo)
{
    size_t slash = repo.find('/');
    if (slash == std::string_view::npos) return false;
    std::string_view owner = repo.substr(0, slash), name = repo.substr(slash + 1);
    if (owner.empty() || owner.size() > 39 || owner.front() == '-' || owner.back() == '-') return false;
    for (char c : owner) if (!isAlnum(c) && c != '-') return false;
    if (name.empty() || name.size() > 100 || name == "." || name == "..") return false;
    for (char c : name) if (!isAlnum(c) && c != '-' && c != '.' && c != '_') return false;
    return true;
}

std::string manifestRepo(const json::Value& manifest)
{
    std::string r(trim(manifest["repo"].str()));
    return validRepo(r) ? r : std::string();
}

std::string manifestMinCubays(const json::Value& manifest)
{
    return std::string(trim(manifest["minCubays"].str()));
}

bool coreSatisfies(const std::string& minCubays, const std::string& coreVersion)
{
    if (minCubays.empty()) return true;
    manager::VersionOrder o = manager::compareModVersions(coreVersion, minCubays);
    return o == manager::VersionOrder::Newer || o == manager::VersionOrder::Same;
}

// --- settings ---------------------------------------------------------------------------------------------------------

namespace {

// "1.2.3", "v1.2", "1.2.3-rc.1+b": major and minor; false when there is no minor or either is not a number.
bool majorMinor(std::string_view v, int64_t& major, int64_t& minor)
{
    v = trim(v);
    if (!v.empty() && (v[0] == 'v' || v[0] == 'V')) v.remove_prefix(1);
    size_t dot = v.find('.');
    if (dot == std::string_view::npos) return false;
    size_t end = dot + 1;
    while (end < v.size() && v[end] >= '0' && v[end] <= '9') ++end;
    if (end < v.size() && v[end] != '.' && v[end] != '-' && v[end] != '+') return false;
    return parseInt(v.substr(0, dot), major) && parseInt(v.substr(dot + 1, end - dot - 1), minor);
}

} // namespace

bool targetAllows(AutoTarget t, const std::string& installed, const std::string& candidate)
{
    if (manager::compareModVersions(candidate, installed) != manager::VersionOrder::Newer) return false;
    if (t == AutoTarget::Latest) return true;
    int64_t a1 = 0, a2 = 0, b1 = 0, b2 = 0;
    return majorMinor(installed, a1, a2) && majorMinor(candidate, b1, b2) && a1 == b1 && a2 == b2;
}

// --- GitHub releases --------------------------------------------------------------------------------------------------

std::string versionFromTag(std::string_view tag)
{
    tag = trim(tag);
    if (tag.size() > 1 && (tag[0] == 'v' || tag[0] == 'V') && std::isdigit((unsigned char)tag[1])) tag.remove_prefix(1);
    return std::string(tag);
}

// The version a "## ..." heading names, or empty: "## 1.2.3 - date", "## [1.2.3] - date", "## v1.2.3".
std::string headingVersion(std::string_view line)
{
    if (line.size() < 2) return {};
    line.remove_prefix(2);
    line = trim(line);
    if (!line.empty() && line.front() == '[') {
        size_t close = line.find(']');
        if (close == std::string_view::npos) return {};
        line = line.substr(1, close - 1);
    }
    size_t end = 0;
    while (end < line.size() && !isSpace(line[end])) ++end;
    std::string v = versionFromTag(line.substr(0, end));
    return v.empty() || !std::isdigit((unsigned char)v[0]) ? std::string() : v;
}

bool isSafeAssetName(std::string_view name)
{
    if (name.empty() || name.size() > 200 || name.find('/') != std::string_view::npos || name.find('\\') != std::string_view::npos) return false;
    return manager::validPathSegment(std::string(name));
}

bool isGithubAssetUrl(std::string_view url, std::string_view repo)
{
    if (!istarts(url, "https://")) return false;
    std::string_view rest = url.substr(8);
    size_t end = rest.find_first_of("/?#");
    if (end == std::string_view::npos || rest[end] != '/') return false;     // a path is needed
    std::string_view host = rest.substr(0, end);
    for (char c : host)
        if (!isAlnum(c) && c != '.' && c != '-') return false;                // no user name, port or odd characters
    if (!(iequals(host, "github.com") || iequals(host, "raw.githubusercontent.com") ||
          iequals(host, "objects.githubusercontent.com") || iequals(host, "release-assets.githubusercontent.com")))
        return false;
    if (repo.empty()) return true;
    return iequals(host, "github.com") && istarts(rest.substr(end), "/" + std::string(repo) + "/releases/download/");
}

bool parseRelease(const json::Value& v, Release& out, std::string_view repo)
{
    out = Release{};
    if (v.kind != json::Value::Obj || v["tag_name"].str().empty()) return false;
    out.tag = v["tag_name"].str();
    out.version = versionFromTag(out.tag);
    out.name = v["name"].str();
    out.body = v["body"].str();
    out.htmlUrl = v["html_url"].str();
    out.prerelease = v["prerelease"].boolean();
    for (const json::Value& a : v["assets"].a) {
        Asset x;
        x.name = a["name"].str();
        x.url = a["browser_download_url"].str();
        x.size = (uint64_t)numField(a, "size");
        if (isSafeAssetName(x.name) && isGithubAssetUrl(x.url, repo)) out.assets.push_back(std::move(x));
    }
    return true;
}

std::string latestReleaseUrl(const std::string& repo)
{
    return "https://api.github.com/repos/" + escapePath(repo) + "/releases/latest";
}

std::string releaseListUrl(const std::string& repo)
{
    return "https://api.github.com/repos/" + escapePath(repo) + "/releases?per_page=" + std::to_string(kReleaseListSize);
}

bool parseReleaseList(const json::Value& v, std::vector<Release>& out, std::string_view repo)
{
    out.clear();
    if (v.kind != json::Value::Arr) return false;
    for (const json::Value& x : v.a) {
        Release r;
        if (parseRelease(x, r, repo)) out.push_back(std::move(r));
    }
    return true;
}

std::string rawFileUrl(const std::string& repo, const std::string& tag, const std::string& path)
{
    return "https://raw.githubusercontent.com/" + escapePath(repo) + "/" + escapePath(tag) + "/" + escapePath(path);
}

std::string changelogUrl(const std::string& repo, const std::string& tag, bool zh)
{
    return "https://raw.githubusercontent.com/" + escapePath(repo) + "/" + escapePath(tag) +
           (zh ? "/CHANGELOG.zh-CN.md" : "/CHANGELOG.md");
}

const Asset* pickModZip(const Release& r, const std::string& modId)
{
    std::string exact = modId + "-" + r.version + ".zip";
    for (const Asset& a : r.assets) if (iequals(a.name, exact)) return &a;
    const Asset* only = nullptr;
    for (const Asset& a : r.assets) {
        if (!istarts(a.name, modId + "-") || !iends(a.name, ".zip") || !versionAfter(a.name, modId.size() + 1)) continue;
        if (only) return nullptr;   // two candidates: do not guess
        only = &a;
    }
    return only;
}

const Asset* pickCoreInstaller(const Release& r)
{
    std::string exact = "Cubays-Setup-" + r.version + ".exe";
    for (const Asset& a : r.assets) if (iequals(a.name, exact)) return &a;
    const Asset* only = nullptr;
    for (const Asset& a : r.assets) {
        if (!istarts(a.name, "Cubays-Setup-") || !iends(a.name, ".exe") || !versionAfter(a.name, 13)) continue;
        if (only) return nullptr;
        only = &a;
    }
    return only;
}

const Asset* pickChecksum(const Release& r, const Asset& package)
{
    for (const Asset& a : r.assets) if (iequals(a.name, package.name + ".sha256")) return &a;
    return nullptr;
}

bool autoInstallTakes(Mode mode, AutoTarget target, bool core, bool modSwitchOn, const Asset& package, const Asset& checksum,
                      const std::string& installed, const std::string& candidate)
{
    return mode == Mode::Install && !core && modSwitchOn && !package.name.empty() && !checksum.name.empty() &&
           isSafeAssetName(package.name) && targetAllows(target, installed, candidate);
}

int64_t rateLimitUntil(int status, std::string_view remaining, std::string_view reset, std::string_view retryAfter,
                       int64_t now)
{
    if (status != 403 && status != 429) return 0;
    int64_t left = -1, at = 0, wait = 0;
    if (parseInt(remaining, left) && left == 0 && parseInt(reset, at) && at > 0) return at;
    if (parseInt(retryAfter, wait)) return now + wait;
    if (left == 0) return now + 60 * 60;   // used up, no reset time given: GitHub's window is an hour
    return 0;
}

// --- changelog --------------------------------------------------------------------------------------------------------

std::string sliceChangelog(std::string_view text, const std::string& installed, const std::string& latest)
{
    if (text.size() >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
        text.remove_prefix(3);
    std::string out, section;
    bool keep = false, inFence = false;
    auto flush = [&] {
        if (keep) {
            while (section.size() >= 2 && section[section.size() - 1] == '\n' && section[section.size() - 2] == '\n')
                section.pop_back();
            appendCapped(out, out.empty() ? section : "\n" + section, kNotesMax);
        }
        section.clear();
        keep = false;
    };
    size_t p = 0;
    while (p <= text.size()) {
        size_t e = text.find('\n', p);
        if (e == std::string_view::npos) e = text.size();
        std::string_view line = text.substr(p, e - p);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.rfind("```", 0) == 0) inFence = !inFence;
        if (!inFence && line.size() >= 3 && line.rfind("## ", 0) == 0) {
            flush();
            std::string v = headingVersion(line);
            if (!v.empty()) {
                using manager::VersionOrder;
                VersionOrder aboveInstalled = manager::compareModVersions(v, installed);
                VersionOrder belowLatest = manager::compareModVersions(v, latest);
                keep = (aboveInstalled == VersionOrder::Newer || installed.empty()) &&
                       (belowLatest == VersionOrder::Older || belowLatest == VersionOrder::Same);
            }
        }
        if (keep) { section.append(line); section += '\n'; }
        if (e == text.size()) break;
        p = e + 1;
    }
    flush();
    while (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}

std::string chooseNotes(const std::string& zhSlice, const std::string& enSlice, const std::string& releaseBody, bool zh)
{
    if (zh && !zhSlice.empty()) return zhSlice;
    if (!enSlice.empty()) return enSlice;
    std::string b(trim(releaseBody));
    cutUtf8(b, kNotesMax);
    for (size_t i = 0; (i = b.find("\r\n", i)) != std::string::npos;) b.erase(i, 1);
    return b;
}

// --- the result of a check, as a short notice ----------------------------------------------------------------------------

NoticeText checkNotice(const CheckSummary& s, bool zh)
{
    NoticeText n;
    n.title = zh ? "Cubays 更新" : "Cubays updates";
    if (!s.reached) {
        n.failure = true;
        if (!s.retryAtText.empty()) {
            n.lines.push_back(zh ? "已达到 GitHub 的请求上限，请在 " + s.retryAtText +
                                      " 之后再试。"
                                    : "GitHub's request limit is reached. Try again after " + s.retryAtText + ".");
        } else {
            n.lines.push_back(zh ? "无法连接 GitHub，没有检查更新。"
                                 : "Could not reach GitHub. No update check was made.");
            if (!s.error.empty()) n.lines.push_back(s.error);
        }
        return n;
    }
    if (s.available.empty()) {
        n.lines.push_back(zh ? "所有内容都是最新的。" : "Everything is up to date.");
    } else {
        size_t k = s.available.size();
        n.lines.push_back(zh ? "有 " + std::to_string(k) + " 个可用更新："
                             : std::to_string(k) + (k == 1 ? " update available:" : " updates available:"));
        for (size_t i = 0; i < k; ++i) {
            if (k > kNoticeNames && i == kNoticeNames - 1) {
                n.lines.push_back(zh ? "另有 " + std::to_string(k - i) + " 项"
                                     : "and " + std::to_string(k - i) + " more");
                break;
            }
            n.lines.push_back(s.available[i]);
        }
    }
    if (s.failed > 0)
        n.lines.push_back(zh ? "有 " + std::to_string(s.failed) + " 项无法检查。"
                             : std::to_string(s.failed) + (s.failed == 1 ? " item could not be checked." : " items could not be checked."));
    return n;
}

NoticeText setupStartedNotice(bool zh)
{
    NoticeText n;
    n.title = zh ? "Cubays 更新" : "Cubays updates";
    n.lines.push_back(zh ? "安装程序已启动。" : "Setup started.");
    n.lines.push_back(zh ? "按提示完成安装，然后重启 Cubase。" : "Finish it as it asks, then restart Cubase.");
    return n;
}

namespace {

// "A 1.0, B 2.0, C 3.0, and 2 more" as notice lines: at most `shown` names, the last line says how many are left.
void nameLines(NoticeText& n, const std::vector<std::string>& names, size_t shown, bool zh)
{
    for (size_t i = 0; i < names.size(); ++i) {
        if (names.size() > shown && i == shown - 1) {
            n.lines.push_back(zh ? "另有 " + std::to_string(names.size() - i) + " 项" : "and " + std::to_string(names.size() - i) + " more");
            return;
        }
        n.lines.push_back(names[i]);
    }
}

} // namespace

NoticeText autoInstallNotice(const AutoInstallSummary& s, bool zh)
{
    NoticeText n;
    n.title = zh ? "Cubays 更新" : "Cubays updates";
    if (s.cancelled) n.lines.push_back(zh ? "已取消自动更新。" : "Automatic update cancelled.");
    if (!s.staged.empty()) {
        size_t k = s.staged.size();
        n.lines.push_back(zh ? "已下载 " + std::to_string(k) + " 个 Mod 更新，下次启动 Cubase 时安装："
                             : std::to_string(k) + (k == 1 ? " mod update downloaded. It installs" : " mod updates downloaded. They install") +
                                   " when Cubase starts next:");
        nameLines(n, s.staged, kNoticeNames, zh);
    }
    if (!s.others.empty()) {
        n.lines.push_back(zh ? "没有自动安装的更新：" : "Not installed automatically:");
        nameLines(n, s.others, kNoticeNames, zh);
    }
    if (s.failed > 0) {
        n.failure = s.staged.empty();
        n.lines.push_back(zh ? "有 " + std::to_string(s.failed) + " 项没能下载。"
                             : std::to_string(s.failed) + (s.failed == 1 ? " update could not be downloaded." : " updates could not be downloaded."));
    }
    return n;
}

InstallingText installingText(const std::string& name, Phase phase, uint64_t bytes, uint64_t total, bool cancelling, bool zh)
{
    InstallingText t;
    t.title = zh ? "Cubays 更新" : "Cubays updates";
    t.line = zh ? "正在安装 " + name + " 的更新…" : "Installing update for " + name + "…";
    if (cancelling) {
        t.detail = zh ? "正在取消…" : "Cancelling…";
    } else if (phase == Phase::Stage) {
        t.detail = zh ? "正在解压…" : "Unpacking…";
        t.fraction = 1.f;
    } else if (total > 0) {
        t.fraction = bytes >= total ? 1.f : (float)((double)bytes / (double)total);
        const uint64_t percent = bytes >= total ? 100 : bytes * 100 / total;
        t.detail = (zh ? "正在下载… " : "Downloading… ") + std::to_string(percent) + "%";
    } else {
        t.detail = zh ? "正在下载…" : "Downloading…";
    }
    return t;
}

NoticeText autoInstalledNotice(const std::vector<std::string>& installed, bool zh)
{
    NoticeText n;
    n.title = zh ? "Cubays 更新" : "Cubays updates";
    n.lines.push_back(zh ? "Cubase 启动时已自动更新：" : "Updated automatically when Cubase started:");
    nameLines(n, installed, kNoticeNames, zh);
    return n;
}

// --- download mirrors -------------------------------------------------------------------------------------------------------

std::vector<std::string> parseMirrors(std::string_view text)
{
    std::vector<std::string> out;
    size_t i = 0;
    while (i < text.size() && out.size() < kMirrorsMax) {
        while (i < text.size() && isSpace(text[i])) ++i;
        size_t j = i;
        while (j < text.size() && !isSpace(text[j])) ++j;
        std::string_view tok = text.substr(i, j - i);
        i = j;
        if (!istarts(tok, "https://") || tok.size() > kMirrorLenMax || !isAlnum(tok.size() > 8 ? tok[8] : ' ')) continue;
        bool plain = true;
        for (unsigned char c : tok)
            if (c < 0x21 || c > 0x7e || c == '"' || c == '\'' || c == '<' || c == '>' || c == '\\' || c == '`') plain = false;
        if (!plain) continue;
        std::string u = "https://" + std::string(tok.substr(8));
        if (u.back() != '/' && u.back() != '=' && u.back() != '?' && u.back() != '&') u += '/';
        bool seen = false;
        for (const std::string& o : out) seen = seen || iequals(o, u);
        if (!seen) out.push_back(std::move(u));
    }
    return out;
}

std::string mirrorUrl(const std::string& prefix, const std::string& url) { return prefix + url; }

std::vector<std::string> candidateUrls(const std::string& url, const std::vector<std::string>& mirrors, UrlUse use)
{
    std::vector<std::string> out;
    if (use == UrlUse::Metadata) out.push_back(url);
    for (const std::string& m : mirrors) out.push_back(mirrorUrl(m, url));
    if (use == UrlUse::Download) out.push_back(url);
    return out;
}

bool tryNextCandidate(UrlUse use, int status)
{
    return use == UrlUse::Download ? status != 200 : (status == 0 || status >= 500);
}

size_t metaAnswer(size_t candidates, const std::function<MetaTry(size_t index)>& get)
{
    if (candidates == 0) return 0;
    MetaTry first = get(0);
    if (first.cancelled || !tryNextCandidate(UrlUse::Metadata, first.status)) return 0;
    for (size_t i = 1; i < candidates; ++i) {
        MetaTry m = get(i);
        if (m.status == 200 || m.cancelled) return i;
    }
    return 0;
}

// --- choosing a version -----------------------------------------------------------------------------------------------------

Relation relationTo(const std::string& version, const std::string& installed)
{
    switch (manager::compareModVersions(version, installed)) {
    case manager::VersionOrder::Newer: return Relation::Newer;
    case manager::VersionOrder::Same: return Relation::Same;
    case manager::VersionOrder::Older: return Relation::Older;
    default: return Relation::Unknown;
    }
}

std::vector<VersionChoice> buildVersionChoices(const std::vector<Release>& releases, bool core, const std::string& modId,
                                               const std::map<std::string, std::string>& minCubaysByTag,
                                               const std::string& coreVersion, size_t max)
{
    std::vector<VersionChoice> all;
    for (const Release& r : releases) {
        if (r.prerelease || manager::compareModVersions(r.version, "0.0.0") == manager::VersionOrder::Unknown) continue;
        VersionChoice c;
        c.release = r;
        c.version = r.version;
        if (const Asset* pkg = core ? pickCoreInstaller(r) : pickModZip(r, modId)) {
            c.package = *pkg;
            if (const Asset* sum = pickChecksum(r, *pkg)) c.checksum = *sum;
        }
        if (auto m = minCubaysByTag.find(r.tag); m != minCubaysByTag.end()) c.minCubays = m->second;
        if (c.package.name.empty() || c.checksum.name.empty() || !isSafeAssetName(c.package.name)) c.why = Why::NoPackage;
        else if (!core && !coreSatisfies(c.minCubays, coreVersion)) c.why = Why::NeedsNewerCore;
        all.push_back(std::move(c));
    }
    std::stable_sort(all.begin(), all.end(), [](const VersionChoice& a, const VersionChoice& b) {
        return relationTo(a.version, b.version) == Relation::Newer;
    });
    std::vector<VersionChoice> out;
    for (VersionChoice& c : all) {
        if (!out.empty() && relationTo(c.version, out.back().version) == Relation::Same) continue;   // one per version
        if (out.size() >= max) break;
        out.push_back(std::move(c));
    }
    return out;
}

Question downgradeQuestion(const std::string& name, const std::string& installed, const std::string& chosen, bool zh,
                           bool turnsOffAuto)
{
    Question q;
    q.text = zh ? "要用 " + chosen + " 版替换“" + name + "”当前的 " + installed +
                      " 版吗？这是较旧的版本，新版本保存的设置它可能无法识别。"
                : "Install version " + chosen + " of \"" + name + "\" in place of " + installed +
                      "? It is an older version. Settings saved by the newer version may not be understood by it.";
    if (turnsOffAuto)
        q.text += zh ? "\n\n这个 Mod 的“自动更新”开关会随之关闭，以免下次自动安装又换回新版本。"
                     : "\n\nAuto update for this mod will be turned off, so the next automatic install does not put the newer version back.";
    q.cancel = zh ? "取消" : "Cancel";
    q.confirm = zh ? "安装旧版本" : "Install Older Version";
    return q;
}

// --- sha256 -----------------------------------------------------------------------------------------------------------

bool parseSha256File(std::string_view text, std::string_view fileName, std::string& hex)
{
    hex.clear();
    if (text.size() > kChecksumFileMax) return false;
    if (text.size() >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
        text.remove_prefix(3);
    std::vector<std::pair<std::string, std::string>> lines;   // digest, name ("" for a bare digest)
    size_t p = 0;
    while (p < text.size()) {
        size_t e = text.find('\n', p);
        if (e == std::string_view::npos) e = text.size();
        std::string_view line = trim(text.substr(p, e - p));
        p = e + 1;
        if (line.empty()) continue;
        if (line.size() < 64) return false;
        for (size_t i = 0; i < 64; ++i) if (!isHex(line[i])) return false;
        std::string_view rest = line.substr(64);
        std::string name;
        if (!rest.empty()) {
            if (rest[0] != ' ' && rest[0] != '\t') return false;
            rest = trim(rest);
            if (!rest.empty() && rest[0] == '*') rest.remove_prefix(1);   // sha256sum binary mode
            name = std::string(rest);
            if (name.empty()) return false;
        }
        lines.emplace_back(lower(line.substr(0, 64)), name);
    }
    if (lines.empty()) return false;
    if (lines.size() == 1) {
        if (!lines[0].second.empty() && !iequals(lines[0].second, fileName)) return false;
        hex = lines[0].first;
        return true;
    }
    for (auto& [digest, name] : lines) {
        if (iequals(name, fileName)) { hex = digest; return true; }
    }
    return false;
}

namespace {

struct Hasher {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    bool ok = false;
    Hasher()
    {
        ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
             BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0;
    }
    ~Hasher()
    {
        if (h) BCryptDestroyHash(h);
        if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    }
    bool add(const void* p, size_t n) { return ok && (n == 0 || BCryptHashData(h, (PUCHAR)p, (ULONG)n, 0) == 0); }
    std::string finish()
    {
        unsigned char d[32];
        if (!ok || BCryptFinishHash(h, d, sizeof d, 0) != 0) return {};
        std::string o;
        char b[3];
        for (unsigned char c : d) { snprintf(b, sizeof b, "%02x", c); o += b; }
        return o;
    }
};

} // namespace

std::string sha256Hex(std::string_view bytes)
{
    Hasher h;
    for (size_t p = 0; p < bytes.size(); p += 1u << 30)
        if (!h.add(bytes.data() + p, std::min<size_t>(bytes.size() - p, 1u << 30))) return {};
    return h.finish();
}

bool sha256File(const std::wstring& path, std::string& hex)
{
    hex.clear();
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    Hasher h;
    std::vector<char> buf(256 * 1024);
    bool ok = h.ok;
    for (;;) {
        DWORD got = 0;
        if (!ok || !ReadFile(f, buf.data(), (DWORD)buf.size(), &got, nullptr)) { ok = false; break; }
        if (got == 0) break;   // end of file
        ok = h.add(buf.data(), got);
    }
    CloseHandle(f);
    if (!ok) return false;
    hex = h.finish();
    return !hex.empty();
}

// --- state file -------------------------------------------------------------------------------------------------------

std::string repoKey(const std::string& repo) { return lower(repo); }

bool parseState(std::string_view text, State& out)
{
    out = State{};
    json::Value v;
    std::string err;
    if (!json::parse(std::string(text), v, err) || v.kind != json::Value::Obj || v["format"].num() != 1) return false;
    out.lastCheck = numField(v, "lastCheck");
    out.rateLimitedUntil = numField(v, "rateLimitedUntil");
    if (v["repos"].kind == json::Value::Obj) {
        for (const auto& [repo, x] : v["repos"].o) {
            RepoCache c;
            c.etag = x["etag"].str();
            if (!validRepo(repo) || !parseRelease(x["release"], c.release, repo)) continue;   // a bad entry is just not cached
            out.repos[repoKey(repo)] = std::move(c);
        }
    }
    return true;
}

std::string writeState(const State& s)
{
    using pdata::quote;
    std::string o = "{\n  \"format\": 1,\n  \"lastCheck\": " + std::to_string(s.lastCheck) +
                    ",\n  \"rateLimitedUntil\": " + std::to_string(s.rateLimitedUntil) + ",\n  \"repos\": {";
    size_t n = 0;
    for (const auto& [repo, c] : s.repos) {
        const Release& r = c.release;
        o += n++ ? ",\n    " : "\n    ";
        o += quote(repo) + ": {\n      \"etag\": " + quote(c.etag) + ",\n      \"release\": {\"tag_name\": " + quote(r.tag) +
             ", \"name\": " + quote(r.name) + ", \"html_url\": " + quote(r.htmlUrl) +
             ", \"prerelease\": " + (r.prerelease ? "true" : "false") + ", \"body\": " + quote(r.body) + ", \"assets\": [";
        for (size_t i = 0; i < r.assets.size(); ++i) {
            const Asset& a = r.assets[i];
            o += (i ? ", " : "") + std::string("{\"name\": ") + quote(a.name) + ", \"browser_download_url\": " + quote(a.url) +
                 ", \"size\": " + std::to_string(a.size) + "}";
        }
        o += "]}\n    }";
    }
    o += n ? "\n  }\n}\n" : "}\n}\n";
    return o;
}

bool automaticDue(Frequency f, int64_t lastCheck, int64_t now)
{
    if (f == Frequency::EveryStart || lastCheck <= 0) return true;
    if (lastCheck > now + 60 * 60) return true;   // the clock was set back
    return now - lastCheck >= (f == Frequency::Weekly ? kWeekInterval : kCheckInterval);
}

} // namespace cucu::update
