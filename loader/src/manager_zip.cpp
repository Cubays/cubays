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

bool removeTreeSafe(const std::wstring& dir, const std::wstring& modsCanon)
{
    if (!isAllowedDeleteTarget(dir, modsCanon)) return false;
    return removeTreeImpl(dir);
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

std::string displayLabel(const InstallZipResult& res)
{
    std::string label = !res.name.empty() ? res.name : res.id;
    if (!res.version.empty()) label += " v" + res.version;
    return label;
}

} // namespace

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
        return moveFn ? moveFn(from, to) : (MoveFileExW(from.c_str(), to.c_str(), 0) != 0);
    };

    std::wstring trash = modsCanon + L"\\.trash";
    CreateDirectoryW(trash.c_str(), nullptr);
    size_t sep = live.find_last_of(L"\\/");
    std::wstring leaf = sep == std::wstring::npos ? live : live.substr(sep + 1);
    std::wstring old = trash + L"\\" + leaf + L"-" + std::to_wstring(GetTickCount64()) +
                       L"-" + std::to_wstring(GetCurrentProcessId());
    bool hadOld = GetFileAttributesW(live.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (hadOld && !doMove(live, old)) return false;
    if (!doMove(staged, live)) {
        if (hadOld && !doMove(old, live)) {
            if (rollbackFailed) *rollbackFailed = true;
            if (error)
                *error = "could not replace the existing mod folder and rollback failed; previous folder left at " +
                         wideToUtf8(old);
        }
        return false;
    }
    if (hadOld) removeTreeSafe(old, modsCanon);
    return true;
}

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

    std::string err, top;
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
        if (err.empty() && !isDir && modJsonIndex < 0 && lowerAscii(rest) == "mod.json") {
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
                res.name = v["name"].str();
                res.version = v["version"].str();
            }
            mz_free(p);
        }
    }

    std::wstring modsCanon;
    std::wstring staged;
    std::wstring stagedPrefix;
    bool createdStaged = false;
    if (err.empty()) {
        // Only build a staging path after `top` passed validModId (rejects `.`, `..`, dot-only, etc.).
        modsCanon = stripTrailingSlash(canonicalPath(modsRoot));
        if (modsCanon.empty()) {
            err = "invalid mods folder";
        } else {
            CreateDirectoryW(modsCanon.c_str(), nullptr);
            std::wstring stagingRoot = modsCanon + L"\\.staging";
            CreateDirectoryW(stagingRoot.c_str(), nullptr);
            staged = stagingRoot + L"\\" + utf8ToWide(top);
            if (!isAllowedDeleteTarget(staged, modsCanon)) {
                err = "invalid staging path";
            } else {
                removeTreeSafe(staged, modsCanon);
                if (!CreateDirectoryW(staged.c_str(), nullptr)) {
                    err = "cannot create staging folder";
                } else {
                    createdStaged = true;
                    stagedPrefix = canonicalPath(staged);
                    if (stagedPrefix.empty()) err = "cannot resolve staging folder";
                    else if (stagedPrefix.back() != L'\\') stagedPrefix += L'\\';
                }
            }
        }
    }

    // Pass 2: stream every entry directly to disk under the staging folder.
    for (mz_uint i = 0; i < n && err.empty(); ++i) {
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

    if (err.empty()) {
        std::wstring live = modsCanon + L"\\" + utf8ToWide(top);
        res.replaced = GetFileAttributesW(live.c_str()) != INVALID_FILE_ATTRIBUTES;
        std::string swapErr;
        bool rollbackFailed = false;
        if (!swapStagedFolder(modsCanon, staged, live, &swapErr, &rollbackFailed)) {
            if (rollbackFailed) {
                if (createdStaged) removeTreeSafe(staged, modsCanon);
                err = swapErr;
            } else if (opts.isModLoaded && opts.isModLoaded(top)) {
                res.staged = true;
            } else {
                if (createdStaged) removeTreeSafe(staged, modsCanon);
                err = swapErr.empty() ? "could not replace the existing mod folder" : swapErr;
            }
        }
    } else if (createdStaged) {
        removeTreeSafe(staged, modsCanon);
    }

    if (err.empty()) res.id = top;
    else res.error = err;
    return res;
}

int applyStagedInstallsIn(const std::wstring& modsRoot,
                          const std::function<void(const std::string& id, bool applied, const std::string& detail)>& onEntry)
{
    std::wstring modsCanon = stripTrailingSlash(canonicalPath(modsRoot));
    if (modsCanon.empty()) return 0;
    std::wstring stagingRoot = modsCanon + L"\\.staging";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((stagingRoot + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int applied = 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
        std::wstring idW = fd.cFileName;
        std::string id = wideToUtf8(idW);
        if (!validModId(id)) continue;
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

InstallFeedback formatInstallFeedback(const InstallZipResult& res, bool existingNeedsRestart, bool zh)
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

    std::string label = displayLabel(res);
    fb.isError = false;
    fb.openLogOnSecondary = false;
    fb.primaryButton = zh ? "\xE7\xA1\xAE\xE5\xAE\x9A" : "OK";
    fb.secondaryButton = zh ? "Mods \xE6\x96\x87\xE4\xBB\xB6\xE5\xA4\xB9" : "Mods Folder";

    if (res.staged || existingNeedsRestart) {
        fb.canvasMessage = "Installed " + res.id + ". Restart Cubase to load the new version.";
        fb.dialogText = zh
            ? std::string("\xE5\xB7\xB2\xE5\xAE\x89\xE8\xA3\x85\xE2\x80\x9C") + label +
              "\xE2\x80\x9D\xE3\x80\x82\xE8\xAF\xB7\xE9\x87\x8D\xE5\x90\xAF Cubase \xE4\xBB\xA5\xE5\x8A\xA0\xE8\xBD\xBD\xE6\x96\xB0\xE7\x89\x88\xE6\x9C\xAC\xE3\x80\x82"
            : "Installed \"" + label + "\". Restart Cubase to load the new version.";
        return fb;
    }

    fb.canvasMessage = "Installed " + res.id + ". It loads in a moment.";
    fb.dialogText = zh
        ? std::string("\xE5\xB7\xB2\xE5\xAE\x89\xE8\xA3\x85\xE2\x80\x9C") + label +
          "\xE2\x80\x9D\xE3\x80\x82\xE5\xAE\x83\xE4\xBC\x9A\xE5\x9C\xA8\xE7\x89\x87\xE5\x88\xBB\xE5\x90\x8E\xE8\x87\xAA\xE5\x8A\xA8\xE5\x8A\xA0\xE8\xBD\xBD\xE3\x80\x82"
        : "Installed \"" + label + "\". It will load in a moment.";
    return fb;
}

} // namespace cucu::manager
