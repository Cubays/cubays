#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string>
#include <vector>
#include "miniz.h"
#include "json.h"
#include "manager_zip.h"
#include "product.h"

namespace cucu::manager {

namespace {

std::wstring utf8ToWide(const std::string& s)
{
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring o((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), o.data(), n);
    return o;
}

std::string wideToUtf8(const std::wstring& s)
{
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string o((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), o.data(), n, nullptr, nullptr);
    return o;
}

std::string lowerAscii(std::string s)
{
    for (char& ch : s) ch = (char)std::tolower((unsigned char)ch);
    return s;
}

bool reservedDosName(std::string s)
{
    for (auto& ch : s) ch = (char)std::toupper((unsigned char)ch);
    s = s.substr(0, s.find('.'));
    static const char* const kReserved[] = {
        "CON", "PRN", "AUX", "NUL",
        "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
        "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"
    };
    for (const char* x : kReserved) if (s == x) return true;
    return false;
}

std::wstring canonicalPath(const std::wstring& p)
{
    DWORD need = GetFullPathNameW(p.c_str(), 0, nullptr, nullptr);
    if (!need) return {};
    std::wstring buf(need, L'\0');
    DWORD got = GetFullPathNameW(p.c_str(), need, buf.data(), nullptr);
    if (!got || got >= need) return {};
    buf.resize(got);
    return buf;
}

std::wstring stripTrailingSlash(std::wstring p)
{
    while (p.size() > 3 && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    return p;
}

bool startsWithPrefixI(const std::wstring& full, const std::wstring& prefix)
{
    if (full.size() < prefix.size()) return false;
    return CompareStringOrdinal(full.c_str(), (int)prefix.size(), prefix.c_str(), (int)prefix.size(), TRUE) == CSTR_EQUAL;
}

bool isStrictDescendant(const std::wstring& targetCanon, const std::wstring& parentCanon)
{
    if (targetCanon.empty() || parentCanon.empty()) return false;
    std::wstring prefix = parentCanon;
    if (prefix.back() != L'\\') prefix += L'\\';
    return targetCanon.size() > prefix.size() && startsWithPrefixI(targetCanon, prefix);
}

// Defense in depth: only targets strictly inside `<mods>\.staging\` or `<mods>\.trash\`
// may ever be deleted — never the mods root itself, nor `.staging` / `.trash` themselves.
bool isAllowedDeleteTarget(const std::wstring& target, const std::wstring& modsRoot)
{
    std::wstring modsCanon = stripTrailingSlash(canonicalPath(modsRoot));
    std::wstring targetCanon = stripTrailingSlash(canonicalPath(target));
    if (modsCanon.empty() || targetCanon.empty()) return false;
    if (CompareStringOrdinal(targetCanon.c_str(), -1, modsCanon.c_str(), -1, TRUE) == CSTR_EQUAL)
        return false;
    return isStrictDescendant(targetCanon, modsCanon + L"\\.staging") ||
           isStrictDescendant(targetCanon, modsCanon + L"\\.trash");
}

// Pure Win32 recursive delete: unlinks directory junctions/symlinks without recursing
// into their target, including when the root itself is a reparse point.
bool removeTreeImpl(const std::wstring& dir)
{
    DWORD attr = GetFileAttributesW(dir.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) return true;
    if (attr & FILE_ATTRIBUTE_DIRECTORY) {
        if (attr & FILE_ATTRIBUTE_REPARSE_POINT)
            return RemoveDirectoryW(dir.c_str()) != 0;
    } else {
        if (!(attr & FILE_ATTRIBUTE_REPARSE_POINT))
            SetFileAttributesW(dir.c_str(), FILE_ATTRIBUTE_NORMAL);
        return DeleteFileW(dir.c_str()) != 0;
    }
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    bool ok = true;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            std::wstring child = dir + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                    if (!RemoveDirectoryW(child.c_str())) ok = false;
                } else if (!removeTreeImpl(child)) {
                    ok = false;
                }
            } else {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                    SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                if (!DeleteFileW(child.c_str())) ok = false;
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    SetFileAttributesW(dir.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (!RemoveDirectoryW(dir.c_str())) ok = false;
    return ok;
}

// Refused because something has the file or folder open: a scanner that opened what was just written lets go within moments.
bool fsBusyError(DWORD e) { return e == ERROR_ACCESS_DENIED || e == ERROR_SHARING_VIOLATION || e == ERROR_LOCK_VIOLATION; }

// The delete is tried again within kFsBusyRetryMs (a scanner holding a file that was just written); what is gone stays gone.
bool removeTreeSafe(const std::wstring& dir, const std::wstring& modsCanon)
{
    if (!isAllowedDeleteTarget(dir, modsCanon)) return false;
    const ULONGLONG start = GetTickCount64();
    for (DWORD wait = 10;; wait = std::min<DWORD>(wait * 2, 100)) {
        if (removeTreeImpl(dir)) return true;
        if (GetTickCount64() - start >= kFsBusyRetryMs) return false;
        Sleep(wait);
    }
}

bool createDirsForParent(const std::wstring& rootPrefix, const std::wstring& dst)
{
    size_t start = rootPrefix.size();
    while (start > 0 && rootPrefix[start - 1] == L'\\') --start;
    for (size_t p = start; (p = dst.find(L'\\', p + 1)) != std::wstring::npos;) {
        std::wstring sub = dst.substr(0, p);
        DWORD a = GetFileAttributesW(sub.c_str());
        if (a == INVALID_FILE_ATTRIBUTES) {
            if (!CreateDirectoryW(sub.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
                return false;
        } else if (!(a & FILE_ATTRIBUTE_DIRECTORY)) {
            return false;
        }
    }
    return true;
}

// A mod folder that holds a program (an MCP server, say) may have it running with the folder as its working directory.
// Windows then refuses to rename the folder, and to overwrite or delete the program's file, but lets each file be moved.

// The files and folders under `dir`, relative to it; a link is listed as a file (moved as itself, never followed), folders
// inner ones first.
bool listTree(const std::wstring& dir, const std::wstring& rel, std::vector<std::wstring>& files, std::vector<std::wstring>& dirs)
{
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + rel + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        std::wstring child = rel + L"\\" + fd.cFileName;
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            ok = listTree(dir, child, files, dirs);
            dirs.push_back(child);
        } else {
            files.push_back(child);
        }
    } while (ok && FindNextFileW(h, &fd));
    FindClose(h);
    return ok;
}

bool holdsProgram(const std::wstring& dir)
{
    const DWORD attr = GetFileAttributesW(dir.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) return false;   // a linked build folder is left alone
    std::vector<std::wstring> files, dirs;
    listTree(dir, L"", files, dirs);
    for (const std::wstring& f : files)
        if (f.size() > 4 && _wcsicmp(f.c_str() + f.size() - 4, L".exe") == 0) return true;
    return false;
}

// Moves every file of `live` into `parked` and every file of `staged` into `live`, or puts all of them back. mod.json goes
// out of `live` first and comes in last, and `staged` holds it under another name meanwhile: what a killed process leaves half
// way has no mod.json, so it is neither loaded nor applied. `rollbackFailed`: not everything could be put back.
bool swapFiles(const std::wstring& staged, const std::wstring& live, const std::wstring& parked, const MoveDirFn& move,
               bool& rollbackFailed)
{
    const std::wstring manifest = L"\\mod.json", held = L"\\mod.json.new";
    std::vector<std::wstring> oldFiles, oldDirs, newFiles, newDirs;
    if (!listTree(live, L"", oldFiles, oldDirs) || !listTree(staged, L"", newFiles, newDirs)) return false;
    auto isManifest = [&](const std::wstring& f) { return _wcsicmp(f.c_str(), manifest.c_str()) == 0; };
    std::stable_partition(oldFiles.begin(), oldFiles.end(), isManifest);
    newFiles.erase(std::remove_if(newFiles.begin(), newFiles.end(), isManifest), newFiles.end());

    std::vector<std::pair<std::wstring, std::wstring>> done;     // from, to
    auto step = [&](const std::wstring& from, const std::wstring& root, const std::wstring& to) {
        if (!createDirsForParent(root, to) || !move(from, to)) return false;
        done.emplace_back(from, to);
        return true;
    };
    const std::wstring trash = parked.substr(0, parked.find_last_of(L'\\'));
    bool ok = step(staged + manifest, staged, staged + held);
    for (size_t i = 0; ok && i < oldFiles.size(); ++i) ok = step(live + oldFiles[i], trash, parked + oldFiles[i]);
    // a folder of the old version may stand where a file of the new one goes
    if (ok) for (const std::wstring& d : oldDirs) RemoveDirectoryW((live + d).c_str());
    for (size_t i = 0; ok && i < newFiles.size(); ++i) ok = step(staged + newFiles[i], live, live + newFiles[i]);
    if (ok) ok = step(staged + held, live, live + manifest);
    if (ok) return true;

    // Undone in reverse order: the old mod.json comes back last, and not at all when something else did not.
    for (auto it = done.rbegin(); it != done.rend(); ++it) {
        if (rollbackFailed && _wcsicmp(it->first.c_str(), (live + manifest).c_str()) == 0) continue;
        // an emptied folder of the old version was removed above
        if (!createDirsForParent(live, it->first) || !move(it->second, it->first)) rollbackFailed = true;
    }
    return false;
}

// The mod id of a folder name in `.trash` (`<id>-<tick>-<pid>`); empty when the name is not one.
std::wstring parkedId(const std::wstring& name)
{
    size_t end = name.size();
    for (int part = 0; part < 2; ++part) {
        const size_t dash = name.find_last_of(L'-', end - 1);
        if (dash == std::wstring::npos || dash == 0 || dash + 1 >= end) return {};
        if (name.find_first_not_of(L"0123456789", dash + 1) < end) return {};
        end = dash;
    }
    return name.substr(0, end);
}

// What earlier installs and uninstalls could not delete: a program that was still running. A parked folder goes when its
// mod is in place again, or when only the remains of a delete are left of it (no mod.json): else it may be the only copy
// (a failed roll back, a process that died in the middle of a swap). No retry: what is still in use waits for the next time.
void sweepTrash(const std::wstring& modsCanon)
{
    const std::wstring trash = modsCanon + L"\\.trash";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((trash + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        const std::wstring id = parkedId(fd.cFileName);
        if (id.empty()) continue;
        const std::wstring dir = trash + L"\\" + fd.cFileName;
        const auto exists = [](const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; };
        if (!exists(modsCanon + L"\\" + id + L"\\mod.json") && exists(dir + L"\\mod.json")) continue;
        if (isAllowedDeleteTarget(dir, modsCanon)) removeTreeImpl(dir);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

struct ParsedVersion {
    bool ok = false;
    std::vector<uint64_t> nums;
    std::vector<std::string> pre;  // pre-release identifiers ("beta.2" -> "beta", "2"); empty for a plain release
};

bool allDigits(const std::string& s)
{
    if (s.empty()) return false;
    for (char ch : s) if (!std::isdigit((unsigned char)ch)) return false;
    return true;
}

bool identChars(const std::string& s, bool dotsAllowed)
{
    if (s.empty()) return false;
    for (char ch : s)
        if (!std::isalnum((unsigned char)ch) && ch != '-' && !(dotsAllowed && ch == '.')) return false;
    return true;
}

// Numbers longer than 18 digits do not fit a comparison: such a version is not ranked at all (ok stays false).
bool parseNumber(const std::string& digits, uint64_t& out)
{
    if (!allDigits(digits) || digits.size() > 18) return false;
    out = 0;
    for (char ch : digits) out = out * 10 + (uint64_t)(ch - '0');
    return true;
}

// "1.2.3", optional "v", optional "-pre.release.ids", optional "+build". Anything else (a stray suffix, an empty part,
// a trailing dot, a number too long to compare) is not a version we can rank.
ParsedVersion parseVersion(const std::string& in)
{
    ParsedVersion v;
    size_t b = 0, e = in.size();
    while (b < e && std::isspace((unsigned char)in[b])) ++b;
    while (e > b && std::isspace((unsigned char)in[e - 1])) --e;
    std::string s = in.substr(b, e - b);
    if (s.size() > 1 && (s[0] == 'v' || s[0] == 'V') && std::isdigit((unsigned char)s[1])) s.erase(0, 1);
    size_t i = 0;
    for (;;) {
        size_t j = i;
        while (j < s.size() && std::isdigit((unsigned char)s[j])) ++j;
        uint64_t n = 0;
        if (!parseNumber(s.substr(i, j - i), n)) return v;
        v.nums.push_back(n);
        i = j;
        if (i < s.size() && s[i] == '.') ++i;
        else break;
    }
    std::string rest = s.substr(i);
    std::string build;
    if (size_t plus = rest.find('+'); plus != std::string::npos) { build = rest.substr(plus + 1); rest.erase(plus); if (!identChars(build, true)) return v; }
    if (!rest.empty()) {
        if (rest[0] != '-') return v;
        rest.erase(0, 1);
        for (size_t p = 0; p <= rest.size();) {
            size_t d = rest.find('.', p);
            if (d == std::string::npos) d = rest.size();
            std::string id = rest.substr(p, d - p);
            uint64_t n;
            if (!identChars(id, false) || (allDigits(id) && !parseNumber(id, n))) return v;
            v.pre.push_back(id);
            p = d + 1;
        }
    }
    v.ok = true;
    return v;
}

// SemVer 11: numeric identifiers by value, below alphanumeric ones; those by ASCII order; a shorter list is lower.
VersionOrder comparePre(const std::vector<std::string>& a, const std::vector<std::string>& b)
{
    if (a.empty() != b.empty()) return a.empty() ? VersionOrder::Newer : VersionOrder::Older;   // 1.0.0 is above 1.0.0-beta
    for (size_t i = 0; i < a.size() && i < b.size(); ++i) {
        if (a[i] == b[i]) continue;
        bool an = allDigits(a[i]), bn = allDigits(b[i]);
        int c;
        if (an && bn) { uint64_t x = 0, y = 0; parseNumber(a[i], x); parseNumber(b[i], y); c = x < y ? -1 : x > y ? 1 : 0; }
        else if (an != bn) c = an ? -1 : 1;
        else c = a[i] < b[i] ? -1 : 1;
        if (c) return c < 0 ? VersionOrder::Older : VersionOrder::Newer;
    }
    if (a.size() == b.size()) return VersionOrder::Same;
    return a.size() < b.size() ? VersionOrder::Older : VersionOrder::Newer;
}

// A mod.json read from disk: it exists, is not too large and parses to an object. `why` says what is wrong otherwise.
bool readModJson(const std::wstring& path, json::Value& v, std::string& why)
{
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) { why = "no mod.json"; return false; }
    std::string text;
    char buf[4096];
    size_t got;
    while (text.size() <= kMaxModJsonBytes && (got = fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, got);
    fclose(f);
    if (text.size() > kMaxModJsonBytes) { why = "mod.json is too large"; return false; }
    std::string je;
    if (!json::parse(text, v, je) || v.kind != json::Value::Obj) {
        why = "mod.json: " + (je.empty() ? "root must be an object" : je);
        return false;
    }
    return true;
}

// "name" (en + optional zh) and "version" of an installed mod's mod.json; empty when missing, too large or not JSON.
void readManifestFields(const std::wstring& path, std::string& name, std::string& nameZh, std::string& version)
{
    json::Value v;
    std::string why;
    if (!readModJson(path, v, why)) return;
    json::textPair(v["name"], name, nameZh);
    if (name.empty()) name = nameZh;
    version = v["version"].str();
}

// A zip's own text (name, version, author) as it may stand inside a question: control characters, line separators and invisible /
// bidi marks become spaces (it stays on one line and cannot reorder what follows), runs of spaces collapse, and it is cut at
// `maxBytes` on a character boundary with an ellipsis.
std::string shownText(const std::string& in, size_t maxBytes)
{
    std::string out;
    bool space = true;                  // true at the start: leading blanks are dropped
    for (size_t i = 0; i < in.size();) {
        unsigned char c = (unsigned char)in[i];
        unsigned char b = i + 1 < in.size() ? (unsigned char)in[i + 1] : 0;
        unsigned char d = i + 2 < in.size() ? (unsigned char)in[i + 2] : 0;
        size_t len = 1;
        bool blank = c <= 0x20 || c == 0x7F;
        if (c == 0xC2 && b >= 0x80 && b <= 0x9F) { blank = true; len = 2; }                                        // C1 controls
        else if (c == 0xE2 && b == 0x80 && ((d >= 0x8B && d <= 0x8F) || (d >= 0xA8 && d <= 0xAE))) { blank = true; len = 3; }   // zero-width, LRM / RLM, line / paragraph separator, bidi embeddings and overrides
        else if (c == 0xE2 && b == 0x81 && d >= 0xA0 && d <= 0xA9) { blank = true; len = 3; }                      // word joiner, invisible operators, isolates
        else if (c == 0xEF && b == 0xBB && d == 0xBF) { blank = true; len = 3; }                                   // BOM / zero-width no-break space
        if (blank) {
            if (!space) out.push_back(' ');
            space = true;
        } else {
            out.append(in, i, len);
            space = false;
        }
        i += len;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (out.size() > maxBytes) {
        size_t cut = maxBytes;
        while (cut > 0 && ((unsigned char)out[cut] & 0xC0) == 0x80) --cut;
        out.resize(cut);
        while (!out.empty() && out.back() == ' ') out.pop_back();
        out += "\xE2\x80\xA6";
    }
    return out;
}

std::string displayLabel(const InstallZipResult& res, bool zh)
{
    const std::string& chosen = (zh && !res.nameZh.empty()) ? res.nameZh : res.name;
    std::string label = !chosen.empty() ? chosen : res.id;
    if (!res.version.empty()) label += " v" + res.version;
    return label;
}

} // namespace

bool moveDirRetrying(const std::wstring& from, const std::wstring& to)
{
    const ULONGLONG start = GetTickCount64();
    for (DWORD wait = 10;; wait = std::min<DWORD>(wait * 2, 100)) {
        if (MoveFileExW(from.c_str(), to.c_str(), 0)) return true;
        DWORD e = GetLastError();
        if (!fsBusyError(e) || GetTickCount64() - start >= kFsBusyRetryMs) {
            SetLastError(e);
            return false;
        }
        Sleep(wait);
    }
}

bool swapStagedFolder(const std::wstring& modsRoot, const std::wstring& staged, const std::wstring& live,
                      std::string* error, bool* rollbackFailed, const MoveDirFn& moveFn)
{
    if (error) error->clear();
    if (rollbackFailed) *rollbackFailed = false;
    std::wstring modsCanon = stripTrailingSlash(canonicalPath(modsRoot));
    if (modsCanon.empty()) {
        if (error) *error = "invalid mods folder";
        return false;
    }
    auto doMove = [&](const std::wstring& from, const std::wstring& to) {
        return moveFn ? moveFn(from, to) : moveDirRetrying(from, to);
    };

    std::wstring trash = modsCanon + L"\\.trash";
    CreateDirectoryW(trash.c_str(), nullptr);
    size_t sep = live.find_last_of(L"\\/");
    std::wstring leaf = sep == std::wstring::npos ? live : live.substr(sep + 1);
    std::wstring old = trash + L"\\" + leaf + L"-" + std::to_wstring(GetTickCount64()) +
                       L"-" + std::to_wstring(GetCurrentProcessId());
    bool hadOld = GetFileAttributesW(live.c_str()) != INVALID_FILE_ATTRIBUTES;
    auto stuck = [&] {
        if (rollbackFailed) *rollbackFailed = true;
        if (error)
            *error = "could not replace the existing mod folder and rollback failed; previous folder left at " +
                     wideToUtf8(old);
    };
    if (hadOld && !doMove(live, old)) {
        // The folder is held, perhaps only as the working directory of a program in it: then its files move one by one.
        if (!holdsProgram(live)) return false;
        bool left = false;
        if (!swapFiles(staged, live, old, doMove, left)) {
            if (left) stuck();
            else removeTreeSafe(old, modsCanon);
            return false;
        }
        removeTreeSafe(staged, modsCanon);
    } else if (!doMove(staged, live)) {
        if (hadOld && !doMove(old, live)) stuck();
        return false;
    }
    if (hadOld) removeTreeSafe(old, modsCanon);      // a running program's file stays behind: sweepTrash
    return true;
}

bool dropStagedUpdate(const std::wstring& modsRoot, const std::string& id)
{
    if (!validModId(id)) return false;
    std::wstring modsCanon = stripTrailingSlash(canonicalPath(modsRoot));
    if (modsCanon.empty()) return false;
    std::wstring staged = modsCanon + L"\\.staging\\" + utf8ToWide(id);
    if (GetFileAttributesW(staged.c_str()) == INVALID_FILE_ATTRIBUTES) return true;
    removeTreeSafe(staged, modsCanon);
    return GetFileAttributesW(staged.c_str()) == INVALID_FILE_ATTRIBUTES;
}

RemoveOutcome removeModFolder(const std::wstring& modsRoot, const std::string& id, const MoveDirFn& moveFn)
{
    RemoveOutcome r;
    if (!validModId(id)) { r.error = "invalid mod id '" + id + "'"; return r; }
    std::wstring modsCanon = stripTrailingSlash(canonicalPath(modsRoot));
    if (modsCanon.empty()) { r.error = "invalid mods folder"; return r; }
    std::wstring idW = utf8ToWide(id);

    // The staged update first: whatever happens to the folder, it must not come back at the next start.
    std::wstring staged = modsCanon + L"\\.staging\\" + idW;
    if (GetFileAttributesW(staged.c_str()) != INVALID_FILE_ATTRIBUTES) {
        r.stagedDropped = dropStagedUpdate(modsCanon, id);
        if (!r.stagedDropped) r.error = "staged update could not be deleted; ";
    }

    std::wstring live = modsCanon + L"\\" + idW;
    DWORD attr = GetFileAttributesW(live.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        r.wasMissing = true;
        r.result = RemoveResult::Removed;
        return r;
    }
    std::wstring trash = modsCanon + L"\\.trash";
    CreateDirectoryW(trash.c_str(), nullptr);
    std::wstring parked = trash + L"\\" + idW + L"-" + std::to_wstring(GetTickCount64()) + L"-" +
                          std::to_wstring(GetCurrentProcessId());
    bool moved = moveFn ? moveFn(live, parked) : moveDirRetrying(live, parked);
    if (!moved) {
        r.result = RemoveResult::InUse;
        r.error += "the mod folder could not be moved (a file in it is in use)";
        return r;
    }
    r.result = RemoveResult::Removed;
    if (!removeTreeSafe(parked, modsCanon) || GetFileAttributesW(parked.c_str()) != INVALID_FILE_ATTRIBUTES) {
        r.leftover = true;
        r.error += "some files stayed in " + wideToUtf8(parked);
    }
    return r;
}

VersionOrder compareModVersions(const std::string& incoming, const std::string& installed)
{
    ParsedVersion a = parseVersion(incoming), b = parseVersion(installed);
    if (!a.ok || !b.ok) {
        if (incoming.empty() || installed.empty()) return VersionOrder::Unknown;
        return lowerAscii(incoming) == lowerAscii(installed) ? VersionOrder::Same : VersionOrder::Unknown;
    }
    size_t n = std::max(a.nums.size(), b.nums.size());
    for (size_t i = 0; i < n; ++i) {
        uint64_t x = i < a.nums.size() ? a.nums[i] : 0, y = i < b.nums.size() ? b.nums[i] : 0;
        if (x != y) return x < y ? VersionOrder::Older : VersionOrder::Newer;
    }
    return comparePre(a.pre, b.pre);
}

OverwritePrompt formatOverwritePrompt(const OverwriteInfo& info, bool zh)
{
    OverwritePrompt p;
    const std::string& picked = (zh && !info.nameZh.empty()) ? info.nameZh : info.name;
    std::string shown = picked.empty() ? info.id : picked;
    std::string name = zh ? "\xE2\x80\x9C" + shown + "\xE2\x80\x9D" : "\"" + shown + "\"";
    const std::string& oldV = info.installedVersion;
    const std::string& newV = info.incomingVersion;
    switch (info.order) {
    case VersionOrder::Older:
        p.warning = true;
        p.cancelFirst = true;
        p.text = zh
            ? "\xE8\xAD\xA6\xE5\x91\x8A\xEF\xBC\x9A\xE8\xA6\x81\xE5\xAE\x89\xE8\xA3\x85\xE7\x9A\x84\xE7\x89\x88\xE6\x9C\xAC " + newV + " \xE6\xAF\x94\xE5\xB7\xB2\xE5\xAE\x89\xE8\xA3\x85\xE7\x9A\x84 " + name + " \xE7\x89\x88\xE6\x9C\xAC " + oldV +
              " \xE6\x97\xA7\xE3\x80\x82\xE4\xBB\x8D\xE8\xA6\x81\xE5\xAE\x89\xE8\xA3\x85\xE5\x90\x97\xEF\xBC\x9F"
            : "Warning: version " + newV + " is older than the installed version " + oldV + " of " + name +
              ". Install it anyway?";
        p.confirmButton = zh ? "\xE5\xAE\x89\xE8\xA3\x85\xE6\x97\xA7\xE7\x89\x88\xE6\x9C\xAC" : "Install Older Version";
        break;
    case VersionOrder::Same:
        if (oldV != newV)      // equal by the comparison but written differently: show both as they are
            p.text = zh
                ? name + " \xE5\xB7\xB2\xE5\xAE\x89\xE8\xA3\x85\xE7\x89\x88\xE6\x9C\xAC " + oldV + "\xEF\xBC\x8C\xE5\xAE\x89\xE8\xA3\x85\xE5\x8C\x85\xE6\x98\xAF " + newV + "\xE3\x80\x82\xE8\xA6\x81\xE9\x87\x8D\xE6\x96\xB0\xE5\xAE\x89\xE8\xA3\x85\xE5\x90\x97\xEF\xBC\x9F"
                : name + " version " + oldV + " is installed; the package is " + newV + ". Install it again?";
        else
            p.text = zh
                ? name + " \xE7\x9A\x84\xE7\x89\x88\xE6\x9C\xAC " + oldV + " \xE5\xB7\xB2\xE5\xAE\x89\xE8\xA3\x85\xE3\x80\x82\xE8\xA6\x81\xE9\x87\x8D\xE6\x96\xB0\xE5\xAE\x89\xE8\xA3\x85\xE5\x90\x97\xEF\xBC\x9F"
                : name + " version " + oldV + " is already installed. Install it again?";
        p.confirmButton = zh ? "\xE9\x87\x8D\xE6\x96\xB0\xE5\xAE\x89\xE8\xA3\x85" : "Reinstall";
        break;
    default: {
        std::string installed = oldV.empty() ? std::string(zh ? "\xE7\x89\x88\xE6\x9C\xAC\xE6\x9C\xAA\xE7\x9F\xA5" : "version unknown")
                                             : (zh ? "\xE7\x89\x88\xE6\x9C\xAC " : "version ") + oldV;
        std::string incoming = newV.empty() ? std::string(zh ? "\xE8\xBF\x99\xE4\xB8\xAA\xE5\xAE\x89\xE8\xA3\x85\xE5\x8C\x85" : "this package")
                                            : (zh ? "\xE7\x89\x88\xE6\x9C\xAC " : "version ") + newV;
        p.text = zh
            ? name + " \xE5\xB7\xB2\xE5\xAE\x89\xE8\xA3\x85\xEF\xBC\x88" + installed + "\xEF\xBC\x89\xE3\x80\x82\xE8\xA6\x81\xE6\x9B\xBF\xE6\x8D\xA2\xE4\xB8\xBA" + incoming + "\xE5\x90\x97\xEF\xBC\x9F"
            : name + " is already installed (" + installed + "). Replace it with " + incoming + "?";
        p.confirmButton = zh ? "\xE6\x9B\xBF\xE6\x8D\xA2" : "Replace";
        break;
    }
    }
    p.cancelButton = zh ? "\xE5\x8F\x96\xE6\xB6\x88" : "Cancel";
    return p;
}

unsigned overwriteFallbackBoxStyle(const OverwritePrompt& q)
{
    // OK / Cancel (Esc and the X answer Cancel); a downgrade also defaults to Cancel.
    return MB_OKCANCEL | MB_TOPMOST | (q.warning ? MB_ICONWARNING | MB_DEFBUTTON2 : MB_ICONQUESTION);
}

bool overwriteFallbackAccepted(int boxResult) { return boxResult == IDOK; }

TrustPrompt formatTrustPrompt(const TrustInfo& info, bool zh)
{
    TrustPrompt p;
    std::string shown = shownText((zh && !info.nameZh.empty()) ? info.nameZh : info.name, 100);
    if (shown.empty()) shown = shownText(info.id, 64);
    const std::string version = shownText(info.version, 40);
    const std::string author = shownText(info.author, 80);
    // "Name" version 1.2.0 by Author  /  “名称”版本 1.2.0（作者：Author）; version and author only when mod.json gives them.
    std::string what = zh ? "\xE2\x80\x9C" + shown + "\xE2\x80\x9D" : "\"" + shown + "\"";
    if (!version.empty()) what += (zh ? "\xE7\x89\x88\xE6\x9C\xAC " : " version ") + version;
    if (!author.empty()) what += zh ? "\xEF\xBC\x88\xE4\xBD\x9C\xE8\x80\x85\xEF\xBC\x9A" + author + "\xEF\xBC\x89" : " by " + author;
    p.text = zh
        ? "\xE8\xA6\x81\xE5\xAE\x89\xE8\xA3\x85" + what + "\xE5\x90\x97\xEF\xBC\x9F\n\n"
          "Mod \xE6\x98\xAF\xE5\x8F\xAF\xE6\x89\xA7\xE8\xA1\x8C\xE4\xBB\xA3\xE7\xA0\x81\xEF\xBC\x8C\xE4\xBC\x9A\xE4\xBB\xA5\xE4\xBD\xA0\xE7\x9A\x84\xE6\x9D\x83\xE9\x99\x90\xE5\x9C\xA8 Cubase \xE9\x87\x8C\xE8\xBF\x90\xE8\xA1\x8C\xE3\x80\x82"
          "\xE8\xAF\xB7\xE5\x8F\xAA\xE5\xAE\x89\xE8\xA3\x85\xE6\x9D\xA5\xE8\x87\xAA\xE4\xBD\xA0\xE4\xBF\xA1\xE4\xBB\xBB\xE7\x9A\x84\xE6\x9D\xA5\xE6\xBA\x90\xE7\x9A\x84 Mod\xE3\x80\x82"
        : "Install " + what + "?\n\n"
          "A mod is executable code that runs inside Cubase with your rights. Install mods only from sources you trust.";
    p.confirmButton = zh ? "\xE5\xAE\x89\xE8\xA3\x85" : "Install";
    p.cancelButton = zh ? "\xE5\x8F\x96\xE6\xB6\x88" : "Cancel";
    return p;
}

unsigned trustFallbackBoxStyle() { return MB_OKCANCEL | MB_TOPMOST | MB_ICONWARNING | MB_DEFBUTTON2; }

bool trustFallbackAccepted(int boxResult) { return boxResult == IDOK; }

bool reservedModId(const std::string& id)
{
    std::string s = lowerAscii(id);
    std::string p = product::kId;
    return s == p || s.rfind(p + ".", 0) == 0;
}

bool validModId(const std::string& id)
{
    if (reservedModId(id)) return false;
    if (id.empty() || id.size() > 64 || id == "." || id == ".." || id.back() == '.') return false;
    if (!std::isalnum((unsigned char)id[0])) return false;
    for (char ch : id)
        if (!std::isalnum((unsigned char)ch) && ch != '-' && ch != '_' && ch != '.') return false;
    return !reservedDosName(id);
}

bool validPathSegment(const std::string& s)
{
    if (s.empty() || s == "." || s == ".." || s.back() == '.' || s.back() == ' ') return false;
    for (unsigned char ch : s)
        if (ch < 32 || ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|')
            return false;
    return !reservedDosName(s);
}

namespace {

// The final path of an open handle (links resolved), without the "\\?\" prefix; empty when it cannot be read.
std::wstring finalPathOf(HANDLE h)
{
    std::wstring buf(MAX_PATH, L'\0');
    DWORD n = GetFinalPathNameByHandleW(h, buf.data(), (DWORD)buf.size(), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (n >= buf.size()) {
        buf.assign(n + 1, L'\0');
        n = GetFinalPathNameByHandleW(h, buf.data(), (DWORD)buf.size(), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    }
    if (n == 0 || n >= buf.size()) return {};
    buf.resize(n);
    if (buf.rfind(L"\\\\?\\UNC\\", 0) == 0) return L"\\\\" + buf.substr(8);
    if (buf.rfind(L"\\\\?\\", 0) == 0) return buf.substr(4);
    return buf;
}

} // namespace

std::wstring modIntroPage(const std::wstring& modDir, std::string* why)
{
    auto none = [&](const char* w) { if (why) *why = w; return std::wstring(); };
    if (modDir.empty()) return none("the mod has no folder");
    constexpr DWORD kShare = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    HANDLE dir = CreateFileW(modDir.c_str(), FILE_READ_ATTRIBUTES, kShare, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (dir == INVALID_HANDLE_VALUE) return none("the mod folder cannot be opened");
    std::wstring root = finalPathOf(dir);
    CloseHandle(dir);
    if (root.empty()) return none("the mod folder has no final path");
    HANDLE f = CreateFileW((modDir + L"\\docs\\index.html").c_str(), FILE_READ_ATTRIBUTES, kShare, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);   // also opens a folder: told apart below
    if (f == INVALID_HANDLE_VALUE) return none("docs\\index.html is not there");
    BY_HANDLE_FILE_INFORMATION info{};
    const bool isFile = GetFileInformationByHandle(f, &info) && !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    std::wstring page = finalPathOf(f);
    CloseHandle(f);
    if (!isFile) return none("docs\\index.html is not a file");
    if (page.empty()) return none("docs\\index.html has no final path");
    if (!isStrictDescendant(page, stripTrailingSlash(root))) return none("docs\\index.html resolves outside the mod folder");
    return page;
}

InstallZipResult installZipTo(const std::wstring& zipPath, const std::wstring& modsRoot,
                              const InstallZipOptions& opts)
{
    InstallZipResult res;
    FILE* fp = _wfopen(zipPath.c_str(), L"rb");
    if (!fp) {
        res.error = "cannot open file";
        return res;
    }
    if (_fseeki64(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        res.error = "cannot read file";
        return res;
    }
    __int64 fileSize = _ftelli64(fp);
    if (fileSize <= 0 || _fseeki64(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        res.error = "not a zip file";
        return res;
    }

    mz_zip_archive z{};
    if (!mz_zip_reader_init_cfile(&z, fp, (mz_uint64)fileSize, 0)) {
        fclose(fp);
        res.error = "not a zip file";
        return res;
    }

    std::string err, top, author;
    mz_uint n = mz_zip_reader_get_num_files(&z);
    if (n > opts.maxEntries) err = "zip has too many entries";

    uint64_t totalUncomp = 0;
    int modJsonIndex = -1;
    uint64_t modJsonSize = 0;

    // Pass 1: validate every entry (single top folder named after mod.json "id", safe path
    // segments, uncompressed size cap) and locate <top>/mod.json after '\' -> '/' normalization
    // so archives created with Windows backslash separators (e.g. PowerShell Compress-Archive) work.
    for (mz_uint i = 0; i < n && err.empty(); ++i) {
        mz_zip_archive_file_stat st{};
        if (!mz_zip_reader_file_stat(&z, i, &st)) { err = "corrupt entry"; break; }
        if (st.m_uncomp_size > opts.maxUncompressedBytes - totalUncomp) {
            err = "zip exceeds uncompressed size limit";
            break;
        }
        totalUncomp += st.m_uncomp_size;

        std::string s = st.m_filename;
        std::replace(s.begin(), s.end(), '\\', '/');
        if (s.empty() || s[0] == '/') { err = "absolute path in zip"; break; }
        bool isDir = st.m_is_directory != 0 || s.back() == '/';

        size_t slash = s.find('/');
        if (slash == std::string::npos) {
            if (!isDir) { err = "files must be inside one top folder"; break; }
            if (top.empty()) top = s;
            else if (top != s) { err = "zip has more than one top folder"; break; }
            continue;
        }

        std::string first = s.substr(0, slash);
        if (top.empty()) top = first;
        else if (top != first) { err = "zip has more than one top folder"; break; }

        std::string rest = s.substr(slash + 1);
        if (!rest.empty() && rest.back() == '/') rest.pop_back();
        for (size_t p = 0; !rest.empty() && p <= rest.size();) {
            size_t e = rest.find('/', p);
            if (e == std::string::npos) e = rest.size();
            if (!validPathSegment(rest.substr(p, e - p))) { err = "unsafe path in zip: " + s; break; }
            p = e + 1;
        }
        if (err.empty() && !isDir && lowerAscii(rest) == "mod.json") {
            // Two manifests would let the question read one and the extraction keep the other.
            if (modJsonIndex >= 0) { err = "zip has more than one mod.json"; break; }
            modJsonIndex = (int)i;
            modJsonSize = st.m_uncomp_size;
        }
    }

    if (err.empty() && top.empty()) err = "empty zip";
    if (err.empty() && !validModId(top)) err = "invalid mod id '" + top + "' (use letters, digits, - _ .)";
    if (err.empty() && modJsonIndex < 0) err = "no " + top + "/mod.json";
    if (err.empty() && modJsonSize > kMaxModJsonBytes) err = "mod.json is too large";

    if (err.empty()) {
        size_t len = 0;
        void* p = mz_zip_reader_extract_to_heap(&z, (mz_uint)modJsonIndex, &len, 0);
        if (!p) {
            err = "no " + top + "/mod.json";
        } else {
            json::Value v;
            std::string je;
            if (!json::parse(std::string((const char*)p, len), v, je) || v.kind != json::Value::Obj) {
                err = "mod.json: " + (je.empty() ? "root must be an object" : je);
            } else if (v["id"].str() != top) {
                err = "mod.json id '" + v["id"].str() + "' does not match folder '" + top + "'";
            } else {
                json::textPair(v["name"], res.name, res.nameZh);
                if (res.name.empty()) res.name = res.nameZh;
                res.version = v["version"].str();
                author = v["author"].str();
                res.minCubays = v["minCubays"].str();
                while (!res.minCubays.empty() && std::isspace((unsigned char)res.minCubays.back())) res.minCubays.pop_back();
                size_t lead = 0;
                while (lead < res.minCubays.size() && std::isspace((unsigned char)res.minCubays[lead])) ++lead;
                res.minCubays.erase(0, lead);
            }
            mz_free(p);
        }
    }
    if (err.empty() && !opts.expectId.empty() && top != opts.expectId)
        err = "this zip is the mod '" + top + "', not '" + opts.expectId + "'";
    if (err.empty() && !res.minCubays.empty() && opts.checkMinCubays) err = opts.checkMinCubays(res.minCubays);

    bool cancelled = false;
    // A mod is executable code: the question comes first, once the zip is known to be one (so it can name the mod) and before
    // the overwrite question or any folder is made. A cancel stops here with nothing written.
    if (err.empty() && opts.confirmTrust) {
        TrustInfo info;
        info.id = top;
        info.name = res.name;
        info.nameZh = res.nameZh;
        info.version = res.version;
        info.author = author;
        cancelled = !opts.confirmTrust(info);
    }

    std::wstring modsCanon;
    std::wstring staged;        // .staging\<id>: a finished staging, which the next start moves in
    std::wstring work;          // .staging\.<id>.tmp: the extraction goes here, so a half-written folder is never taken for a staging
    std::wstring stagedPrefix;
    bool createdWork = false;
    if (err.empty() && !cancelled) {
        // Only build a staging path after `top` passed validModId (rejects `.`, `..`, dot-only, etc.).
        modsCanon = stripTrailingSlash(canonicalPath(modsRoot));
        if (modsCanon.empty()) {
            err = "invalid mods folder";
        } else {
            // An installed mod with this id: ask before touching it (nothing is staged or written yet).
            std::wstring liveDir = modsCanon + L"\\" + utf8ToWide(top);
            if (GetFileAttributesW(liveDir.c_str()) != INVALID_FILE_ATTRIBUTES) {
                std::string installedName, installedNameZh;
                readManifestFields(liveDir + L"\\mod.json", installedName, installedNameZh, res.previousVersion);
                if (opts.confirmOverwrite) {
                    OverwriteInfo info;
                    info.id = top;
                    info.name = !res.name.empty() ? res.name : !installedName.empty() ? installedName : top;
                    info.nameZh = !res.nameZh.empty() ? res.nameZh : installedNameZh;
                    info.installedVersion = res.previousVersion;
                    info.incomingVersion = res.version;
                    info.order = compareModVersions(res.version, res.previousVersion);
                    cancelled = !opts.confirmOverwrite(info);
                }
            }
        }
        if (!cancelled && err.empty()) {
            CreateDirectoryW(modsCanon.c_str(), nullptr);
            std::wstring stagingRoot = modsCanon + L"\\.staging";
            CreateDirectoryW(stagingRoot.c_str(), nullptr);
            staged = stagingRoot + L"\\" + utf8ToWide(top);
            work = stagingRoot + L"\\." + utf8ToWide(top) + L".tmp";
            if (!isAllowedDeleteTarget(staged, modsCanon) || !isAllowedDeleteTarget(work, modsCanon)) {
                err = "invalid staging path";
            } else {
                removeTreeSafe(staged, modsCanon);      // an earlier staging of this mod is stale from here on
                removeTreeSafe(work, modsCanon);
                if (!CreateDirectoryW(work.c_str(), nullptr)) {
                    err = "cannot create staging folder";
                } else {
                    createdWork = true;
                    stagedPrefix = canonicalPath(work);
                    if (stagedPrefix.empty()) err = "cannot resolve staging folder";
                    else if (stagedPrefix.back() != L'\\') stagedPrefix += L'\\';
                }
            }
        }
    }

    // Pass 2: stream every entry directly to disk under the staging folder.
    for (mz_uint i = 0; i < n && err.empty() && !cancelled; ++i) {
        if (opts.cancel && opts.cancel->load()) { cancelled = true; break; }
        mz_zip_archive_file_stat st{};
        if (!mz_zip_reader_file_stat(&z, i, &st)) { err = "corrupt entry"; break; }
        std::string rel = st.m_filename;
        std::replace(rel.begin(), rel.end(), '\\', '/');
        bool isDir = st.m_is_directory != 0 || (!rel.empty() && rel.back() == '/');
        if (rel.size() <= top.size() + 1) continue;
        rel = rel.substr(top.size() + 1);
        while (!rel.empty() && rel.back() == '/') rel.pop_back();
        if (rel.empty()) continue;

        std::wstring dst = stagedPrefix + utf8ToWide(rel);
        std::replace(dst.begin(), dst.end(), L'/', L'\\');
        std::wstring full = canonicalPath(dst);
        if (full.empty() || !startsWithPrefixI(full, stagedPrefix)) {
            err = "unsafe path in zip: " + rel;
            break;
        }
        if (!createDirsForParent(stagedPrefix, full)) {
            err = "cannot create folder: " + rel;
            break;
        }
        if (isDir) {
            CreateDirectoryW(full.c_str(), nullptr);
            continue;
        }
        FILE* out = _wfopen(full.c_str(), L"wb");
        if (!out) { err = "write failed: " + rel; break; }
        bool extracted = mz_zip_reader_extract_to_cfile(&z, i, out, 0) != 0;
        bool flushOk = fflush(out) == 0 && ferror(out) == 0;
        if (fclose(out) != 0) flushOk = false;
        if (!extracted) { err = "extract failed: " + rel; break; }
        if (!flushOk) { err = "write failed: " + rel; break; }
    }

    mz_zip_reader_end(&z);
    fclose(fp);

    if (err.empty() && !cancelled) {
        std::wstring live = modsCanon + L"\\" + utf8ToWide(top);
        res.replaced = GetFileAttributesW(live.c_str()) != INVALID_FILE_ATTRIBUTES;
        std::string swapErr;
        bool rollbackFailed = false;
        // Only a complete extraction takes the name applyStagedInstallsIn looks for.
        auto keepStaged = [&] {
            if (moveDirRetrying(work, staged)) return true;
            removeTreeSafe(work, modsCanon);
            err = "cannot finish the staging folder";
            return false;
        };
        if (opts.stageOnly) {
            res.staged = keepStaged();      // it stays in .staging until the next start
        } else if (!swapStagedFolder(modsCanon, work, live, &swapErr, &rollbackFailed)) {
            if (rollbackFailed) {
                removeTreeSafe(work, modsCanon);
                err = swapErr;
            } else if (opts.isModLoaded && opts.isModLoaded(top)) {
                res.staged = keepStaged();
            } else {
                removeTreeSafe(work, modsCanon);
                err = swapErr.empty() ? "could not replace the existing mod folder" : swapErr;
            }
        }
    } else if (createdWork) {
        removeTreeSafe(work, modsCanon);
    }

    if (err.empty() && !cancelled) sweepTrash(modsCanon);
    if (err.empty()) res.id = top;
    else res.error = err;
    res.cancelled = cancelled;
    return res;
}

int applyStagedInstallsIn(const std::wstring& modsRoot,
                          const std::function<void(const std::string& id, bool applied, const std::string& detail)>& onEntry)
{
    std::wstring modsCanon = stripTrailingSlash(canonicalPath(modsRoot));
    if (modsCanon.empty()) return 0;
    sweepTrash(modsCanon);
    std::wstring stagingRoot = modsCanon + L"\\.staging";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((stagingRoot + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int applied = 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        std::wstring idW = fd.cFileName;
        if (idW[0] == L'.') {
            // An extraction that never finished (cancelled, Cubase quit, crash): never a staging, so it goes.
            if (idW.size() > 5 && idW.compare(idW.size() - 4, 4, L".tmp") == 0)
                removeTreeSafe(stagingRoot + L"\\" + idW, modsCanon);
            continue;
        }
        std::string id = wideToUtf8(idW);
        if (!validModId(id)) continue;
        // A folder that is not a complete extraction of this very mod must not replace the working one.
        json::Value manifest;
        std::string why;
        if (!readModJson(stagingRoot + L"\\" + idW + L"\\mod.json", manifest, why) || manifest["id"].str() != id) {
            if (why.empty()) why = "mod.json id '" + manifest["id"].str() + "' does not match the folder";
            removeTreeSafe(stagingRoot + L"\\" + idW, modsCanon);
            if (onEntry) onEntry(id, false, "incomplete staged folder refused and deleted (" + why + ")");
            continue;
        }
        std::string swapErr;
        bool rollbackFailed = false;
        bool ok = swapStagedFolder(modsCanon, stagingRoot + L"\\" + idW, modsCanon + L"\\" + idW,
                                   &swapErr, &rollbackFailed);
        if (ok) ++applied;
        if (onEntry) onEntry(id, ok, swapErr);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return applied;
}

InstallFeedback formatInstallFeedback(const InstallZipResult& res, bool existingNeedsRestart, bool zh,
                                      bool keptDisabled)
{
    InstallFeedback fb;
    if (!res.error.empty()) {
        fb.isError = true;
        fb.openLogOnSecondary = true;
        fb.canvasMessage = "Install failed: " + res.error;
        fb.dialogText = zh
            ? std::string("\xE6\x97\xA0\xE6\xB3\x95\xE4\xBB\x8E .zip \xE5\xAE\x89\xE8\xA3\x85 Mod\xEF\xBC\x9A") + res.error
            : "Could not install mod from .zip: " + res.error;
        fb.primaryButton = zh ? "\xE7\xA1\xAE\xE5\xAE\x9A" : "OK";
        fb.secondaryButton = zh ? "\xE6\x89\x93\xE5\xBC\x80\xE6\x97\xA5\xE5\xBF\x97" : "Open Log";
        return fb;
    }

    std::string label = displayLabel(res, zh);
    // An update names the version it replaced.
    std::string was = res.replaced && !res.previousVersion.empty() && res.previousVersion != res.version
                          ? (zh ? "\xEF\xBC\x88\xE5\x8E\x9F\xE7\x89\x88\xE6\x9C\xAC " : " (was ") + res.previousVersion +
                                (zh ? "\xEF\xBC\x89" : ")")
                          : std::string();
    fb.isError = false;
    fb.openLogOnSecondary = false;
    fb.primaryButton = zh ? "\xE7\xA1\xAE\xE5\xAE\x9A" : "OK";
    fb.secondaryButton = zh ? "Mods \xE6\x96\x87\xE4\xBB\xB6\xE5\xA4\xB9" : "Mods Folder";

    if (keptDisabled) {
        // The user had switched it off: the new files sit on disk and nothing loads until it is switched on.
        // It may still be loaded (hooks cannot be unloaded) or only staged: then the new files apply after a restart too.
        bool restart = res.staged || existingNeedsRestart;
        fb.canvasMessage = "Installed " + res.id + ". It stays disabled." + (restart ? " Restart Cubase to load the new version." : "");
        fb.dialogText = zh
            ? std::string("\xE5\xB7\xB2\xE5\xAE\x89\xE8\xA3\x85\xE2\x80\x9C") + label +
              "\xE2\x80\x9D" + was + "\xE3\x80\x82\xE5\xAE\x83\xE4\xBB\x8D\xE4\xBF\x9D\xE6\x8C\x81\xE5\x81\x9C\xE7\x94\xA8\xE3\x80\x82" +
              (restart ? "\xE8\xAF\xB7\xE9\x87\x8D\xE5\x90\xAF Cubase \xE4\xBB\xA5\xE5\x8A\xA0\xE8\xBD\xBD\xE6\x96\xB0\xE7\x89\x88\xE6\x9C\xAC\xE3\x80\x82" : "")
            : "Installed \"" + label + "\"" + was + ". It stays disabled." + (restart ? " Restart Cubase to load the new version." : "");
        return fb;
    }

    if (res.staged || existingNeedsRestart) {
        fb.canvasMessage = "Installed " + res.id + ". Restart Cubase to load the new version.";
        fb.dialogText = zh
            ? std::string("\xE5\xB7\xB2\xE5\xAE\x89\xE8\xA3\x85\xE2\x80\x9C") + label +
              "\xE2\x80\x9D" + was + "\xE3\x80\x82\xE8\xAF\xB7\xE9\x87\x8D\xE5\x90\xAF Cubase \xE4\xBB\xA5\xE5\x8A\xA0\xE8\xBD\xBD\xE6\x96\xB0\xE7\x89\x88\xE6\x9C\xAC\xE3\x80\x82"
            : "Installed \"" + label + "\"" + was + ". Restart Cubase to load the new version.";
        return fb;
    }

    fb.canvasMessage = "Installed " + res.id + ". It loads in a moment.";
    fb.dialogText = zh
        ? std::string("\xE5\xB7\xB2\xE5\xAE\x89\xE8\xA3\x85\xE2\x80\x9C") + label +
          "\xE2\x80\x9D" + was + "\xE3\x80\x82\xE5\xAE\x83\xE4\xBC\x9A\xE5\x9C\xA8\xE7\x89\x87\xE5\x88\xBB\xE5\x90\x8E\xE8\x87\xAA\xE5\x8A\xA8\xE5\x8A\xA0\xE8\xBD\xBD\xE3\x80\x82"
        : "Installed \"" + label + "\"" + was + ". It will load in a moment.";
    return fb;
}

} // namespace cucu::manager
