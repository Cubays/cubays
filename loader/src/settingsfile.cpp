#include <windows.h>
#include <cstdio>
#include <fstream>
#include <sstream>
#include "json.h"
#include "settingsfile.h"

namespace cucu::settingsfile {

namespace {

std::string jsonEscape(const std::string& s)
{
    std::string o;
    for (char c : s) {
        switch (c) {
        case '"': o += "\\\""; break; case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break; case '\r': o += "\\r"; break; case '\t': o += "\\t"; break;
        default:
            if ((unsigned char)c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
            else o += c;
        }
    }
    return o;
}

} // namespace

Load load(const std::wstring& path, std::map<std::string, std::string>& r)
{
    r.clear();
    std::ifstream f(path, std::ios::binary);
    if (!f) return GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES ? Load::Missing : Load::Unopenable;
    std::ostringstream ss; ss << f.rdbuf();
    std::string text = ss.str();
    if (text.find_first_not_of(" \t\r\n") == std::string::npos) return Load::Ok;
    json::Value v; std::string err;
    if (!json::parse(text, v, err) || v.kind != json::Value::Obj) return Load::NotObject;
    for (auto& [k, x] : v.o) {
        if (x.kind == json::Value::Str) r[k] = x.s;
        else if (x.kind == json::Value::Bool) r[k] = x.b ? "true" : "false";
        else if (x.kind == json::Value::Num) { char b[64]; snprintf(b, sizeof b, "%.17g", x.n); r[k] = b; }
    }
    return Load::Ok;
}

bool save(const std::wstring& path, const std::map<std::string, std::string>& values)
{
    std::wstring tmp = path + L".tmp";
    bool ok = false;
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f << "{\n";
        size_t i = 0;
        for (auto& [k, v] : values) f << "  \"" << jsonEscape(k) << "\": \"" << jsonEscape(v) << "\"" << (++i < values.size() ? ",\n" : "\n");
        f << "}\n";
        f.flush();
        ok = f.good();
    }
    if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

Restore removeKeys(const std::wstring& path, const std::set<std::string>& keys, std::vector<std::string>* removed)
{
    if (removed) removed->clear();
    std::map<std::string, std::string> s;
    if (!usable(load(path, s))) return Restore::Unreadable;
    bool any = false;
    for (const std::string& k : keys) {
        if (s.erase(k) == 0) continue;
        any = true;
        if (removed) removed->push_back(k);
    }
    if (!any) return Restore::Nothing;
    return save(path, s) ? Restore::Restored : Restore::WriteFailed;
}

} // namespace cucu::settingsfile
