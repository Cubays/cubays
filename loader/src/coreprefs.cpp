// The core's own settings file (see coreprefs.h).
#include <windows.h>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <cubays/cubays.h>
#include "coreprefs.h"
#include "json.h"
#include "log.h"

namespace cucu::coreprefs {

namespace {

constexpr const char* kModsTab = "modsTab";
constexpr const char* kLegacyAutoUpdate = "updateCheck";     // an earlier 1.0.0 build: false = no automatic check
constexpr const char* kUpdateMode = "updateMode";
constexpr const char* kUpdateTarget = "updateTarget";
constexpr const char* kUpdateFrequency = "updateFrequency";
constexpr const char* kMirrors = "downloadMirrors";
constexpr const char* kAutoUpdateOff = "autoUpdateOff";

std::wstring path() { return dataDir() + L"\\cubays.json"; }

std::string esc(const std::string& s)
{
    std::string o;
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
        else if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += (char)c;
    }
    return o;
}

// Writes a parsed value back as JSON: keys this build does not know go out as they came in.
void write(std::ostringstream& o, const json::Value& v, const std::string& ind)
{
    switch (v.kind) {
    case json::Value::Null: o << "null"; break;
    case json::Value::Bool: o << (v.b ? "true" : "false"); break;
    case json::Value::Num: { char b[32]; snprintf(b, sizeof b, "%.17g", v.n); o << b; break; }
    case json::Value::Str: o << "\"" << esc(v.s) << "\""; break;
    case json::Value::Arr: {
        o << "[";
        for (size_t i = 0; i < v.a.size(); ++i) { o << (i ? ", " : ""); write(o, v.a[i], ind + "  "); }
        o << "]";
        break;
    }
    case json::Value::Obj: {
        o << "{";
        size_t i = 0;
        for (auto& [k, x] : v.o) {
            o << (i++ ? ",\n" : "\n") << ind << "  \"" << esc(k) << "\": ";
            write(o, x, ind + "  ");
        }
        o << (v.o.empty() ? "}" : "\n" + ind + "}");
        break;
    }
    }
}

enum class Read { Missing, Ok, Corrupt, Unreadable };

Read readFile(const std::wstring& p, json::Value& v)
{
    v = json::Value{};
    v.kind = json::Value::Obj;
    std::ifstream f(p, std::ios::binary);
    if (!f) return GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES ? Read::Missing : Read::Unreadable;
    std::stringstream ss;
    ss << f.rdbuf();
    std::string err;
    json::Value parsed;
    if (!json::parse(ss.str(), parsed, err) || parsed.kind != json::Value::Obj) return Read::Corrupt;
    v = std::move(parsed);
    return Read::Ok;
}

void setAside(const std::wstring& p)
{
    CU_LOGW("cubays.json: not a JSON object - moved aside to cubays.json.corrupt, defaults used");
    MoveFileExW(p.c_str(), (p + L".corrupt").c_str(), MOVEFILE_REPLACE_EXISTING);
}

uint32_t zoneOf(const std::string& s)
{
    if (s == "hidden") return 0;
    if (s == "right") return CU_ZONE_RIGHT;
    return CU_ZONE_LOWER;                        // "lower", and anything else
}

const char* nameOf(uint32_t z) { return z == 0 ? "hidden" : z == CU_ZONE_RIGHT ? "right" : "lower"; }

} // namespace

uint32_t readModsTabZone(const std::wstring& p)
{
    json::Value v;
    Read r = readFile(p, v);
    if (r == Read::Corrupt) setAside(p);
    if (r != Read::Ok) return CU_ZONE_LOWER;
    return zoneOf(v[kModsTab].str("lower"));
}

namespace {

// Writes the object next to the file and swaps it in.
bool writeObject(const std::wstring& p, const json::Value& v)
{
    std::ostringstream o;
    write(o, v, "");
    o << "\n";
    std::wstring tmp = p + L".tmp";
    bool ok;
    { std::ofstream f(tmp, std::ios::binary | std::ios::trunc); f << o.str(); f.flush(); ok = f.good(); }
    if (!ok) { DeleteFileW(tmp.c_str()); CU_LOGW("cubays.json: write failed, previous file kept"); return false; }
    // A virus scanner may hold the new file for a moment (seen on a fresh build's first run): a few tries before giving up.
    DWORD err = 0;
    for (int i = 0; i < 5; ++i) {
        if (MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
        err = GetLastError();
        Sleep(40);
    }
    CU_LOGW("cubays.json: replace failed (%lu), previous file kept", err);
    DeleteFileW(tmp.c_str());
    return false;
}

// Sets one key of the file and swaps it in (the other keys, known or not, are written back as they were).
bool writeValue(const std::wstring& p, const char* key, json::Value val)
{
    json::Value v;
    Read r = readFile(p, v);
    if (r == Read::Unreadable) {                 // never write over a file that may hold more than we can see
        CU_LOGW("cubays.json: exists but could not be read - the change is not saved");
        return false;
    }
    if (r == Read::Corrupt) setAside(p);
    v.o[key] = std::move(val);
    return writeObject(p, v);
}

} // namespace

bool writeModsTabZone(const std::wstring& p, uint32_t zone)
{
    if (zone != 0 && zone != CU_ZONE_LOWER && zone != CU_ZONE_RIGHT) return false;
    json::Value s;
    s.kind = json::Value::Str;
    s.s = nameOf(zone);
    return writeValue(p, kModsTab, std::move(s));
}

namespace {

json::Value strValue(const std::string& text)
{
    json::Value s;
    s.kind = json::Value::Str;
    s.s = text;
    return s;
}

// The file's object, or false (missing, not readable, or not JSON: then the defaults apply).
bool readObject(const std::wstring& p, json::Value& v)
{
    Read r = readFile(p, v);
    if (r == Read::Corrupt) setAside(p);
    return r == Read::Ok;
}

} // namespace

update::Mode readUpdateMode(const std::wstring& p)
{
    json::Value v;
    if (!readObject(p, v)) return update::kDefaultMode;
    if (v.o.count(kUpdateMode)) return update::modeFromName(v[kUpdateMode].str());
    if (v.o.count(kLegacyAutoUpdate) && !v[kLegacyAutoUpdate].boolean(true)) return update::Mode::Off;
    return update::kDefaultMode;
}

bool writeUpdateMode(const std::wstring& p, update::Mode m) { return writeValue(p, kUpdateMode, strValue(update::modeName(m))); }

update::AutoTarget readUpdateTarget(const std::wstring& p)
{
    json::Value v;
    return readObject(p, v) ? update::targetFromName(v[kUpdateTarget].str()) : update::kDefaultAutoTarget;
}

bool writeUpdateTarget(const std::wstring& p, update::AutoTarget t) { return writeValue(p, kUpdateTarget, strValue(update::targetName(t))); }

update::Frequency readUpdateFrequency(const std::wstring& p)
{
    json::Value v;
    return readObject(p, v) ? update::frequencyFromName(v[kUpdateFrequency].str()) : update::kDefaultFrequency;
}

bool writeUpdateFrequency(const std::wstring& p, update::Frequency f)
{
    return writeValue(p, kUpdateFrequency, strValue(update::frequencyName(f)));
}

std::string readDownloadMirrors(const std::wstring& p)
{
    json::Value v;
    if (!readObject(p, v)) return {};
    std::string t = v[kMirrors].str();
    if (t.size() > kMirrorsTextMax) t.resize(kMirrorsTextMax);
    return t;
}

bool writeDownloadMirrors(const std::wstring& p, const std::string& text)
{
    std::string t = text;
    if (t.size() > kMirrorsTextMax) t.resize(kMirrorsTextMax);
    return writeValue(p, kMirrors, strValue(t));
}

bool readModAutoUpdate(const std::wstring& p, const std::string& modId)
{
    json::Value v;
    if (!readObject(p, v)) return true;
    for (const json::Value& x : v[kAutoUpdateOff].a)
        if (x.kind == json::Value::Str && x.s == modId) return false;
    return true;
}

bool writeModAutoUpdate(const std::wstring& p, const std::string& modId, bool on)
{
    json::Value v;
    json::Value list;
    list.kind = json::Value::Arr;
    if (readObject(p, v)) {
        for (const json::Value& x : v[kAutoUpdateOff].a)
            if (x.kind == json::Value::Str && x.s != modId) list.a.push_back(x);
    }
    if (!on) list.a.push_back(strValue(modId));
    return writeValue(p, kAutoUpdateOff, std::move(list));
}

Reset resetSettings(const std::wstring& p)
{
    json::Value v;
    Read r = readFile(p, v);
    if (r == Read::Unreadable) {                 // never write over a file that may hold more than we can see
        CU_LOGW("cubays.json: exists but could not be read - the settings are not restored");
        return Reset::Failed;
    }
    if (r == Read::Corrupt) { setAside(p); return Reset::Nothing; }     // not an object: the defaults apply already
    if (r == Read::Missing) return Reset::Nothing;
    bool any = false;
    for (const char* key : { kModsTab, kUpdateMode, kUpdateTarget, kUpdateFrequency, kMirrors, kLegacyAutoUpdate })
        any |= v.o.erase(key) > 0;
    if (!any) return Reset::Nothing;
    return writeObject(p, v) ? Reset::Done : Reset::Failed;
}

bool settingsAtDefault(const std::wstring& p)
{
    return readModsTabZone(p) != 0 && readUpdateMode(p) == update::kDefaultMode && readUpdateTarget(p) == update::kDefaultAutoTarget &&
           readUpdateFrequency(p) == update::kDefaultFrequency && readDownloadMirrors(p).empty();
}

uint32_t modsTabZone() { return readModsTabZone(path()); }

bool setModsTabZone(uint32_t zone)
{
    bool ok = writeModsTabZone(path(), zone);
    if (ok) CU_LOGI("cubays.json: Mods tab -> %s", nameOf(zone));
    return ok;
}

update::Mode updateMode() { return readUpdateMode(path()); }

bool setUpdateMode(update::Mode m)
{
    bool ok = writeUpdateMode(path(), m);
    if (ok) CU_LOGI("cubays.json: update mode -> %s", update::modeName(m));
    return ok;
}

update::AutoTarget updateTarget() { return readUpdateTarget(path()); }

bool setUpdateTarget(update::AutoTarget t)
{
    bool ok = writeUpdateTarget(path(), t);
    if (ok) CU_LOGI("cubays.json: update target -> %s", update::targetName(t));
    return ok;
}

update::Frequency updateFrequency() { return readUpdateFrequency(path()); }

bool setUpdateFrequency(update::Frequency f)
{
    bool ok = writeUpdateFrequency(path(), f);
    if (ok) CU_LOGI("cubays.json: update frequency -> %s", update::frequencyName(f));
    return ok;
}

Reset restoreDefaults()
{
    Reset r = resetSettings(path());
    if (r == Reset::Done) CU_LOGI("cubays.json: settings restored to their defaults");
    return r;
}

bool atDefaults() { return settingsAtDefault(path()); }

bool modAutoUpdate(const std::string& modId) { return readModAutoUpdate(path(), modId); }

bool setModAutoUpdate(const std::string& modId, bool on)
{
    bool ok = writeModAutoUpdate(path(), modId, on);
    if (ok) CU_LOGI("cubays.json: auto update of %s -> %s", modId.c_str(), on ? "on" : "off");
    return ok;
}

std::string downloadMirrors() { return readDownloadMirrors(path()); }

bool setDownloadMirrors(const std::string& text)
{
    bool ok = writeDownloadMirrors(path(), text);
    if (ok) CU_LOGI("cubays.json: download mirrors changed (%s)", text.empty() ? "none" : "set");
    return ok;
}

} // namespace cucu::coreprefs
