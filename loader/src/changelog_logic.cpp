#include <algorithm>
#include <cctype>
#include "changelog_logic.h"
#include "manager_zip.h"
#include "update_logic.h"

namespace cucu::changelog {

namespace {

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

std::string_view trim(std::string_view s)
{
    while (!s.empty() && isSpace(s.front())) s.remove_prefix(1);
    while (!s.empty() && isSpace(s.back())) s.remove_suffix(1);
    return s;
}

struct Section {
    std::string version;
    std::string heading;            // "1.2.3 - 2026-12-15"
    std::string lines;              // encoded view lines of the body, without the heading
};

// "## [1.2.3] - date" -> "1.2.3 - date"
std::string headingText(std::string_view line)
{
    std::string_view t = trim(line.substr(2));
    std::string o(t);
    if (!o.empty() && o.front() == '[') {
        size_t close = o.find(']');
        if (close != std::string::npos) o = o.substr(1, close - 1) + o.substr(close + 1);
    }
    return std::string(trim(plainText(o)));
}

bool bulletOf(std::string_view line, std::string_view& rest)
{
    std::string_view t = trim(line);
    if (t.size() >= 2 && (t[0] == '-' || t[0] == '*' || t[0] == '+') && (t[1] == ' ' || t[1] == '\t')) {
        rest = trim(t.substr(2));
        return true;
    }
    size_t d = 0;
    while (d < t.size() && std::isdigit((unsigned char)t[d])) ++d;
    if (d > 0 && d + 1 < t.size() && (t[d] == '.' || t[d] == ')') && t[d + 1] == ' ') {
        rest = trim(t.substr(d + 2));
        return true;
    }
    return false;
}

// The version sections of a changelog file, in file order. Text before the first version heading and the sections of
// "## Unreleased" or any other heading that is no version are dropped.
std::vector<Section> parse(std::string_view text)
{
    std::vector<Section> out;
    if (text.size() >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
        text.remove_prefix(3);
    Section* cur = nullptr;
    bool inFence = false;
    std::string pending;                 // an entry or a paragraph that may continue on the next line
    char pendingKind = 0;
    auto flush = [&] {
        if (cur && !pending.empty()) {
            std::string t = plainText(pending);
            if (!t.empty()) cur->lines += std::string(1, pendingKind) + t + "\n";
        }
        pending.clear();
        pendingKind = 0;
    };
    size_t p = 0;
    while (p <= text.size()) {
        size_t e = text.find('\n', p);
        if (e == std::string_view::npos) e = text.size();
        std::string_view line = text.substr(p, e - p);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        p = e + 1;
        const bool last = e == text.size();
        std::string_view t = trim(line);
        if (t.rfind("```", 0) == 0) {
            flush();
            inFence = !inFence;
        } else if (inFence) {
            if (cur && !t.empty()) cur->lines += std::string(1, kText) + std::string(t) + "\n";   // code stays as written
        } else if (line.rfind("## ", 0) == 0 && line.size() >= 3) {
            flush();
            std::string v = update::headingVersion(line);
            if (v.empty()) {
                cur = nullptr;
            } else {
                out.push_back({ v, headingText(line), {} });
                cur = &out.back();
            }
        } else if (!cur) {
            // before the first version heading, or inside a section that is no version: nothing
        } else if (t.empty()) {
            flush();
        } else if (t[0] == '#') {
            flush();
            size_t n = 0;
            while (n < t.size() && t[n] == '#') ++n;
            std::string g = plainText(trim(t.substr(n)));
            if (!g.empty()) cur->lines += std::string(1, kGroup) + g + "\n";
        } else if (std::string_view rest; bulletOf(line, rest)) {
            flush();
            pending = std::string(rest);
            pendingKind = kItem;
        } else if (!pending.empty() && (line[0] == ' ' || line[0] == '\t' || pendingKind == kText)) {
            pending += ' ';                // the entry or paragraph goes on
            pending += std::string(t);
        } else {
            flush();
            pending = std::string(t);
            pendingKind = kText;
        }
        if (last) break;
    }
    flush();
    return out;
}

bool sameVersion(const std::string& a, const std::string& b)
{
    using manager::VersionOrder;
    return manager::compareModVersions(a, b) == VersionOrder::Same;
}

// A section is part of the installed history unless the installed version is known and the section is above it. A
// pre-release (1.3.0-pre.1) ships its changes under the version it leads to (1.3.0), unless that one is out (`latest`).
bool atMostInstalled(const std::string& version, const std::string& installed, const std::string& latest)
{
    using manager::VersionOrder;
    if (installed.empty()) return true;
    VersionOrder o = manager::compareModVersions(version, installed);
    if (o != VersionOrder::Newer) return true;      // Older, Same, or Unknown (a heading that cannot be ranked stays)
    const size_t pre = installed.substr(0, installed.find('+')).find('-');
    return pre != std::string::npos && sameVersion(version, installed.substr(0, pre)) && !sameVersion(version, latest);
}

void emit(std::string& out, const Section& s, char kind)
{
    std::string block = std::string(1, kind) + s.heading + "\n" + s.lines;
    if (!out.empty() && out.size() + block.size() > kViewMax) return;
    out += block;
}

} // namespace

std::string plainText(std::string_view markdown)
{
    std::string in(trim(markdown));
    // a whole line in emphasis: "_Initial release._", "*note*"
    if (in.size() >= 3 && (in.front() == '_' || in.front() == '*') && in.back() == in.front() && in[1] != in.front() &&
        in[in.size() - 2] != in.front())
        in = in.substr(1, in.size() - 2);
    std::string o;
    for (size_t i = 0; i < in.size();) {
        char c = in[i];
        if (c == '\\' && i + 1 < in.size() && std::ispunct((unsigned char)in[i + 1])) { o += in[i + 1]; i += 2; continue; }
        if ((c == '*' || c == '_') && i + 1 < in.size() && in[i + 1] == c) { i += 2; continue; }       // ** and __
        if (c == '`') { ++i; continue; }
        if (c == '[') {                                                                                  // [text](url)
            size_t close = in.find(']', i + 1);
            if (close != std::string::npos && close + 1 < in.size() && in[close + 1] == '(') {
                size_t end = in.find(')', close + 2);
                if (end != std::string::npos) {
                    o += plainText(std::string_view(in).substr(i + 1, close - i - 1));
                    i = end + 1;
                    continue;
                }
            }
        }
        o += c;
        ++i;
    }
    return std::string(trim(o));
}

std::string viewText(std::string_view local, const std::string& installedVersion, std::string_view remoteNotes,
                     const std::string& latestVersion)
{
    std::vector<Section> installed;
    for (Section& s : parse(local))
        if (atMostInstalled(s.version, installedVersion, latestVersion))installed.push_back(std::move(s));

    std::vector<Section> fresh;
    std::vector<Section> remote = parse(remoteNotes);
    const bool remoteHasVersions = !remote.empty();
    for (Section& s : remote) {
        bool have = std::any_of(installed.begin(), installed.end(), [&](const Section& i) { return sameVersion(i.version, s.version); });
        bool dup = std::any_of(fresh.begin(), fresh.end(), [&](const Section& i) { return sameVersion(i.version, s.version); });
        if (!have && !dup) fresh.push_back(std::move(s));
    }
    if (!latestVersion.empty()) {
        bool shown = std::any_of(installed.begin(), installed.end(), [&](const Section& i) { return sameVersion(i.version, latestVersion); }) ||
                     std::any_of(fresh.begin(), fresh.end(), [&](const Section& i) { return sameVersion(i.version, latestVersion); });
        if (!shown) {
            Section s;
            s.version = latestVersion;
            s.heading = latestVersion;
            if (!remoteHasVersions) {
                // notes with no version heading (a release body), or none: one section for the latest version
                std::string body;
                std::string t(trim(remoteNotes));
                size_t p = 0;
                while (p <= t.size()) {
                    size_t e = t.find('\n', p);
                    if (e == std::string::npos) e = t.size();
                    std::string_view l = trim(std::string_view(t).substr(p, e - p));
                    p = e + 1;
                    if (l.empty()) { if (e == t.size()) break; continue; }
                    std::string_view rest;
                    if (l[0] == '#') {
                        size_t n = 0;
                        while (n < l.size() && l[n] == '#') ++n;
                        std::string g = plainText(trim(l.substr(n)));
                        if (!g.empty()) body += std::string(1, kGroup) + g + "\n";
                    } else if (bulletOf(l, rest)) {
                        std::string it = plainText(rest);
                        if (!it.empty()) body += std::string(1, kItem) + it + "\n";
                    } else {
                        std::string tx = plainText(l);
                        if (!tx.empty()) body += std::string(1, kText) + tx + "\n";
                    }
                    if (e == t.size()) break;
                }
                s.lines = body;
                fresh.push_back(std::move(s));
            } else {
                fresh.insert(fresh.begin(), std::move(s));    // the notes stop short of the latest release: its heading only
            }
        }
    }

    std::string out;
    for (const Section& s : fresh) emit(out, s, kNotInstalled);
    for (const Section& s : installed) emit(out, s, kInstalled);
    return out;
}

} // namespace cucu::changelog
