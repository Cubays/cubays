#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include "projectdata_logic.h"
#include "replacefile.h"

#pragma comment(lib, "bcrypt.lib")

namespace cucu::pdata {

namespace {

bool isWs(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

// Recursive-descent JSON scanner over [p, e): advances p past one value. RFC 8259 grammar; strings must be valid UTF-8
// (checked loosely: no raw control bytes, escapes well formed).
struct Scan {
    const char* p;
    const char* e;
    int maxDepth = kDepthMax;
    void ws() { while (p < e && isWs(*p)) ++p; }
    bool str()
    {
        if (p >= e || *p != '"') return false;
        ++p;
        while (p < e) {
            unsigned char c = (unsigned char)*p++;
            if (c == '"') return true;
            if (c < 0x20) return false;
            if (c == '\\') {
                if (p >= e) return false;
                char x = *p++;
                if (x == 'u') {
                    for (int i = 0; i < 4; ++i, ++p)
                        if (p >= e || !isxdigit((unsigned char)*p)) return false;
                } else if (!strchr("\"\\/bfnrt", x) || x == 0) {
                    return false;
                }
            }
        }
        return false;
    }
    bool num()
    {
        const char* s = p;
        if (p < e && *p == '-') ++p;
        if (p >= e) return false;
        if (*p == '0') ++p;
        else if (*p >= '1' && *p <= '9') while (p < e && isdigit((unsigned char)*p)) ++p;
        else return false;
        if (p < e && *p == '.') {
            ++p;
            const char* d = p;
            while (p < e && isdigit((unsigned char)*p)) ++p;
            if (p == d) return false;
        }
        if (p < e && (*p == 'e' || *p == 'E')) {
            ++p;
            if (p < e && (*p == '+' || *p == '-')) ++p;
            const char* d = p;
            while (p < e && isdigit((unsigned char)*p)) ++p;
            if (p == d) return false;
        }
        return p > s;
    }
    bool value(int depth)
    {
        if (depth >= maxDepth) return false;      // kDepthMax nested arrays / objects in a value
        ws();
        if (p >= e) return false;
        switch (*p) {
        case '{': {
            ++p; ws();
            if (p < e && *p == '}') { ++p; return true; }
            for (;;) {
                ws();
                if (!str()) return false;
                ws();
                if (p >= e || *p != ':') return false;
                ++p;
                if (!value(depth + 1)) return false;
                ws();
                if (p < e && *p == ',') { ++p; continue; }
                if (p < e && *p == '}') { ++p; return true; }
                return false;
            }
        }
        case '[': {
            ++p; ws();
            if (p < e && *p == ']') { ++p; return true; }
            for (;;) {
                if (!value(depth + 1)) return false;
                ws();
                if (p < e && *p == ',') { ++p; continue; }
                if (p < e && *p == ']') { ++p; return true; }
                return false;
            }
        }
        case '"': return str();
        case 't': return exact("true");
        case 'f': return exact("false");
        case 'n': return exact("null");
        default: return num();
        }
    }
    bool exact(const char* s)
    {
        size_t n = strlen(s);
        if ((size_t)(e - p) < n || memcmp(p, s, n) != 0) return false;
        p += n;
        return true;
    }
};

bool validUtf8(std::string_view s)
{
    const unsigned char* p = (const unsigned char*)s.data();
    const unsigned char* e = p + s.size();
    while (p < e) {
        unsigned char c = *p++;
        if (c < 0x80) continue;
        int n = (c >= 0xC2 && c <= 0xDF) ? 1 : (c >= 0xE0 && c <= 0xEF) ? 2 : (c >= 0xF0 && c <= 0xF4) ? 3 : -1;
        if (n < 0 || e - p < n) return false;
        for (int i = 0; i < n; ++i)
            if ((p[i] & 0xC0) != 0x80) return false;
        p += n;
    }
    return true;
}

void appendUtf8(std::string& out, uint32_t cp)
{
    if (cp < 0x80) out += (char)cp;
    else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) {
        out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F));
    } else {
        out += (char)(0xF0 | (cp >> 18)); out += (char)(0x80 | ((cp >> 12) & 0x3F));
        out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F));
    }
}

std::string pad(int indent) { return std::string((size_t)indent * 2, ' '); }

// Reads the "projects" object of a {"format":1,"projects":{...}} file.
bool projectsOf(std::string_view text, RawObject& projects)
{
    RawObject top;
    if (!parseObject(text, top)) return false;
    auto it = top.find("projects");
    if (it == top.end()) { projects.clear(); return true; }
    return parseObject(it->second, projects);
}

std::string lowered(std::string_view s)
{
    std::string r(s);
    for (char& c : r) c = (char)tolower((unsigned char)c);
    return r;
}

std::wstring normalized(std::wstring_view p)
{
    std::wstring s(p);
    for (wchar_t& c : s) if (c == L'/') c = L'\\';
    while (s.size() > 3 && s.back() == L'\\') s.pop_back();
    return s;
}

} // namespace

bool validKey(std::string_view key)
{
    if (key.empty() || key.size() > kKeyMax) return false;
    for (char c : key)
        if (!(isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-')) return false;
    return true;
}

bool validModId(std::string_view id)
{
    if (id.empty() || id.size() > 64 || !isalnum((unsigned char)id[0]) || id.back() == '.') return false;
    for (char c : id)
        if (!(isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-')) return false;
    std::string base(id.substr(0, id.find('.')));
    for (char& c : base) c = (char)toupper((unsigned char)c);
    static const char* dev[] = { "CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8",
                                 "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9" };
    for (const char* d : dev)
        if (base == d) return false;
    return true;
}

bool validId(std::string_view id)
{
    if (id.size() != 32) return false;
    for (char c : id)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}

std::string newId()
{
    unsigned char b[16]{};
    if (BCryptGenRandom(nullptr, b, sizeof b, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        LARGE_INTEGER t; QueryPerformanceCounter(&t);
        uint64_t x = (uint64_t)t.QuadPart ^ ((uint64_t)GetCurrentProcessId() << 32) ^ GetTickCount64();
        for (int i = 0; i < 16; ++i) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; b[i] = (unsigned char)x; }
    }
    static const char* hex = "0123456789abcdef";
    std::string s;
    for (unsigned char c : b) { s += hex[c >> 4]; s += hex[c & 15]; }
    return s;
}

// ------------------------------------------------------------------------------------------------------------- JSON
std::string_view trimJson(std::string_view t)
{
    while (!t.empty() && isWs(t.front())) t.remove_prefix(1);
    while (!t.empty() && isWs(t.back())) t.remove_suffix(1);
    return t;
}

static bool validJsonDepth(std::string_view text, int maxDepth)
{
    if (!validUtf8(text)) return false;
    Scan s{ text.data(), text.data() + text.size(), maxDepth };
    if (!s.value(0)) return false;
    s.ws();
    return s.p == s.e;
}

bool validJson(std::string_view text) { return validJsonDepth(text, kDepthMax); }

// Files wrap a value up to three levels deep (shared: projects / id / key), so their own text gets that much more room.
bool parseObject(std::string_view text, RawObject& out)
{
    out.clear();
    if (!validJsonDepth(text, kDepthMax + 4)) return false;
    Scan s{ text.data(), text.data() + text.size(), kDepthMax + 4 };
    s.ws();
    if (s.p >= s.e || *s.p != '{') return false;
    ++s.p; s.ws();
    if (s.p < s.e && *s.p == '}') return true;
    for (;;) {
        s.ws();
        const char* ks = s.p;
        if (!s.str()) return false;
        std::string key;
        if (!unquote(std::string_view(ks, (size_t)(s.p - ks)), key)) return false;
        s.ws();
        ++s.p;                                    // ':' (validated above)
        s.ws();
        const char* vs = s.p;
        if (!s.value(1)) return false;
        out[key] = std::string(trimJson(std::string_view(vs, (size_t)(s.p - vs))));
        s.ws();
        if (*s.p == ',') { ++s.p; continue; }
        return true;                              // '}'
    }
}

std::string quote(std::string_view u)
{
    std::string o = "\"";
    for (unsigned char c : u) {
        switch (c) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '\t': o += "\\t"; break;
        case '\b': o += "\\b"; break;
        case '\f': o += "\\f"; break;
        default:
            if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
            else o += (char)c;
        }
    }
    return o + "\"";
}

bool unquote(std::string_view raw, std::string& out)
{
    out.clear();
    raw = trimJson(raw);
    if (raw.size() < 2 || raw.front() != '"' || raw.back() != '"') return false;
    for (size_t i = 1; i + 1 < raw.size(); ++i) {
        char c = raw[i];
        if (c != '\\') { out += c; continue; }
        if (++i >= raw.size() - 1) return false;
        char x = raw[i];
        switch (x) {
        case '"': out += '"'; break;
        case '\\': out += '\\'; break;
        case '/': out += '/'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        case 'u': {
            auto hex4 = [&](size_t at, uint32_t& v) {
                if (at + 4 > raw.size() - 1) return false;
                v = 0;
                for (size_t k = 0; k < 4; ++k) {
                    char h = raw[at + k];
                    v = v * 16 + (uint32_t)(isdigit((unsigned char)h) ? h - '0' : (tolower((unsigned char)h) - 'a' + 10));
                    if (!isxdigit((unsigned char)h)) return false;
                }
                return true;
            };
            uint32_t cp = 0;
            if (!hex4(i + 1, cp)) return false;
            i += 4;
            if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 < raw.size() - 1 && raw[i + 1] == '\\' && raw[i + 2] == 'u') {
                uint32_t lo = 0;
                if (hex4(i + 3, lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    i += 6;
                }
            }
            if (cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFD;
            appendUtf8(out, cp);
            break;
        }
        default: return false;
        }
    }
    return true;
}

std::string writeObject(const RawObject& o, int indent)
{
    if (o.empty()) return "{}";
    std::string s = "{\n";
    size_t n = 0;
    for (const auto& [k, v] : o) {
        s += pad(indent + 1) + quote(k) + ": " + v;
        s += ++n < o.size() ? ",\n" : "\n";
    }
    return s + pad(indent) + "}";
}

size_t setSize(const RawObject& o)
{
    size_t n = 2;
    for (const auto& [k, v] : o) n += quote(k).size() + 1 + v.size() + 1;   // compact "k":v, (one comma too many)
    return n;
}

// ------------------------------------------------------------------------------------------------------------- files
bool parseIdFile(std::string_view text, IdFile& out)
{
    out.clear();
    RawObject projects;
    if (!projectsOf(text, projects)) return false;
    for (const auto& [name, raw] : projects) {
        std::string id;
        if (!unquote(raw, id) || !validId(id) || name.empty()) continue;   // a bad entry is skipped, the rest stays usable
        out.push_back({ wide(name), id });
    }
    return true;
}

std::string writeIdFile(const IdFile& f)
{
    RawObject projects;
    for (const auto& e : f) projects[utf8(e.name)] = quote(e.id);
    return "{\n  \"format\": 1,\n  \"projects\": " + writeObject(projects, 1) + "\n}\n";
}

const IdEntry* findName(const IdFile& f, std::wstring_view name)
{
    for (const auto& e : f)
        if (sameName(e.name, name)) return &e;
    return nullptr;
}

void setName(IdFile& f, std::wstring_view name, const std::string& id)
{
    for (auto& e : f)
        if (sameName(e.name, name)) { e.name = std::wstring(name); e.id = id; return; }
    f.push_back({ std::wstring(name), id });
}

bool removeName(IdFile& f, std::wstring_view name)
{
    for (auto it = f.begin(); it != f.end(); ++it)
        if (sameName(it->name, name)) { f.erase(it); return true; }
    return false;
}

bool parseSharedFile(std::string_view text, SharedFile& out)
{
    out.clear();
    out.raw.clear();
    out.top.clear();
    RawObject top, projects;
    if (!parseObject(text, top)) return false;
    if (auto it = top.find("projects"); it != top.end()) {
        if (!parseObject(it->second, projects)) return false;
        top.erase(it);
    }
    out.top = std::move(top);
    for (const auto& [id, raw] : projects) {
        RawObject keys;
        if (parseObject(raw, keys)) out[id] = std::move(keys);
        else out.raw[id] = raw;
    }
    return true;
}

std::string writeSharedFile(const SharedFile& f)
{
    std::vector<std::pair<std::string, std::string>> sections;    // id -> JSON text, ours and the kept ones
    for (const auto& [id, keys] : f) sections.emplace_back(id, writeObject(keys, 2));
    for (const auto& [id, raw] : f.raw)
        if (!f.count(id)) sections.emplace_back(id, raw);
    std::sort(sections.begin(), sections.end());
    auto fmt = f.top.find("format");
    std::string s = "{\n  \"format\": " + (fmt != f.top.end() ? fmt->second : std::string("1")) + ",\n";
    for (const auto& [k, v] : f.top)
        if (k != "format") s += pad(1) + quote(k) + ": " + v + ",\n";
    s += "  \"projects\": ";
    if (sections.empty()) return s + "{}\n}\n";
    s += "{\n";
    for (size_t n = 0; n < sections.size(); ++n)
        s += pad(2) + quote(sections[n].first) + ": " + sections[n].second + (n + 1 < sections.size() ? ",\n" : "\n");
    return s + "  }\n}\n";
}

bool parseLocalFile(std::string_view text, RawObject& out)
{
    out.clear();
    RawObject top;
    if (!parseObject(text, top)) return false;
    auto it = top.find("data");
    return it == top.end() || parseObject(it->second, out);
}

std::string writeLocalFile(const RawObject& o)
{
    return "{\n  \"format\": 1,\n  \"data\": " + writeObject(o, 1) + "\n}\n";
}

bool parseMeta(std::string_view text, Meta& out)
{
    RawObject top;
    std::string p;
    if (!parseObject(text, top) || !top.count("path") || !unquote(top["path"], p) || p.empty()) return false;
    out.path = wide(p);
    return true;
}

std::string writeMeta(const Meta& m)
{
    return "{\n  \"format\": 1,\n  \"path\": " + quote(utf8(m.path)) + "\n}\n";
}

// ------------------------------------------------------------------------------------------------------ text, paths
std::string utf8(std::wstring_view w)
{
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring wide(std::string_view s)
{
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

bool sameName(std::wstring_view a, std::wstring_view b)
{
    return CompareStringOrdinal(a.data(), (int)a.size(), b.data(), (int)b.size(), TRUE) == CSTR_EQUAL;
}

bool samePath(std::wstring_view a, std::wstring_view b) { return sameName(normalized(a), normalized(b)); }

std::wstring parentOf(std::wstring_view path)
{
    std::wstring s = normalized(path);
    size_t k = s.find_last_of(L'\\');
    if (k == std::wstring::npos) return {};
    if (k == 2 && s.size() > 1 && s[1] == L':') return s.substr(0, 3);   // "C:\"
    return s.substr(0, k);
}

std::wstring leafOf(std::wstring_view path)
{
    std::wstring s = normalized(path);
    size_t k = s.find_last_of(L'\\');
    return k == std::wstring::npos ? s : s.substr(k + 1);
}

std::wstring join(std::wstring_view dir, std::wstring_view leaf)
{
    std::wstring s(dir);
    if (!s.empty() && s.back() != L'\\' && s.back() != L'/') s += L'\\';
    return s + std::wstring(leaf);
}

bool isProjectFile(std::wstring_view path)
{
    std::wstring l = leafOf(path);
    size_t dot = l.rfind(L'.');
    if (dot == std::wstring::npos || dot == 0) return false;
    std::wstring_view ext = std::wstring_view(l).substr(dot);
    return sameName(ext, L".cpr") || sameName(ext, L".npr");
}

bool isTemplatePath(std::wstring_view path)
{
    for (std::wstring dir = parentOf(path); !dir.empty(); ) {
        if (sameName(leafOf(dir), L"Project Templates")) return true;
        std::wstring up = parentOf(dir);
        if (up == dir) break;
        dir = up;
    }
    return false;
}

bool keepsActiveFile(std::wstring_view dst, std::wstring_view active, bool otherDocument)
{
    if (dst.size() > 4 && sameName(dst.substr(dst.size() - 4), L".bak")) return true;    // the active file never is one
    return isProjectFile(dst) && !active.empty() && !samePath(dst, active) && (otherDocument || isTemplatePath(dst));
}

std::wstring idFilePath(std::wstring_view dir) { return join(join(dir, kFolder), kIdFile); }

std::wstring sharedFilePath(std::wstring_view dir, std::string_view modId)
{
    return join(join(dir, kFolder), wide(lowered(modId)) + L".json");
}

std::wstring localDir(std::wstring_view dataDir, std::string_view id) { return join(join(dataDir, L"projects"), wide(id)); }

std::wstring localFilePath(std::wstring_view dataDir, std::string_view id, std::string_view modId)
{
    return join(localDir(dataDir, id), wide(lowered(modId)) + L".json");
}

std::wstring metaPath(std::wstring_view dataDir, std::string_view id) { return join(localDir(dataDir, id), kMetaFile); }

// --------------------------------------------------------------------------------------------------------- identity
Decision decide(const std::wstring& projectFile, const IdFile& ids, const Probe& probe)
{
    Decision d;
    std::wstring dir = parentOf(projectFile), name = leafOf(projectFile);
    if (const IdEntry* e = findName(ids, name)) {
        d.id = e->id;
    } else {
        const IdEntry* orphan = nullptr;
        int orphans = 0;
        for (const auto& x : ids)
            if (!probe.fileExists(join(dir, x.name))) { orphan = &x; ++orphans; }
        if (orphans != 1) return d;                                  // None: nothing, or no telling which one it was
        d.id = orphan->id;
        d.renamed = true;
        d.oldName = orphan->name;
    }
    Meta m;
    if (!probe.meta(d.id, m)) { d.kind = Kind::Adopted; return d; }
    if (samePath(m.path, projectFile)) { d.kind = Kind::Same; return d; }
    if (d.renamed && samePath(m.path, join(dir, d.oldName))) { d.kind = Kind::Moved; return d; }   // renamed in place
    IdFile there;
    if (probe.fileExists(m.path) && probe.idFile(parentOf(m.path), there)) {
        const IdEntry* t = findName(there, leafOf(m.path));
        if (t && t->id == d.id) { d.kind = Kind::Copied; return d; }
    }
    d.kind = Kind::Moved;
    return d;
}

// ----------------------------------------------------------------------------------------------------- atomic write
bool fileExists(const std::wstring& path)
{
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool readFile(const std::wstring& path, std::string& out)
{
    out.clear();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    bool ok = GetFileSizeEx(h, &sz) && sz.QuadPart >= 0 && (uint64_t)sz.QuadPart <= kReadMax;
    if (ok) {
        out.resize((size_t)sz.QuadPart);
        DWORD got = 0;
        ok = out.empty() || (ReadFile(h, out.data(), (DWORD)out.size(), &got, nullptr) && got == out.size());
    }
    CloseHandle(h);
    if (!ok) out.clear();
    if (out.size() >= 3 && (unsigned char)out[0] == 0xEF && (unsigned char)out[1] == 0xBB && (unsigned char)out[2] == 0xBF)
        out.erase(0, 3);
    return ok;
}

static bool makeDirs(const std::wstring& dir)
{
    if (dir.empty()) return false;
    DWORD a = GetFileAttributesW(dir.c_str());
    if (a != INVALID_FILE_ATTRIBUTES) return (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
    std::wstring up = parentOf(dir);
    if (!up.empty() && up != dir && !makeDirs(up)) return false;
    return CreateDirectoryW(dir.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
}

bool writeAtomic(const std::wstring& path, std::string_view bytes)
{
    if (!makeDirs(parentOf(path))) return false;
    std::wstring tmp = path + L".tmp" + std::to_wstring(GetCurrentProcessId());
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    bool ok = (bytes.empty() || (WriteFile(h, bytes.data(), (DWORD)bytes.size(), &put, nullptr) && put == bytes.size()))
              && FlushFileBuffers(h);
    CloseHandle(h);
    if (ok) ok = replaceFile(tmp, path);
    if (!ok) {
        const DWORD err = GetLastError();      // the callers log it
        DeleteFileW(tmp.c_str());
        SetLastError(err);
    }
    return ok;
}

bool removeFile(const std::wstring& path)
{
    return DeleteFileW(path.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
}

} // namespace cucu::pdata
