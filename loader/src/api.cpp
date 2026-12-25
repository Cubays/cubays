// CuHost function table handed to every native mod.
#include <windows.h>
#include <shellapi.h>
#include <intrin.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cstdarg>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <cubays/cubays.h>
#include "canvas.h"
#include "childview.h"
#include "controller.h"
#include "coreprefs.h"
#include "cubase.h"
#include "embed.h"
#include "hooks.h"
#include "i18n.h"
#include "json.h"
#include "kept_walk.h"
#include "keycmd.h"
#include "log.h"
#include "manager.h"
#include "manager_zip.h"
#include "model.h"
#include "mods.h"
#include "modsettings.h"
#include "notice.h"
#include "projectdata.h"
#include "runtime.h"
#include "safestart.h"
#include "service.h"
#include "settingsfile.h"
#include "settings.h"
#include "settingtext.h"
#include "skinext.h"
#include "style.h"
#include "symbols.h"
#include "textinput.h"
#include "undo.h"
#include "updater.h"
#include "qc.h"
#include "topbar.h"
#include "uiapi.h"
#include "inspector.h"
#include "zonetab.h"

namespace cucu {

namespace {

// Every load of a mod gets its own CuHost table; calls that act "as the mod" pass
// it back, which is how the loader knows who is calling. Tables are never freed:
// a thread the old build left running may still hold one, and a table whose
// module is gone turns postToUi into a no-op instead of queueing dead code.
struct Table {
    CuHost h;                          // first member: (Table*)self
    uint32_t magic = 0x55434354;       // 'TCCU'
    std::string id;
    std::wstring dir;
    std::atomic<HMODULE> module{ nullptr };
};
std::vector<Table*> g_tables;          // all generations, UI thread only
std::map<std::string, Table*> g_current;

Table* tableOf(const CuHost* self)
{
    auto* t = reinterpret_cast<Table*>(const_cast<CuHost*>(self));
    return (t && t->magic == 0x55434354) ? t : nullptr;
}

// Live generation check: rejects retired CuHost tables belonging to an unloaded mod build.
Table* liveTableOf(const CuHost* self)
{
    Table* t = tableOf(self);
    return (t && t->module.load() != nullptr) ? t : nullptr;
}

std::string idOf(const CuHost* self)
{
    Table* t = tableOf(self);
    return t ? t->id : std::string("_unknown");
}

// ---------------------------------------------------------------- basics
void apiLog(const CuHost* self, CuLogLevel lvl, const char* fmt, ...)
{
    std::string tag = idOf(self);
    int l = (int)lvl;
    if (l < CU_LOG_DEBUG || l > CU_LOG_ERROR) l = CU_LOG_INFO;
    va_list ap; va_start(ap, fmt);
    logWriteV((Level)l, tag.c_str(), fmt ? fmt : "", ap);
    va_end(ap);
}

void apiPostToUi(const CuHost* self, void (*fn)(void*), void* ctx)
{
    Table* t = tableOf(self);
    HMODULE m = t ? t->module.load() : nullptr;
    if (!fn || !m) return;                 // unknown caller or unloaded build
    hooks::enableStartHooks(t->id);        // its hooks are active before the core may call it
    postToUi([fn, ctx] { fn(ctx); }, m);   // dropped if that build is gone by then
}

// ---------------------------------------------------------------- settings
// Per-mod values live in settings\<id>.json (flat: key -> text). A mod reads and writes them
// with settingGet / settingSet (text) or the typed settingGetInt / SetInt / GetBool / SetBool;
// the "settings" array of its mod.json declares the ones the Settings -> Mods page shows, with
// range, default and texts (parsed below, validated entry by entry: a bad entry is skipped and
// logged once, the rest still show). The page writes the same file.
struct ParsedSetting {
    std::string key, labelEn, labelZh, hintEn, hintZh, unitsEn, unitsZh, def;
    int type = CU_SETTING_BOOL, min = 0, max = 0;
    std::vector<std::string> optValue, optEn, optZh;
    std::vector<CuModSettingOption> opts;      // points into the strings above: filled once the vector is in place
};
constexpr size_t kMaxSettingsPerMod = 64;
constexpr size_t kMaxLabelBytes = 256, kMaxHintBytes = 2048, kMaxUnitsBytes = 64;

std::set<std::string> g_settingsLogged;
LoaderMutex g_settingsLoggedMx;    // its own lock: callers hold g_settingsMx, g_declaredMx or neither (settingGet on mod threads)

void settingsWarn(const std::string& id, const std::string& msg)
{
    bool first;
    {
        std::lock_guard<LoaderMutex> lock(g_settingsLoggedMx);
        first = g_settingsLogged.insert(id + "|" + msg).second;
    }
    if (first) CU_LOGW("mod %s: settings: %s", id.c_str(), msg.c_str());
}

std::wstring settingsPath(const std::string& id)
{
    std::wstring d = dataDir() + L"\\settings";
    CreateDirectoryW(d.c_str(), nullptr);
    return d + L"\\" + widen(id) + L".json";
}

// False when the file exists but cannot be read as a JSON object: the caller must not write over
// it, or a passing read error (or a hand edit gone wrong) would erase the user's values.
bool readSettings(const std::string& id, std::map<std::string, std::string>& r)
{
    switch (settingsfile::load(settingsPath(id), r)) {
    case settingsfile::Load::Unopenable: settingsWarn(id, "settings file cannot be opened - left untouched"); return false;
    case settingsfile::Load::NotObject:  settingsWarn(id, "settings file is not a JSON object - left untouched"); return false;
    default: return true;           // read, or no file yet
    }
}

// Per-mod settings cache keyed by mod id, validated on every read against the file's size and last-write time
// (GetFileAttributesExW), so hand edits and Settings -> Mods writes are still picked up immediately without reopening
// and re-parsing the JSON on every settingGet call.
LoaderMutex g_settingsMx;
struct SettingsCacheEntry {
    bool valid = false;
    bool exists = false;
    FILETIME mtime{};
    DWORD sizeLo = 0, sizeHi = 0;
    std::map<std::string, std::string> values;
};
std::map<std::string, SettingsCacheEntry> g_settingsCache;

bool settingGetText(const std::string& id, const std::string& key, std::string& out)
{
    std::lock_guard<LoaderMutex> lock(g_settingsMx);
    std::wstring path = settingsPath(id);
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    bool exists = GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad) != FALSE;
    auto& entry = g_settingsCache[id];
    bool match = entry.valid && entry.exists == exists &&
                 (!exists || (entry.mtime.dwLowDateTime == fad.ftLastWriteTime.dwLowDateTime &&
                              entry.mtime.dwHighDateTime == fad.ftLastWriteTime.dwHighDateTime &&
                              entry.sizeLo == fad.nFileSizeLow && entry.sizeHi == fad.nFileSizeHigh));
    if (!match) {
        std::map<std::string, std::string> s;
        if (readSettings(id, s)) {
            entry.valid = true;
            entry.exists = exists;
            entry.mtime = exists ? fad.ftLastWriteTime : FILETIME{};
            entry.sizeLo = exists ? fad.nFileSizeLow : 0;
            entry.sizeHi = exists ? fad.nFileSizeHigh : 0;
            entry.values = std::move(s);
        } else {
            entry.valid = false;
            return false;
        }
    }
    auto it = entry.values.find(key);
    if (it == entry.values.end()) return false;
    out = it->second;
    return true;
}

int settingGetFor(const std::string& id, const char* key, char* buf, int cap)
{
    std::string val;
    if (!settingGetText(id, key ? key : "", val)) { if (buf && cap > 0) buf[0] = 0; return -1; }
    if (buf && cap > 0) strncpy_s(buf, cap, val.c_str(), _TRUNCATE);
    return (int)val.size();
}

bool settingSetFor(const std::string& id, const std::string& key, const std::string& value)
{
    std::lock_guard<LoaderMutex> lock(g_settingsMx);
    g_settingsCache.erase(id);
    std::map<std::string, std::string> s;
    if (!readSettings(id, s)) return false;
    s[key] = value;
    std::wstring path = settingsPath(id);
    if (!settingsfile::save(path, s)) {
        CU_LOGW("settings: could not write %ls", path.c_str());
        return false;
    }
    return true;
}

// json::textPair, then cleaned and capped: these strings end up in skin XML.
void textPair(const json::Value& v, std::string& en, std::string& zh, size_t maxBytes)
{
    json::textPair(v, en, zh);
    en = modsettings::sanitizeText(en, maxBytes);
    zh = modsettings::sanitizeText(zh, maxBytes);
}

// A JSON scalar as the text settingSet would store.
bool scalarText(const json::Value& v, std::string& out)
{
    if (v.kind == json::Value::Str) { out = v.s; return true; }
    if (v.kind == json::Value::Bool) { out = v.b ? "true" : "false"; return true; }
    if (v.kind == json::Value::Num) { char b[64]; snprintf(b, sizeof b, "%.17g", v.n); out = b; return true; }
    return false;
}

bool parseSettingEntry(const std::string& id, size_t index, const json::Value& e, ParsedSetting& p)
{
    std::string where = "entry " + std::to_string(index + 1);
    if (e.kind != json::Value::Obj) { settingsWarn(id, where + " is not an object - skipped"); return false; }
    p.key = e["key"].str();
    if (p.key.empty()) { settingsWarn(id, where + " has no key - skipped"); return false; }
    where += " (" + p.key + ")";
    std::string type = e["type"].str();
    if (type == "bool") p.type = CU_SETTING_BOOL;
    else if (type == "choice") p.type = CU_SETTING_CHOICE;
    else if (type == "int") p.type = CU_SETTING_INT;
    else if (type == "text") p.type = CU_SETTING_TEXT;
    else if (type == "button") p.type = CU_SETTING_BUTTON;
    else { settingsWarn(id, where + " has unknown type \"" + type + "\" - skipped"); return false; }

    textPair(e["label"], p.labelEn, p.labelZh, kMaxLabelBytes);
    textPair(e["hint"], p.hintEn, p.hintZh, kMaxHintBytes);
    if (p.labelEn.empty()) p.labelEn = !p.labelZh.empty() ? p.labelZh : p.key;
    if (p.hintEn.empty()) p.hintEn = p.hintZh;
    if (p.type == CU_SETTING_BUTTON) return true;
    if (p.type == CU_SETTING_CHOICE && e["liveOptions"].b) {       // the mod supplies the options while it runs
        p.type = CU_SETTING_LIST;
        textPair(e["empty"], p.unitsEn, p.unitsZh, kMaxLabelBytes);
        if (p.unitsEn.empty()) p.unitsEn = p.unitsZh;
        return true;
    }

    const json::Value& def = e["default"];
    if (p.type == CU_SETTING_BOOL) {
        std::string t;
        bool on = (def.kind == json::Value::Bool) ? def.b : (scalarText(def, t) && (t == "true" || t == "1"));
        p.def = on ? "true" : "false";
    } else if (p.type == CU_SETTING_CHOICE) {
        const json::Value& list = e["options"];
        if (list.kind != json::Value::Arr || list.a.empty()) { settingsWarn(id, where + " is a choice without options - skipped"); return false; }
        for (size_t i = 0; i < list.a.size(); ++i) {
            const json::Value& o = list.a[i];
            std::string value, en, zh;
            if (o.kind != json::Value::Obj || !scalarText(o["value"], value)) {
                settingsWarn(id, where + " option " + std::to_string(i + 1) + " has no value - skipped");
                continue;
            }
            bool dup = false;
            for (auto& v : p.optValue) dup |= v == value;
            if (dup) { settingsWarn(id, where + " repeats option value \"" + value + "\" - skipped"); continue; }
            textPair(o["label"], en, zh, kMaxLabelBytes);
            if (en.empty()) en = !zh.empty() ? zh : value;
            p.optValue.push_back(value);
            p.optEn.push_back(en);
            p.optZh.push_back(zh);
        }
        if (p.optValue.empty()) { settingsWarn(id, where + " has no usable options - skipped"); return false; }
        std::string d;
        bool known = false;
        if (scalarText(def, d)) for (auto& v : p.optValue) known |= v == d;
        if (!known) {
            if (!def.isNull()) settingsWarn(id, where + " default is not one of its options - using the first");
            d = p.optValue[0];
        }
        p.def = d;
    } else if (p.type == CU_SETTING_TEXT) {
        std::string warns;
        settingtext::Decl t = settingtext::parseDecl(e, warns);
        for (size_t a = 0, b; a < warns.size(); a = b + 1) {
            b = warns.find('\n', a);
            if (b == std::string::npos) b = warns.size();
            settingsWarn(id, where + " " + warns.substr(a, b - a));
        }
        p.def = t.def;
        p.min = 0;
        p.max = t.maxLength;
    } else {
        const json::Value& lo = e["min"];
        const json::Value& hi = e["max"];
        if (lo.kind != json::Value::Num || hi.kind != json::Value::Num) { settingsWarn(id, where + " is an int without min and max - skipped"); return false; }
        if (lo.n < -2147483000.0 || hi.n > 2147483000.0 || lo.n > hi.n) {
            settingsWarn(id, where + " has an impossible range - skipped");
            return false;
        }
        p.min = (int)lo.n;
        p.max = (int)hi.n;
        double d = def.kind == json::Value::Num ? def.n : p.min;
        if (d < p.min) d = p.min;
        if (d > p.max) d = p.max;
        p.def = std::to_string((int)d);
        textPair(e["units"], p.unitsEn, p.unitsZh, kMaxUnitsBytes);
        if (p.unitsEn.empty()) p.unitsEn = p.unitsZh;
    }
    return true;
}

// The declaration of mod `id`: the "settings" array of its manifest, read from the file each time.
std::vector<ParsedSetting> parseModSettings(const std::string& id, const std::wstring& manifest)
{
    std::vector<ParsedSetting> list;
    std::ifstream f(manifest, std::ios::binary);
    if (!f) return list;
    std::ostringstream ss; ss << f.rdbuf();
    json::Value v; std::string err;
    if (!json::parse(ss.str(), v, err)) return list;
    const json::Value& arr = v["settings"];
    if (arr.kind == json::Value::Arr) {
        std::set<std::string> seen;
        for (size_t i = 0; i < arr.a.size(); ++i) {
            if (list.size() >= kMaxSettingsPerMod) {
                settingsWarn(id, "more than " + std::to_string(kMaxSettingsPerMod) + " entries - the rest are ignored");
                break;
            }
            ParsedSetting p;
            if (!parseSettingEntry(id, i, arr.a[i], p)) continue;
            if (!seen.insert(p.key).second) { settingsWarn(id, "key \"" + p.key + "\" is declared twice - the second is skipped"); continue; }
            list.push_back(std::move(p));
        }
    } else if (!arr.isNull()) {
        settingsWarn(id, "\"settings\" is not an array - ignored");
    }
    return list;
}

// One declared setting of a mod, for the typed accessors and for validating writes. Parsed again
// only when the mod's mod.json changed (a mod may be reinstalled without a restart).
struct DeclCache {
    std::wstring manifest;
    FILETIME stamp{};
    std::vector<ParsedSetting> list;
};
std::map<std::string, DeclCache> g_declared;
LoaderMutex g_declaredMx;

// Any thread (settingGet* run on mod threads): the manifest path comes from modManifest, never from g_mods.
bool declaredSetting(const std::string& id, const std::string& key, ParsedSetting& out)
{
    std::wstring manifest;
    if (!modManifest(id, manifest)) return false;
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(manifest.c_str(), GetFileExInfoStandard, &a)) return false;
    std::lock_guard<LoaderMutex> lock(g_declaredMx);
    DeclCache& c = g_declared[id];
    if (c.manifest != manifest || CompareFileTime(&c.stamp, &a.ftLastWriteTime) != 0) {
        c.list = parseModSettings(id, manifest);
        c.manifest = manifest;
        c.stamp = a.ftLastWriteTime;
    }
    for (const auto& p : c.list)
        if (p.key == key) { out = p; return true; }
    return false;
}

// How many settings mod `id` declares (the Mods tab draws its gear when > 0). Cached like declaredSetting.
int declaredSettingCount(const std::string& id)
{
    std::wstring manifest;
    if (!modManifest(id, manifest)) return 0;
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(manifest.c_str(), GetFileExInfoStandard, &a)) return 0;
    std::lock_guard<LoaderMutex> lock(g_declaredMx);
    DeclCache& c = g_declared[id];
    if (c.manifest != manifest || CompareFileTime(&c.stamp, &a.ftLastWriteTime) != 0) {
        c.list = parseModSettings(id, manifest);
        c.manifest = manifest;
        c.stamp = a.ftLastWriteTime;
    }
    return (int)c.list.size();
}

// Every setting mod `id` declares, in declaration order (cached like declaredSetting). False when the mod has no manifest.
bool declaredAll(const std::string& id, std::vector<ParsedSetting>& out)
{
    std::wstring manifest;
    if (!modManifest(id, manifest)) return false;
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(manifest.c_str(), GetFileExInfoStandard, &a)) return false;
    std::lock_guard<LoaderMutex> lock(g_declaredMx);
    DeclCache& c = g_declared[id];
    if (c.manifest != manifest || CompareFileTime(&c.stamp, &a.ftLastWriteTime) != 0) {
        c.list = parseModSettings(id, manifest);
        c.manifest = manifest;
        c.stamp = a.ftLastWriteTime;
    }
    out = c.list;
    return true;
}

// Integer / on-off text as the mods read it: surrounding blanks are ignored.
bool parseIntText(const std::string& s, int32_t& out)
{
    const char* p = s.data();
    const char* end = p + s.size();
    while (p < end && (*p == ' ' || *p == '\t')) ++p;
    long long v = 0;
    auto r = std::from_chars(p, end, v, 10);
    if (r.ec != std::errc() || r.ptr == p) return false;
    p = r.ptr;
    while (p < end && (*p == ' ' || *p == '\t')) ++p;
    if (p != end) return false;
    out = (int32_t)std::clamp<long long>(v, INT32_MIN, INT32_MAX);
    return true;
}

bool parseBoolText(const std::string& s, bool& out)
{
    std::string lo;
    for (unsigned char c : s) if (c != ' ' && c != '\t') lo.push_back((char)std::tolower(c));
    if (lo == "true" || lo == "1" || lo == "yes" || lo == "on") { out = true; return true; }
    if (lo == "false" || lo == "0" || lo == "no" || lo == "off") { out = false; return true; }
    return false;
}

// `text` as stored for a declared setting (clamped int, true / false); anything that means
// nothing for the declaration stays as given.
std::string normalizedText(const ParsedSetting& d, const std::string& text)
{
    if (d.type == CU_SETTING_INT) {
        int32_t v = 0;
        if (parseIntText(text, v)) return std::to_string(std::clamp(v, (int32_t)d.min, (int32_t)d.max));
    } else if (d.type == CU_SETTING_BOOL) {
        bool b = false;
        if (parseBoolText(text, b)) return b ? "true" : "false";
    } else if (d.type == CU_SETTING_TEXT) {
        return settingtext::normalize(text, (size_t)d.max);
    }
    return text;
}

settingtext::Decl textDecl(const ParsedSetting& d)
{
    settingtext::Decl t;
    t.def = d.def;
    t.maxLength = d.max;
    return t;
}

// The value a mod reads for a declared text setting: the stored text, else the declared default (missing,
// empty or bad text; bad text is logged once).
std::string effectiveText(const std::string& id, const ParsedSetting& d, const std::string* stored)
{
    std::string why;
    std::string v = settingtext::effective(stored, textDecl(d), &why);
    if (!why.empty()) settingsWarn(id, "setting '" + d.key + "': stored text " + why + " - using the default");
    return v;
}

// settingGet: raw stored text, except that a declared text setting reads as the mod should use it.
int settingGetEffective(const std::string& id, const char* key, char* buf, int cap)
{
    ParsedSetting d;
    if (!key || !declaredSetting(id, key, d) || d.type != CU_SETTING_TEXT) return settingGetFor(id, key, buf, cap);
    std::string stored;
    bool has = settingGetText(id, key, stored);
    std::string v = effectiveText(id, d, has ? &stored : nullptr);
    if (buf && cap > 0) strncpy_s(buf, cap, v.c_str(), _TRUNCATE);
    return (int)v.size();
}

// Stores a value. For a declared setting the text is normalized first; when it differs from what
// the mod was reading, the mod's subscribers hear of it if the user changed it (`fromUser`: the
// Settings page), otherwise an open page is brought up to date. A text equal to the declared
// default is stored as "" (so a later default in mod.json is followed), and a text field whose
// typed text is not what the mod now reads (cleaned, cleared, blanks) is set to that value.
bool commitSetting(const std::string& id, const std::string& key, const std::string& text, bool fromUser)
{
    if (key.empty()) return false;
    ParsedSetting d;
    bool declared = declaredSetting(id, key, d);
    bool isText = declared && d.type == CU_SETTING_TEXT;
    std::string next = declared ? normalizedText(d, text) : text;
    if (isText && next == d.def) next.clear();
    bool resync = isText && fromUser && effectiveText(id, d, &next) != text;
    std::string prev;
    bool stored = settingGetText(id, key, prev);
    if ((stored && prev == next) || (isText && !stored && next.empty())) {
        if (resync) postToUi([] { settings::syncPage(); });
        return true;
    }
    if (!settingSetFor(id, key, next)) return false;
    if (!declared) return true;
    if (isText) {                              // compare what the mod reads ("" and bad text read as the default)
        prev = effectiveText(id, d, stored ? &prev : nullptr);
        next = effectiveText(id, d, &next);
    } else {
        prev = stored ? normalizedText(d, prev) : d.def;
    }
    if (prev != next && fromUser) modsettings::notify(id, key);     // the value itself stays out of the log
    if ((prev != next && !fromUser) || resync) postToUi([] { settings::syncPage(); });
    return true;
}

// Settings > Mods > Restore defaults: every setting the mod declares (mod.json "settings") is taken out of its settings file, so it
// reads as its declared default again and follows a later change of the default. Keys the mod keeps on its own (window sizes,
// dividers, last choices) are not declared and stay, and so do its key commands and project data (other places). The mod's
// subscribers (settingSubscribe) hear of each setting whose value changed, as for a change on the page, and an open page is brought
// up to date. 1 = restored, 0 = none of them was stored, -1 = the file cannot be read or written (left as it was), -2 = no such mod.
int restoreModSettings(const std::string& id)
{
    std::vector<ParsedSetting> decl;
    if (!declaredAll(id, decl)) return -2;
    std::set<std::string> keys;
    std::erase_if(decl, [](const ParsedSetting& d) { return d.type == CU_SETTING_BUTTON || d.type == CU_SETTING_LIST; });   // no defaults
    for (const auto& d : decl) keys.insert(d.key);
    std::vector<std::string> changed;
    settingsfile::Restore r;
    {
        std::lock_guard<LoaderMutex> lock(g_settingsMx);
        g_settingsCache.erase(id);
        std::map<std::string, std::string> stored;
        if (!readSettings(id, stored)) return -1;
        for (const auto& d : decl) {                       // what the mod reads now, against what it reads once the key is gone
            auto it = stored.find(d.key);
            if (it == stored.end()) continue;
            bool same = d.type == CU_SETTING_TEXT ? effectiveText(id, d, &it->second) == effectiveText(id, d, nullptr)
                                                  : normalizedText(d, it->second) == normalizedText(d, d.def);
            if (!same) changed.push_back(d.key);
        }
        r = settingsfile::removeKeys(settingsPath(id), keys);
    }
    if (r == settingsfile::Restore::Unreadable || r == settingsfile::Restore::WriteFailed) {
        CU_LOGW("settings: %s could not be restored to its defaults (%s)", id.c_str(),
                r == settingsfile::Restore::Unreadable ? "the file cannot be read" : "the file could not be written");
        return -1;
    }
    if (r == settingsfile::Restore::Nothing) return 0;
    CU_LOGI("settings: %s restored to its defaults (%zu changed)", id.c_str(), changed.size());
    for (const std::string& k : changed) modsettings::notify(id, k);
    postToUi([] { settings::syncPage(); });
    return 1;
}

int apiSettingGet(const CuHost* self, const char* key, char* buf, int cap)
{
    return settingGetEffective(idOf(self), key, buf, cap);
}

void apiSettingSet(const CuHost* self, const char* key, const char* value)
{
    Table* t = liveTableOf(self);
    if (!t || !key || !*key) return;
    commitSetting(t->id, key, value ? value : "", false);
}

int32_t apiSettingGetInt(const CuHost* self, const char* key, int32_t fallback)
{
    Table* t = tableOf(self);
    if (!t || !key || !*key) return fallback;
    ParsedSetting d;
    bool declared = declaredSetting(t->id, key, d) && d.type == CU_SETTING_INT;
    std::string text;
    int32_t v = 0;
    if (settingGetText(t->id, key, text) && parseIntText(text, v))
        return declared ? std::clamp(v, (int32_t)d.min, (int32_t)d.max) : v;
    if (declared && parseIntText(d.def, v)) return v;
    return fallback;
}

int apiSettingSetInt(const CuHost* self, const char* key, int32_t value)
{
    Table* t = liveTableOf(self);
    if (!t || !key || !*key) return -1;
    return commitSetting(t->id, key, std::to_string(value), false) ? 0 : -1;
}

int apiSettingGetBool(const CuHost* self, const char* key, int fallback)
{
    Table* t = tableOf(self);
    if (!t || !key || !*key) return fallback ? 1 : 0;
    ParsedSetting d;
    bool declared = declaredSetting(t->id, key, d) && d.type == CU_SETTING_BOOL;
    std::string text;
    bool b = false;
    if (settingGetText(t->id, key, text) && parseBoolText(text, b)) return b ? 1 : 0;
    if (declared && parseBoolText(d.def, b)) return b ? 1 : 0;
    return fallback ? 1 : 0;
}

int apiSettingSetBool(const CuHost* self, const char* key, int value)
{
    Table* t = liveTableOf(self);
    if (!t || !key || !*key) return -1;
    return commitSetting(t->id, key, value ? "true" : "false", false) ? 0 : -1;
}

int apiSettingSubscribe(const CuHost* self, CuSettingChangedFn fn, void* user)
{
    Table* t = liveTableOf(self);
    HMODULE m = t ? t->module.load() : nullptr;
    if (!t || !m || !fn) return 0;
    hooks::enableStartHooks(t->id);
    return modsettings::subscribe(t->id, m, fn, user);
}

void apiSettingUnsubscribe(int token)
{
    modsettings::unsubscribe(token);
}

// ---------------------------------------------------------------- zone
int apiZoneTabRegister(const CuHost* self, const CuZoneTabDesc* d) { return d ? zone::registerTab(*d, idOf(self)) : -1; }
void apiZoneTabUnregister(const char* id) { if (id) zone::unregisterTab(id); }
int apiZoneTabRegisterIn(const CuHost* self, uint32_t zones, const CuZoneTabDesc* d) { return d ? zone::registerTabIn(zones, *d, idOf(self)) : -1; }
void apiZoneTabUnregisterIn(const char* id, uint32_t zones) { if (id) zone::unregisterTabIn(id, zones); }
int apiCanvasZone(CuCanvas c)
{
    if (!c) return 0;
    CanvasBinding* b = reinterpret_cast<Canvas*>(c)->binding();
    return b ? (int)b->zone : 0;
}

// ---------------------------------------------------------------- track Inspector sections
int apiInspectorSectionRegister(const CuHost* self, const CuInspectorSectionDesc* d)
{
    return d ? inspector::registerSection(*d, idOf(self)) : -1;
}
void apiInspectorSectionUnregister(const CuHost* self, const char* id) { if (id) inspector::unregisterSection(id, idOf(self)); }
int apiInspectorSectionSetHeight(const CuHost* self, const char* id, float h)
{
    return id ? inspector::setHeight(id, h, idOf(self)) : -1;
}
int apiCanvasInspectorTrack(CuCanvas c, CuInspectorTrack* out) { return inspector::trackOf(c, out); }

// ---------------------------------------------------------------- every track (0.7.0)
// No `self` in these: the calling mod is the one whose callback runs, else the one whose code made the call (its own
// window procedure, timer or postToUi task). trackWatch counts per mod, TRACKS_CHANGED goes to the mods that called.
std::string callerId(void* returnAddress)
{
    // Off the UI thread nobody is named (the model refuses and logs the call): g_current is the UI thread's alone.
    if (!onUiThread()) return {};
    if (!currentOwner().empty()) return currentOwner();
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(returnAddress), &m) || !m)
        return {};
    for (const auto& [id, t] : g_current)
        if (t->module.load() == m) return id;
    return {};
}
int apiTrackList(CuTrack* out, int cap) { return model::trackList(callerId(_ReturnAddress()), out, cap); }
int apiTrackInfo(CuTrack t, CuTrackInfo* out) { return model::trackInfo(callerId(_ReturnAddress()), t, out); }
int apiTrackWatch(CuTrack t, int on) { return model::trackWatch(callerId(_ReturnAddress()), t, on); }
// Track Quick Controls (0.8.0): the same caller rule; gestures and learn belong to the mod that made them.
int apiTrackQcRead(CuTrack t, CuTrackQcSlot* out, int cap, int* flags)
{
    return model::trackQcRead(callerId(_ReturnAddress()), t, out, cap, flags);
}
int apiTrackQcAssign(CuTrack t, int slot, CuInsert i, uint32_t paramId)
{
    return model::trackQcAssign(callerId(_ReturnAddress()), t, slot, i, paramId);
}
int apiTrackQcClear(CuTrack t, int slot) { return model::trackQcClear(callerId(_ReturnAddress()), t, slot); }
int apiTrackQcEdit(CuTrack t, int slot, int phase, double v)
{
    return model::trackQcEdit(callerId(_ReturnAddress()), t, slot, phase, v);
}
int apiTrackQcLearn(CuTrack t, int slot, int on) { return model::trackQcLearn(callerId(_ReturnAddress()), t, slot, on); }
int apiTrackQcHeader(CuTrack t, const char* name, int32_t set, int32_t* value)
{
    return model::trackQcHeader(callerId(_ReturnAddress()), t, name, set, value);
}
int apiModulatorLearn(CuInsert m, int on) { return model::modulatorLearn(callerId(_ReturnAddress()), m, on); }
int apiModulationList(CuInsert i, CuModConnection* out, int cap) { return model::modulationList(callerId(_ReturnAddress()), i, out, cap); }
int apiModulatorOutputs(CuInsert m, uint32_t* ids, int cap) { return model::modulatorOutputs(callerId(_ReturnAddress()), m, ids, cap); }
int apiModulationConnect(CuInsert m, int output, CuInsert target, uint32_t paramId, int checkOnly)
{
    return model::modulationConnect(callerId(_ReturnAddress()), m, output, target, paramId, checkOnly);
}
int apiModulationSet(const CuModConnection* c, uint32_t fields) { return model::modulationSet(callerId(_ReturnAddress()), c, fields); }
int apiModulationRemove(const CuModConnection* c) { return model::modulationRemove(callerId(_ReturnAddress()), c); }
int apiModulationRetarget(const CuModConnection* c, CuInsert target, uint32_t paramId)
{
    return model::modulationRetarget(callerId(_ReturnAddress()), c, target, paramId);
}
int apiParamRootValue(CuInsert i, uint32_t id, double* out) { return model::paramRootValue(callerId(_ReturnAddress()), i, id, out); }

// Per-project data (0.9.0): the key belongs to the calling mod (self).
int apiProjectDataGet(const CuHost* self, int place, const char* key, char* buf, int cap)
{
    return projectdata::get(idOf(self), place, key, buf, cap);
}
int apiProjectDataSet(const CuHost* self, int place, const char* key, const char* json)
{
    return projectdata::set(idOf(self), place, key, json);
}
int apiProjectDataDelete(const CuHost* self, int place, const char* key) { return projectdata::remove(idOf(self), place, key); }

// ---------------------------------------------------------------- child views / float windows / project dir
CuChildView apiChildViewCreate(const CuHost* self, CuCanvas c, const CuChildViewDesc* d)
{
    return childview::create(idOf(self), c, d);
}
CuFloatWindow apiFloatWindowCreate(const CuHost* self, CuCanvas ownerCanvas, const CuFloatWindowDesc* d)
{
    return childview::floatCreate(idOf(self), ownerCanvas, d);
}
int apiProjectDir(char* buf, int cap)
{
    if (!onUiThread()) { if (buf && cap > 0) buf[0] = 0; return 0; }
    std::string dir;
    if (!cb::activeProjectDir(dir)) {
        if (buf && cap > 0) buf[0] = 0;
        return 0;
    }
    if (buf && cap > 0) strncpy_s(buf, cap, dir.c_str(), _TRUNCATE);
    return (int)dir.size();
}

// ---------------------------------------------------------------- canvas
Canvas* C(CuCanvas c) { return reinterpret_cast<Canvas*>(c); }
void*   apiCanvasUser(CuCanvas c) { return c ? C(c)->user() : nullptr; }
void    apiCanvasSetData(CuCanvas c, void* d) { if (c) C(c)->setData(d); }
void*   apiCanvasData(CuCanvas c) { return c ? C(c)->data() : nullptr; }
CuRect  apiCanvasBounds(CuCanvas c) { return c ? C(c)->bounds() : CuRect{}; }
void    apiCanvasInvalidate(CuCanvas c) { if (c) C(c)->invalidate(); }
void    apiCanvasCapture(CuCanvas c, int on) { if (c) C(c)->captureMouse(on != 0); }
void    apiCanvasFocus(CuCanvas c) { if (c) C(c)->focus(); }
void    apiCanvasCursor(CuCanvas c, int k) { if (c) C(c)->setCursor(k); }
int     apiCanvasVisible(CuCanvas c) { return (c && C(c)->visible()) ? 1 : 0; }
void    apiCanvasSetVisibilityCallback(CuCanvas c, CuCanvasVisibilityFn fn, void* user)
{
    if (c && onUiThread()) C(c)->setVisibilityCallback(fn, user);
}
void    apiCanvasSetTooltip(CuCanvas c, const char* utf8, const CuRect* anchorDip)
{
    if (c && onUiThread()) C(c)->setTooltip(utf8, anchorDip);
}
int     apiCubaseTranslate(const char* englishKey, char* buf, int cap)
{
    if (!englishKey || !*englishKey) {
        if (buf && cap > 0) buf[0] = 0;
        return 0;
    }
    std::string out = onUiThread() ? narrow(i18n::cubaseTranslate(widen(englishKey).c_str()))
                                   : std::string(englishKey);
    if (buf && cap > 0) {
        size_t n = std::min<size_t>(out.size(), (size_t)cap - 1);
        if (n < out.size()) while (n > 0 && ((unsigned char)out[n] & 0xC0) == 0x80) --n;
        memcpy(buf, out.data(), n);
        buf[n] = 0;
    }
    return (int)out.size();
}
int apiCommandSetHandler(const CuHost* self, const char* commandId, CuCommandFn fn, void* user)
{
    Table* t = tableOf(self);
    HMODULE m = t ? t->module.load() : nullptr;
    if (!t || !m) return 0;                // unknown caller or a retired build
    hooks::enableStartHooks(t->id);
    return keycmd::setHandler(t->id, m, commandId, fn, user);
}
CuEmbed apiEmbedOpen(const CuHost* self, CuCanvas c, CuInsert i, const CuEmbedDesc* d, CuEmbedInfo* out)
{
    return embed::open(idOf(self), c, i, d, out);
}
int apiZoneHeightRequest(const CuHost* self, CuCanvas c, float minCanvasHeight)
{
    return embed::zoneHeightRequest(idOf(self), c, minCanvasHeight);
}
int apiZoneHeightRequestFlex(const CuHost* self, CuCanvas c, float need, float floor)
{
    return embed::zoneHeightRequestFlex(idOf(self), c, need, floor);
}
int apiToggleModulations(const CuHost* self, CuInsert i, CuCanvas c, const CuPoint* anchor)
{
    return model::insertToggleModulations(idOf(self), i, c, anchor);
}
int apiToggleQuickControls(const CuHost* self, CuInsert i, CuCanvas c, const CuPoint* anchor)
{
    return model::insertToggleQuickControls(idOf(self), i, c, anchor);
}
int apiQcLearn(const CuHost* self, CuInsert i, int on)
{
    return model::insertQcLearn(idOf(self), i, on);
}
int apiModDrawerSet(const CuHost* self, CuInsert i, CuCanvas canvas, const CuRect* rect, const CuRect* clip)
{
    return model::insertModDrawerSet(idOf(self), i, canvas, rect, clip);
}
void apiModDrawerClose(const CuHost* self, CuInsert i) { model::insertModDrawerClose(idOf(self), i); }
int apiModDrawerOpen(const CuHost* self, CuInsert i) { return model::insertModDrawerOpen(idOf(self), i); }
int apiTrackModPanel(const CuHost* self, int id, CuTrack t, CuCanvas canvas, const CuRect* rect, const CuRect* clip, int flags)
{
    return model::trackModPanel(idOf(self), id, t, canvas, rect, clip, flags);
}

int apiQcLearnPoll(const CuHost* self, CuInsert i, uint32_t* paramId)
{
    return model::insertQcLearnPoll(idOf(self), i, paramId);
}
CuColor apiStyleColor(CuColorRole r) { return style::color(r); }
CuColor apiSkinColor(const char* n, CuColor f) { return style::skinColor(n, f); }
uint32_t apiIconGlyph(const char* n) { return style::iconGlyph(n); }

void  dFill(CuCanvas c, CuRect r, CuColor col, float rad) { C(c)->fillRect(r, col, rad); }
void  dStroke(CuCanvas c, CuRect r, CuColor col, float rad, float w) { C(c)->strokeRect(r, col, rad, w); }
void  dLine(CuCanvas c, CuPoint a, CuPoint b, CuColor col, float w) { C(c)->line(a, b, col, w); }
void  dArc(CuCanvas c, CuPoint ctr, float r, float s, float sw, CuColor col, float w) { C(c)->arc(ctr, r, s, sw, col, w); }
void  dCircle(CuCanvas c, CuPoint ctr, float r, CuColor col, int f, float w) { C(c)->circle(ctr, r, col, f != 0, w); }
void  dText(CuCanvas c, CuRect r, const char* s, CuFontRole f, CuColor col, CuAlign a) { C(c)->text(r, s, f, col, a); }
void  dTextRot(CuCanvas c, CuRect r, const char* s, CuFontRole f, CuColor col) { C(c)->textRotated(r, s, f, col); }
void  dIcon(CuCanvas c, CuRect r, uint32_t g, CuColor col, float sz) { C(c)->icon(r, g, col, sz); }
float dMeasure(CuCanvas c, const char* s, CuFontRole f) { return C(c)->measure(s, f); }
void  dPushClip(CuCanvas c, CuRect r) { C(c)->pushClip(r); }
void  dPopClip(CuCanvas c) { C(c)->popClip(); }

// ---------------------------------------------------------------- skin
int    apiSkinAddXml(const char* x) { return cb::skinAddXml(x) ? 0 : -1; }
int    apiSkinHasTemplate(const char* n) { return cb::skinHasTemplate(n) ? 1 : 0; }
void   apiSkinDefineCondition(const char* n) { cb::skinDefineCondition(n); }
CuController apiCtrlCreate(const CuHost* self, const CuControllerClass* cls) { return cls ? ctrl::create(*cls, idOf(self)) : nullptr; }
void   apiCtrlRelease(CuController c) { ctrl::release(c); }
void*  apiCtrlUser(CuController c) { return ctrl::user(c); }
int    apiValueAdd(CuController c, int tag, const char* n) { return ctrl::addValue(c, tag, n); }
int    apiValueGetBool(CuController c, int tag) { return ctrl::getInt(c, tag) ? 1 : 0; }
void   apiValueSetBool(CuController c, int tag, int v) { ctrl::setInt(c, tag, v ? 1 : 0); }
CuView apiSkinCreateView(const char* t, CuController c)
{
    return (CuView)cb::skinCreateView(t, c ? cb::controllerIController(ctrl::native(c)) : nullptr);
}
int    apiValueAddText(CuController c, int tag, const char* n) { return ctrl::addString(c, tag, n); }
int    apiValueGetText(CuController c, int tag, char* buf, int cap)
{
    std::string s = ctrl::getString(c, tag);
    if (buf && cap > 0) strncpy_s(buf, cap, s.c_str(), _TRUNCATE);
    return (int)s.size();
}
int     apiValueAddInt(CuController c, int tag, const char* n, int32_t minVal, int32_t maxVal, int32_t defVal)
{
    return ctrl::addInt(c, tag, n, minVal, maxVal, defVal);
}
int32_t apiValueGetInt(CuController c, int tag) { return (int32_t)ctrl::getInt(c, tag); }
void    apiValueSetInt(CuController c, int tag, int32_t v) { ctrl::setInt(c, tag, (int)v); }

// Keys live for the whole session: callers keep the pointer in XML they build later.
std::set<std::string> g_textKeys;
const char* apiSkinText(const char* utf8)
{
    if (!utf8 || !i18n::ready()) return nullptr;
    return g_textKeys.insert(i18n::key(utf8)).first->c_str();
}

// ---------------------------------------------------------------- loader UI api
// For the built-in settings UI module only. Mod lists skip built-in entries; load /
// unload work is queued as loader work (no owner), which is what lets it unload
// other modules - a task the UI module queued itself would run as a mod frame.
ModInfo* userModAt(int i)
{
    for (auto& m : mods()) {
        if (m.builtin) continue;
        if (i-- == 0) return &m;
    }
    return nullptr;
}

int uiModCount()
{
    int n = 0;
    for (auto& m : mods()) n += m.builtin ? 0 : 1;
    return n;
}

int uiModAt(int i, CuModEntry* o)
{
    ModInfo* m = userModAt(i);
    if (!m || !o) return 0;
    const char* lang = i18n::uiLanguage();
    o->id = m->id.c_str();
    o->name = m->nameFor(lang).c_str();
    o->version = m->version.c_str();
    o->author = m->author.c_str();
    o->description = m->descriptionFor(lang).c_str();   // chosen now: the UI language is known by the time a page lists mods
    o->error = m->error.c_str();
    o->enabled = m->enabled;
    o->compatible = m->compatible;
    o->loaded = m->module != nullptr;
    o->hasDll = !m->dllPath.empty();
    o->hotReload = m->hotReload;
    o->usesHooks = (m->usesHooks || m->usesPatches) ? 1 : 0;
    o->generation = m->generation;
    return 1;
}

ModInfo* userMod(const std::string& id)
{
    ModInfo* m = findMod(id);
    return m && !m->builtin ? m : nullptr;
}

void uiSetModEnabled(const char* id, int on)
{
    if (!id) return;
    postToUi([id = std::string(id), on = on != 0] {
        if (ModInfo* m = userMod(id); m && m->enabled != on) setModEnabled(id, on);
        manager::refresh();
    });
}

void uiReloadMod(const char* id)
{
    if (!id) return;
    postToUi([id = std::string(id)] {
        if (!userMod(id)) return;
        std::string why;
        if (!reloadMod(id, &why)) {
            CU_LOGW("reload %s failed: %s", id.c_str(), why.c_str());
            if (ModInfo* m = userMod(id)) m->error = why;
        }
        manager::refresh();
    });
}

void uiInstall() { postToUi([] { manager::installFromDialog(); }); }
void uiOpenFolder() { ShellExecuteW(nullptr, L"open", modsDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL); }
void uiOpenLog() { logFlush(); ShellExecuteW(nullptr, L"open", logPath().c_str(), nullptr, nullptr, SW_SHOWNORMAL); }
int  uiInternals() { return cb::ready() ? 1 : 0; }
void uiSetSettingsPage(const CuHost* self, CuView (*create)(void*), void (*sync)(void*), void* user)
{
    settings::setPageProvider(idOf(self), create, sync, user);
}

int uiRefreshSettingsPage() { return settings::refreshPage() ? 1 : 0; }

// ---- per-mod settings on the page: the declaration is read from the manifest when the page asks ----
std::map<std::string, std::vector<ParsedSetting>> g_parsedSettings;   // mod id -> entries (strings valid until the next parse)

int uiModSettingCount(const char* modId)
{
    if (!modId) return 0;
    std::string id = modId;
    ModInfo* m = userMod(id);
    auto& dst = g_parsedSettings[id];
    dst = m ? parseModSettings(id, m->dir + L"\\mod.json") : std::vector<ParsedSetting>();
    for (auto& p : dst) {
        p.opts.clear();
        if (p.type == CU_SETTING_LIST) {
            for (const auto& live : modsettings::options(id, p.key)) {
                p.optValue.push_back(live.value);
                p.optEn.push_back(live.label);
                p.optZh.emplace_back();
            }
        }
        for (size_t i = 0; i < p.optValue.size(); ++i)
            p.opts.push_back({ p.optValue[i].c_str(), p.optEn[i].c_str(), p.optZh[i].c_str() });
    }
    return (int)dst.size();
}

int uiModSettingAt(const char* modId, int index, CuModSetting* o)
{
    auto it = g_parsedSettings.find(modId ? modId : "");
    if (!o || it == g_parsedSettings.end() || index < 0 || index >= (int)it->second.size()) return 0;
    const ParsedSetting& p = it->second[index];
    o->key = p.key.c_str();
    o->type = p.type;
    o->labelEn = p.labelEn.c_str();
    o->labelZh = p.labelZh.c_str();
    o->hintEn = p.hintEn.c_str();
    o->hintZh = p.hintZh.c_str();
    o->unitsEn = p.unitsEn.c_str();
    o->unitsZh = p.unitsZh.c_str();
    o->defaultValue = p.def.c_str();
    o->min = p.min;
    o->max = p.max;
    o->optionCount = (int)p.opts.size();
    o->options = p.opts.data();
    return 1;
}

int uiModSettingGet(const char* modId, const char* key, char* buf, int cap)
{
    return modId ? settingGetEffective(modId, key, buf, cap) : -1;
}

// The user's change: stored, and the mod's subscribers (settingSubscribe) hear of it.
void uiModSettingSet(const char* modId, const char* key, const char* value)
{
    if (modId && key && userMod(modId)) commitSetting(modId, key, value ? value : "", true);
}

int uiPressModSetting(const char* modId, const char* key)
{
    ParsedSetting d;
    if (!modId || !key || !userMod(modId) || !declaredSetting(modId, key, d) || d.type != CU_SETTING_BUTTON) return 0;
    return modsettings::press(modId, key) ? 1 : 0;
}

int uiRestoreModSettings(const char* modId)
{
    return modId && userMod(modId) ? restoreModSettings(modId) : -2;
}

int uiRestartPending(const char* modId)
{
    if (!modId) return notice::coreOrUiPending();
    ModInfo* m = userMod(modId);
    return m && m->restartNeeded;
}

int uiModFaulted(const char* modId)
{
    return modId && userMod(modId) ? modFaulted(modId) : 0;
}

const char* uiCoreFault() { return coreFault().c_str(); }

int  uiValueAddInt(CuController c, int tag, const char* name, int min, int max) { return ctrl::addInt(c, tag, name, min, max); }
int  uiValueAddScroll(CuController c, int tag, const char* name) { return ctrl::addScroll(c, tag, name); }
int  uiFlushViewUpdates() { return cb::flushDeferredUpdates() ? 1 : 0; }
int  uiValueGetInt(CuController c, int tag) { return ctrl::getInt(c, tag); }
void uiValueSetInt(CuController c, int tag, int v) { ctrl::setInt(c, tag, v); }
void uiValueSetText(CuController c, int tag, const char* utf8) { ctrl::setString(c, tag, utf8 ? utf8 : ""); }

int uiModZoneInfo(const char* id, uint32_t* supportedZones, uint32_t* activeZone)
{
    if (!id || !userMod(id)) return 0;
    if (supportedZones) *supportedZones = modSupportedZones(id);
    if (activeZone) *activeZone = modActiveZone(id);
    return 1;
}

void uiSetModZone(const char* id, uint32_t zone)
{
    if (!id) return;
    postToUi([id = std::string(id), zone] {
        if (userMod(id)) setModPreferredZone(id, zone);
        manager::refresh();
    });
}

int uiModProjectData(const char* modId, char* project, int cap)
{
    if (project && cap > 0) project[0] = 0;
    if (!modId || !userMod(modId)) return 0;
    std::string name;
    int bits = projectdata::stored(modId, &name);
    if (project && cap > 0) snprintf(project, (size_t)cap, "%s", name.c_str());
    return bits;
}
int uiClearModProjectData(const char* modId, int all, const char* expectProject)
{
    if (!modId || !userMod(modId)) return projectdata::kNothing;
    return projectdata::clear(modId, all != 0, expectProject ? expectProject : "");
}
int uiCubaseAsk(const char* text, const char* first, const char* second)
{
    if (!text || !first || !second || !onUiThread()) return -1;
    return cb::alertChoose(widen(text).c_str(), widen(first).c_str(), widen(second).c_str());
}

void uiSetSettingsFocus(const CuHost* self, void (*focus)(void*, const char*), void* user)
{
    settings::setPageFocus(idOf(self), focus, user);
}

int uiSafeMode() { return (int)safestart::safeMode(); }

const char* uiModCrashed(const char* modId)
{
    ModInfo* m = modId ? userMod(modId) : nullptr;
    return m ? m->crashed.c_str() : "";
}

const char* uiCoreVersion() { return coreVersion(); }
int uiDeveloperMode() { return style::developerMode() ? 1 : 0; }

void uiSetPageProviderFor(const CuHost* self, int surface, CuView (*create)(void*), void (*sync)(void*), void* user)
{
    settings::setPageProviderFor(idOf(self), surface, create, sync, user);
}
int uiRefreshPageFor(int surface) { return settings::refreshPageFor(surface) ? 1 : 0; }
uint32_t uiModsTabZone() { return manager::modsTabZone(); }
void uiSetModsTabZone(uint32_t zone)
{
    // Queued: the tab may be the very page whose control asked (its view goes with the tab).
    postToUi([zone] {
        if (!manager::setModsTabZone(zone)) CU_LOGW("Mods tab: place 0x%x not taken", zone);
        manager::refresh();
    });
}
// The uninstall runs as an owner-less core task: the caller is the ui.dll (a widget callback or a ui::post task, both inside callMod),
// and uninstallMod frees the mod's entry and module, which must never happen inside a mod call. The project data (the user chose to
// delete it) goes inside that task, once the uninstall cannot be refused any more. The core shows what the user has to know: a clear
// that did not complete (nothing is uninstalled then), a folder in use, and an uninstall that could not start.
void runUninstall(const std::string& id, int flags)
{
    ModInfo* m = userMod(id);
    if (!m) return;
    const bool zh = !strcmp(i18n::uiLanguage(), "zh");
    const std::string name = m->nameFor(i18n::uiLanguage());
    auto say = [&](const std::string& text) {
        std::wstring ok = widen(zh ? "确定" : "OK"), log = widen(zh ? "打开日志" : "Open Log");
        if (cb::alertChoose(widen(text).c_str(), ok.c_str(), log.c_str()) == 2) uiOpenLog();
    };
    int clearResult = 0;
    std::function<bool()> before;
    if (flags & CU_UNINSTALL_CLEAR_DATA)
        before = [&] {
            clearResult = projectdata::clear(id, true, "");
            return clearResult >= 0;
        };
    Uninstall r = uninstallMod(id, (flags & CU_UNINSTALL_DELETE_SETTINGS) != 0, (flags & CU_UNINSTALL_DELETE_KEYS) != 0, before);
    CU_LOGI("uninstall %s: result %d (data %s, settings %s, key commands %s)", id.c_str(), (int)r, (flags & CU_UNINSTALL_CLEAR_DATA) ? "deleted" : "kept",
            (flags & CU_UNINSTALL_DELETE_SETTINGS) ? "deleted" : "kept", (flags & CU_UNINSTALL_DELETE_KEYS) ? "deleted" : "kept");
    switch (r) {
    case Uninstall::InUse:
        say("\"" + name + (zh ? "\"没能完全删除：有文件正在使用。它现在已关闭，文件夹会在下次启动时删除。"
                              : "\" could not be removed completely: a file is in use. It is off now and its folder is deleted at the next start."));
        break;
    case Uninstall::Busy:
        say("\"" + name + (zh ? "\"现在不能卸载：另一个安装或卸载正在进行。没有任何改动，请稍后再试。"
                              : "\" cannot be uninstalled right now: an install or another uninstall is running. Nothing was changed. Try again in a moment."));
        break;
    case Uninstall::Stopped: {
        const char* why = clearResult == projectdata::kBusy
            ? (zh ? "Cubase 正在保存项目，没有清除任何数据。请等保存完成后再试。"
                  : "Cubase is saving the project, so nothing was cleared. Try again when the save is done.")
            : (zh ? "有些数据没能删除（文件被占用或只读）。"
                  : "Some of the data could not be deleted (a file is in use or read-only).");
        say("\"" + name + (zh ? "\"的数据：" : "\" data: ") + why + (zh ? "没有卸载这个 Mod。" : " The mod was not uninstalled."));
        break;
    }
    default: break;
    }
    manager::refresh();
}

int uiUninstallMod(const char* modId, int flags)
{
    if (!modId || !userMod(modId)) return CU_UNINSTALL_UNKNOWN;
    postToUi([id = std::string(modId), flags] { runUninstall(id, flags); });
    return CU_UNINSTALL_QUEUED;
}
int uiModUninstallPending(const char* modId)
{
    ModInfo* m = modId ? userMod(modId) : nullptr;
    return m && m->uninstallPending ? 1 : 0;
}
int uiModSettingsStored(const char* modId)
{
    if (!modId || !userMod(modId)) return 0;
    return (settingsFileExists(modId) ? 1 : 0) | (keycmd::hasKept(modId) ? 2 : 0);
}

// ---- update check and changelog viewer (1.0.0)
int uiUpdateStatus(CuUpdateStatus* o)
{
    if (!o) return 0;
    static std::string error;
    updater::Status s = updater::status();
    error = s.error;
    *o = {};
    o->checking = s.checking;
    o->working = s.working;
    o->checked = s.checked;
    o->reached = s.reached;
    o->available = s.available;
    o->failed = s.failed;
    o->checkedAt = s.checkedAt;
    o->retryAt = s.retryAt;
    o->error = error.c_str();
    return 1;
}
int uiUpdateItem(const char* modId, CuUpdateItem* o)
{
    if (!o) return 0;
    static std::string version, error;
    updater::Item it = updater::itemFor(modId ? modId : "");
    version = it.version;
    error = it.error;
    *o = {};
    switch (it.state) {
    case updater::State::UpToDate: o->state = CU_UPDATE_UP_TO_DATE; break;
    case updater::State::Available: o->state = CU_UPDATE_AVAILABLE; break;
    case updater::State::Working: o->state = CU_UPDATE_WORKING; break;
    case updater::State::Installed: o->state = CU_UPDATE_INSTALLED; break;
    case updater::State::SetupStarted: o->state = CU_UPDATE_SETUP_STARTED; break;
    case updater::State::Staged: o->state = CU_UPDATE_STAGED; break;
    default: o->state = CU_UPDATE_NONE; break;
    }
    o->canInstall = it.canInstall;
    o->restart = it.restart;
    o->version = version.c_str();
    o->error = error.c_str();
    return 1;
}
// Queued: the page that asked is a widget of the ui.dll, and an install replaces mod files.
void uiCheckForUpdates() { postToUi([] { updater::checkNow(); }); }
void uiInstallUpdate(const char* modId) { postToUi([id = std::string(modId ? modId : "")] { updater::installUpdate(id); }); }
const char* uiChangelog(const char* modId)
{
    static std::string text;
    text = updater::changelogFor(modId ? modId : "");
    return text.c_str();
}
int uiAutoUpdateCheck() { return coreprefs::updateMode() != update::Mode::Off ? 1 : 0; }
void uiSetAutoUpdateCheck(int on)
{
    postToUi([on] {
        if (!on) coreprefs::setUpdateMode(update::Mode::Off);
        else if (coreprefs::updateMode() == update::Mode::Off) coreprefs::setUpdateMode(update::Mode::Notify);
        manager::refresh();
    });
}
// ---- update settings, version choice, download mirrors (1.0.0)
int uiUpdateMode()
{
    switch (coreprefs::updateMode()) {
    case update::Mode::Off: return CU_UPDATE_MODE_OFF;
    case update::Mode::Install: return CU_UPDATE_MODE_INSTALL;
    default: return CU_UPDATE_MODE_NOTIFY;
    }
}
void uiSetUpdateMode(int mode)
{
    postToUi([mode] {
        coreprefs::setUpdateMode(mode == CU_UPDATE_MODE_OFF ? update::Mode::Off : mode == CU_UPDATE_MODE_INSTALL ? update::Mode::Install : update::Mode::Notify);
        manager::refresh();
    });
}
int uiUpdateTarget() { return coreprefs::updateTarget() == update::AutoTarget::FixesOnly ? CU_UPDATE_TARGET_FIXES : CU_UPDATE_TARGET_LATEST; }
void uiSetUpdateTarget(int target)
{
    postToUi([target] {
        coreprefs::setUpdateTarget(target == CU_UPDATE_TARGET_FIXES ? update::AutoTarget::FixesOnly : update::AutoTarget::Latest);
        manager::refresh();
    });
}
int uiUpdateFrequency()
{
    switch (coreprefs::updateFrequency()) {
    case update::Frequency::EveryStart: return CU_UPDATE_EVERY_START;
    case update::Frequency::Weekly: return CU_UPDATE_WEEKLY;
    default: return CU_UPDATE_DAILY;
    }
}
void uiSetUpdateFrequency(int frequency)
{
    postToUi([frequency] {
        coreprefs::setUpdateFrequency(frequency == CU_UPDATE_EVERY_START ? update::Frequency::EveryStart
                                      : frequency == CU_UPDATE_WEEKLY ? update::Frequency::Weekly : update::Frequency::Daily);
        manager::refresh();
    });
}
const char* uiDownloadMirrors()
{
    static std::string text;
    text = coreprefs::downloadMirrors();
    return text.c_str();
}
// Written at once, not queued: the field shows what was typed, and a page sync before a queued write would put the old text back.
void uiSetDownloadMirrors(const char* text) { coreprefs::setDownloadMirrors(text ? text : ""); }
int uiVersionList(const char* modId, CuVersionList* o)
{
    if (!o) return 0;
    static std::string error;
    updater::VersionList v = updater::versionsFor(modId ? modId : "");
    error = v.error;
    *o = {};
    switch (v.state) {
    case updater::ListState::Loading: o->state = CU_VERSIONS_LOADING; break;
    case updater::ListState::Ready: o->state = CU_VERSIONS_READY; break;
    case updater::ListState::Failed: o->state = CU_VERSIONS_FAILED; break;
    case updater::ListState::Unavailable: o->state = CU_VERSIONS_UNAVAILABLE; break;
    default: o->state = CU_VERSIONS_NONE; break;
    }
    o->count = (int)v.rows.size();
    o->error = error.c_str();
    return 1;
}
int uiVersionAt(const char* modId, int index, CuVersionChoice* o)
{
    if (!o) return 0;
    static std::string version, minCubays;
    updater::VersionList v = updater::versionsFor(modId ? modId : "");
    if (index < 0 || index >= (int)v.rows.size()) return 0;
    const updater::VersionRow& r = v.rows[(size_t)index];
    version = r.version;
    minCubays = r.minCubays;
    *o = {};
    o->version = version.c_str();
    o->relation = r.relation;
    o->why = r.why == update::Why::Ok ? CU_VERSION_OK : r.why == update::Why::NeedsNewerCore ? CU_VERSION_NEEDS_NEWER_CORE : CU_VERSION_NO_PACKAGE;
    o->minCubays = minCubays.c_str();
    return 1;
}
void uiLoadVersions(const char* modId) { postToUi([id = std::string(modId ? modId : "")] { updater::loadVersions(id); }); }
void uiHideVersions(const char* modId) { postToUi([id = std::string(modId ? modId : "")] { updater::hideVersions(id); }); }
void uiInstallVersion(const char* modId, const char* version)
{
    postToUi([id = std::string(modId ? modId : ""), v = std::string(version ? version : "")] { updater::installVersion(id, v); });
}
int uiModAutoUpdate(const char* modId) { return modId && coreprefs::modAutoUpdate(modId) ? 1 : 0; }
void uiSetModAutoUpdate(const char* modId, int on)
{
    if (!modId || !*modId) return;
    postToUi([id = std::string(modId), on] {
        coreprefs::setModAutoUpdate(id, on != 0);
        manager::refresh();
    });
}

// ---- Restore defaults of Cubays' own section (1.2.0)
// 1 = restored, 0 = nothing was stored, -1 = cubays.json cannot be read or written (unchanged). The Mods tab goes back where the default
// puts it, queued like its own choice (the tab may be the very page whose button asked).
int uiRestoreCubaysSettings()
{
    switch (coreprefs::restoreDefaults()) {
    case coreprefs::Reset::Failed: return -1;
    case coreprefs::Reset::Nothing: return 0;
    default: break;
    }
    postToUi([] {
        manager::applyModsTabZone();
        manager::refresh();
    });
    return 1;
}
int uiCubaysSettingsAtDefault() { return coreprefs::atDefaults() ? 1 : 0; }

// ---- a mod's introduction page (1.0.0)
// Whether `docs\index.html` is in the mod's folder and inside it (manager_zip.h modIntroPage): the page offers Introduction for it.
int uiModIntro(const char* modId)
{
    ModInfo* m = modId ? userMod(modId) : nullptr;
    return m && !manager::modIntroPage(m->dir).empty() ? 1 : 0;
}
// Opens that file, and nothing else, with the system's handler for .html (the default browser). Found again here, not taken from the
// page: the file may have gone or been replaced since. 1 = handed to the system, 0 = not there or not inside the mod folder (nothing
// started), -1 = the system could not start it. CUBAYS_INTRO_NO_OPEN=1 logs the path and starts nothing (for tests on a machine
// whose screen must stay as it is).
int uiOpenModIntro(const char* modId)
{
    ModInfo* m = modId ? userMod(modId) : nullptr;
    std::string why = "no such mod";
    std::wstring page = m ? manager::modIntroPage(m->dir, &why) : std::wstring();
    if (page.empty()) {
        CU_LOGW("introduction of %s: not opened (%s)", modId ? modId : "?", why.c_str());
        return 0;
    }
    wchar_t flag[4]{};
    DWORD n = GetEnvironmentVariableW(L"CUBAYS_INTRO_NO_OPEN", flag, 4);
    if (n == 1 && flag[0] == L'1') {
        CU_LOGI("introduction of %s: would open %s (CUBAYS_INTRO_NO_OPEN=1: nothing started)", modId, narrow(page).c_str());
        return 1;
    }
    CU_LOGI("introduction of %s: opening %s", modId, narrow(page).c_str());
    auto r = (INT_PTR)ShellExecuteW(nullptr, L"open", page.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (r <= 32) {
        CU_LOGW("introduction of %s: the system could not open it (%d)", modId, (int)r);
        return -1;
    }
    return 1;
}

const CuUiApi g_uiApi = {
    CU_UI_API_VERSION, sizeof(CuUiApi),
    uiModCount, uiModAt, uiSetModEnabled, uiReloadMod, uiInstall, uiOpenFolder, uiOpenLog, uiInternals,
    uiSetSettingsPage,
    uiRefreshSettingsPage,
    uiModSettingCount, uiModSettingAt, uiModSettingGet, uiModSettingSet,
    uiValueAddInt, uiValueGetInt, uiValueSetInt,
    uiRestartPending,
    uiModFaulted,
    uiCoreFault,
    uiModZoneInfo, uiSetModZone,
    uiValueSetText,
    uiModProjectData, uiClearModProjectData, uiCubaseAsk,
    uiSetSettingsFocus,
    uiSafeMode,
    uiModCrashed,
    uiCoreVersion,
    uiDeveloperMode,
    uiSetPageProviderFor, uiRefreshPageFor,
    uiModsTabZone, uiSetModsTabZone,
    uiUninstallMod, uiModUninstallPending, uiModSettingsStored,
    uiUpdateStatus, uiUpdateItem, uiCheckForUpdates, uiInstallUpdate, uiChangelog, uiAutoUpdateCheck, uiSetAutoUpdateCheck,
    uiUpdateMode, uiSetUpdateMode, uiUpdateTarget, uiSetUpdateTarget, uiUpdateFrequency, uiSetUpdateFrequency,
    uiDownloadMirrors, uiSetDownloadMirrors, uiVersionList, uiVersionAt, uiLoadVersions, uiHideVersions, uiInstallVersion,
    uiModAutoUpdate, uiSetModAutoUpdate,
    uiValueAddScroll, uiFlushViewUpdates,
    uiModIntro, uiOpenModIntro,
    uiRestoreModSettings, uiRestoreCubaysSettings, uiCubaysSettingsAtDefault,
    uiPressModSetting,
};

const void* apiLoaderApi(const CuHost* self, uint32_t version)
{
    Table* t = tableOf(self);
    ModInfo* m = t ? findMod(t->id) : nullptr;
    if (!m || !m->builtin || version != CU_UI_API_VERSION) return nullptr;
    return &g_uiApi;
}

// ---------------------------------------------------------------- internals
void* apiResolve(const char* n) { return (void*)sym::get(n ? n : ""); }
void* apiVtable(const char* n, uint32_t off) { return n ? (void*)hooks::vtableOf(n, off) : nullptr; }
void* apiFindPattern(const char* p)
{
    if (!p) return nullptr;
    auto r = hooks::scan(p);
    return r.count == 1 ? (void*)r.first : nullptr;
}
void markHooks(const std::string& id) { if (ModInfo* m = findMod(id)) m->usesHooks = true; }
void markPatches(const std::string& id) { if (ModInfo* m = findMod(id)) m->usesPatches = true; }
bool keepsHooksOnExit(const std::string& id) { ModInfo* m = findMod(id); return m && m->keepHooksOnExit; }

int apiSubscribe(const CuHost* self, CuEventFn fn, void* user)
{
    std::string id = idOf(self);
    hooks::enableStartHooks(id);
    return model::subscribe(fn, user, id);
}

int apiHook(const CuHost* self, void* target, void* detour, void** orig)
{
    std::string id = idOf(self);
    markHooks(id);
    return hooks::hookChained((uintptr_t)target, detour, orig, id.c_str(), id.c_str(), keepsHooksOnExit(id)) ? 0 : -1;
}
int apiHookSymbol(const CuHost* self, const char* s, void* detour, void** orig)
{
    std::string id = idOf(self);
    markHooks(id);
    uintptr_t t = sym::get(s ? s : "");
    if (!t) { CU_LOGE("[%s] hookSymbol: '%s' unresolved", id.c_str(), s ? s : ""); return -2; }
    return hooks::hookChained(t, detour, orig, (id + ":" + s).c_str(), id.c_str(), keepsHooksOnExit(id)) ? 0 : -1;
}

int apiPatchCode(const CuHost* self, void* target, const void* expected, const void* replacement, size_t size)
{
    Table* tbl = liveTableOf(self);
    if (!tbl) return CU_PATCH_ERR_INVALID;
    int h = hooks::patchCode((uintptr_t)target, expected, replacement, size, tbl->id);
    if (h > 0) markPatches(tbl->id);
    return h;
}

int apiPatchSymbol(const CuHost* self, const char* symbol, int32_t offset,
                   const void* expected, const void* replacement, size_t size)
{
    Table* tbl = liveTableOf(self);
    if (!tbl || !symbol || !*symbol) return CU_PATCH_ERR_INVALID;
    if (!sym::trusted()) {
        CU_LOGE("[%s] patchSymbol '%s' refused: %s", tbl->id.c_str(), symbol, sym::trustNote().c_str());
        return CU_PATCH_ERR_UNRESOLVED;
    }
    uintptr_t base = sym::get(symbol);
    if (!base) {
        CU_LOGE("[%s] patchSymbol: '%s' unresolved", tbl->id.c_str(), symbol);
        return CU_PATCH_ERR_UNRESOLVED;
    }
    if (size == 0 || size > 64) return CU_PATCH_ERR_INVALID;
    int64_t shifted = (int64_t)base + (int64_t)offset;
    if (shifted <= 0 || UINTPTR_MAX - (uintptr_t)shifted < size) return CU_PATCH_ERR_INVALID;
    uintptr_t target = (uintptr_t)shifted;
    if (!hooks::isCodeAddr(target) || !hooks::isCodeAddr(target + size - 1)) {
        CU_LOGE("[%s] patchSymbol '%s'+%d refused: outside executable sections of host image",
                tbl->id.c_str(), symbol, offset);
        return CU_PATCH_ERR_INVALID;
    }
    std::string label = offset ? (std::string(symbol) + (offset > 0 ? "+" : "") + std::to_string(offset))
                               : std::string(symbol);
    int h = hooks::patchCode(target, expected, replacement, size, tbl->id, label.c_str());
    if (h > 0) markPatches(tbl->id);
    return h;
}

int apiUnpatchCode(const CuHost* self, int handle)
{
    Table* tbl = liveTableOf(self);
    if (!tbl) return CU_PATCH_ERR_INVALID;
    return hooks::unpatchCode(handle, tbl->id);
}

int apiRepatchCodeBatch(const CuHost* self, const CuRepatchItem* items, size_t count)
{
    Table* tbl = liveTableOf(self);
    if (!tbl) return CU_PATCH_ERR_INVALID;
    return hooks::repatchCodeBatch(items, count, tbl->id);
}

} // namespace

int modsettings::declaredCount(const std::string& modId) { return declaredSettingCount(modId); }
bool modsettings::takesOptions(const std::string& modId, const std::string& key)
{
    ParsedSetting d;
    return declaredSetting(modId, key, d) && d.type == CU_SETTING_LIST;
}

// A fresh table for this load of the mod (module must already be loaded).
const CuHost* makeHostTable(ModInfo& mod)
{
    auto* t = new Table();
    g_tables.push_back(t);
    if (auto it = g_current.find(mod.id); it != g_current.end()) it->second->module = nullptr;
    g_current[mod.id] = t;
    t->id = mod.id;
    t->dir = mod.dir;
    t->module = mod.module;
    CuHost& h = t->h;
    memset(&h, 0, sizeof h);
    static std::string hostVer;
    hostVer = hooks::host().version;

    // A mod built for an older layout generation (no CubaysModApi = generation 1, mods.cpp) is shown the part of the table
    // that generation and this one agree on, the rest zeroed (see the rule at CUBAYS_API_VERSION in cubays.h).
    uint32_t gen = mod.builtin ? CUBAYS_API_VERSION : std::max<uint32_t>(1, mod.hostApi);
    h.apiVersion = gen;
    h.structSize = gen < CUBAYS_API_VERSION ? (uint32_t)CU_HOST_COMMON_SIZE_GEN(gen) : (uint32_t)sizeof(CuHost);
    h.hostVersion = hostVer.c_str();
    h.modId = t->id.c_str();
    h.modDir = t->dir.c_str();

    h.log = apiLog;
    h.postToUi = apiPostToUi;
    h.settingGet = apiSettingGet;
    h.settingSet = apiSettingSet;

    h.zoneTabRegister = apiZoneTabRegister;
    h.zoneTabUnregister = apiZoneTabUnregister;

    h.canvasUser = apiCanvasUser;
    h.canvasSetData = apiCanvasSetData;
    h.canvasData = apiCanvasData;
    h.canvasBounds = apiCanvasBounds;
    h.canvasInvalidate = apiCanvasInvalidate;
    h.canvasCaptureMouse = apiCanvasCapture;
    h.canvasFocus = apiCanvasFocus;
    h.canvasSetCursor = apiCanvasCursor;
    h.styleColor = apiStyleColor;
    h.skinColor = apiSkinColor;
    h.iconGlyph = apiIconGlyph;
    h.drawFillRect = dFill;
    h.drawStrokeRect = dStroke;
    h.drawLine = dLine;
    h.drawArc = dArc;
    h.drawCircle = dCircle;
    h.drawText = dText;
    h.drawTextRotated = dTextRot;
    h.drawIcon = dIcon;
    h.measureText = dMeasure;
    h.pushClip = dPushClip;
    h.popClip = dPopClip;

    h.skinAddXml = apiSkinAddXml;
    h.skinHasTemplate = apiSkinHasTemplate;
    h.skinDefineCondition = apiSkinDefineCondition;
    h.controllerCreate = apiCtrlCreate;
    h.controllerRelease = apiCtrlRelease;
    h.controllerUser = apiCtrlUser;
    h.valueAdd = apiValueAdd;
    h.valueGetBool = apiValueGetBool;
    h.valueSetBool = apiValueSetBool;
    h.skinCreateView = apiSkinCreateView;

    h.activeTrack = model::activeTrack;
    h.trackName = model::trackName;
    h.insertCount = model::insertCount;
    h.insertAt = model::insertAt;
    h.insertSlotIndex = model::insertSlotIndex;
    h.insertName = model::insertName;
    h.insertBypassed = model::insertBypassed;
    h.setInsertBypassed = model::setInsertBypassed;
    h.insertActive = model::insertActive;
    h.setInsertActive = model::setInsertActive;
    h.openInsertEditor = model::openInsertEditor;
    h.insertEditController = model::insertEditController;
    h.paramCount = model::paramCount;
    h.paramInfo = model::paramInfo;
    h.paramGet = model::paramGet;
    h.paramToString = model::paramToString;
    h.paramBeginEdit = model::paramBeginEdit;
    h.paramPerformEdit = model::paramPerformEdit;
    h.paramEndEdit = model::paramEndEdit;
    h.subscribe = apiSubscribe;
    h.unsubscribe = model::unsubscribe;

    h.resolve = apiResolve;
    h.vtable = apiVtable;
    h.findPattern = apiFindPattern;
    h.hook = apiHook;
    h.hookSymbol = apiHookSymbol;

    h.valueAddText = apiValueAddText;
    h.valueGetText = apiValueGetText;
    h.skinText = apiSkinText;
    h.uiLanguage = i18n::uiLanguage;
    h.loaderApi = apiLoaderApi;
    // NULL where the selector cannot work (symbols missing on this build): mods hide their add buttons.
    h.insertOpenSelector = cb::selectorAvailable() ? model::insertOpenSelector : nullptr;
    h.insertEditorShown = model::insertEditorShown;
    h.showInsertEditor = model::showInsertEditor;

    h.canvasVisible = apiCanvasVisible;
    if (embed::available()) {
        h.embedOpen = apiEmbedOpen;
        h.embedClose = embed::close;
        h.embedSetBounds = embed::setBounds;
        h.embedSetVisible = embed::setVisible;
        h.embedGetInfo = embed::getInfo;
        h.embedCheckSize = embed::checkSize;
        h.embedResize = embed::resize;
        h.insertEmbedded = embed::insertEmbedded;
    }
    if (embed::zoneHeightAvailable()) {
        h.zoneHeightRequest = apiZoneHeightRequest;
        h.zoneHeightUpdate = embed::zoneHeightUpdate;
        h.zoneHeightRelease = embed::zoneHeightRelease;
        h.zoneHeightInfo = embed::zoneHeightInfo;
        h.zoneHeightRequestFlex = apiZoneHeightRequestFlex;
        h.zoneHeightUpdateFlex = embed::zoneHeightUpdateFlex;
    }
    h.canvasSetVisibilityCallback = apiCanvasSetVisibilityCallback;

    if (topbar::available()) {
        h.insertTopbarState = model::insertTopbarState;
        h.setInsertReadEnabled = model::setInsertReadEnabled;
        h.setInsertWriteEnabled = model::setInsertWriteEnabled;
        h.setInsertAB = model::setInsertAB;
        h.insertCopyAB = model::insertCopyAB;
        h.setInsertSidechainActive = model::setInsertSidechainActive;
        h.insertOpenSidechainSetup = model::insertOpenSidechainSetup;
        h.insertPresetName = model::insertPresetName;
        h.insertStepPreset = model::insertStepPreset;
        h.insertOpenPresetBrowser = model::insertOpenPresetBrowser;
        h.insertOpenPresetMenu = model::insertOpenPresetMenu;
        h.insertOpenFunctionsMenu = model::insertOpenFunctionsMenu;
        h.insertToggleModulations = apiToggleModulations;
        h.insertToggleQuickControls = apiToggleQuickControls;
        h.setInsertQcFocusLock = model::setInsertQcFocusLock;
        h.insertOpenQcFocusLockMenu = model::insertOpenQcFocusLockMenu;
        h.insertQcFocusLockedName = model::insertQcFocusLockedName;
        if (topbar::drawerAvailable()) {
            h.insertModDrawerSet = apiModDrawerSet;
            h.insertModDrawerClose = apiModDrawerClose;
            h.insertModDrawerOpen = apiModDrawerOpen;
        }
    }

    h.canvasSetTooltip = apiCanvasSetTooltip;
    h.cubaseTranslate = apiCubaseTranslate;

    h.patchCode = apiPatchCode;
    h.patchSymbol = apiPatchSymbol;
    h.unpatchCode = apiUnpatchCode;

    h.valueAddInt = apiValueAddInt;
    h.valueGetInt = apiValueGetInt;
    h.valueSetInt = apiValueSetInt;

    h.settingGetInt = apiSettingGetInt;
    h.settingSetInt = apiSettingSetInt;
    h.settingGetBool = apiSettingGetBool;
    h.settingSetBool = apiSettingSetBool;
    h.settingSubscribe = apiSettingSubscribe;
    h.settingUnsubscribe = apiSettingUnsubscribe;
    h.repatchCodeBatch = apiRepatchCodeBatch;
    h.commandSetHandler = apiCommandSetHandler;
    if (qc::available()) {
        h.insertQcRead = model::insertQcRead;
        h.insertQcAssign = model::insertQcAssign;
        h.insertQcClear = model::insertQcClear;
        h.insertQcGetDefaults = model::insertQcGetDefaults;
        h.insertQcRemoveAll = model::insertQcRemoveAll;
        h.insertQcLearn = apiQcLearn;
        h.insertQcLearnPoll = apiQcLearnPoll;
    }

    h.zoneTabRegisterIn = apiZoneTabRegisterIn;
    h.zoneTabUnregisterIn = apiZoneTabUnregisterIn;
    h.canvasZone = apiCanvasZone;

    h.childViewCreate = apiChildViewCreate;
    h.childViewDestroy = childview::destroy;
    h.childViewSetBounds = childview::setBounds;
    h.childViewSetVisible = childview::setVisible;
    h.childViewFocus = childview::focus;
    h.childViewAttachCanvas = childview::attachCanvas;
    h.childViewAttachFloat = childview::attachFloat;

    h.floatWindowCreate = apiFloatWindowCreate;
    h.floatWindowDestroy = childview::floatDestroy;
    h.floatWindowShow = childview::floatShow;
    h.floatWindowSetTitle = childview::floatSetTitle;
    h.floatWindowHwnd = childview::floatHwnd;
    h.floatWindowCanvas = childview::floatCanvas;
    h.canvasFloatWindow = childview::canvasWindow;
    h.canvasInActiveProject = childview::canvasInActiveProject;

    h.projectDir = apiProjectDir;

    h.inspectorSectionRegister = apiInspectorSectionRegister;
    h.inspectorSectionUnregister = apiInspectorSectionUnregister;
    h.inspectorSectionSetHeight = apiInspectorSectionSetHeight;
    h.canvasInspectorTrack = apiCanvasInspectorTrack;
    h.trackList = apiTrackList;
    h.trackInfo = apiTrackInfo;
    h.trackWatch = apiTrackWatch;
    if (qc::trackAvailable()) {
        h.trackQcRead = apiTrackQcRead;
        h.trackQcAssign = apiTrackQcAssign;
        h.trackQcClear = apiTrackQcClear;
        h.trackQcEdit = apiTrackQcEdit;
        if (qc::trackLearnAvailable()) h.trackQcLearn = apiTrackQcLearn;
    }
    h.trackQcHeader = qc::trackAvailable() ? apiTrackQcHeader : nullptr;
    h.projectDataGet = apiProjectDataGet;              // without the Cubase internals these return CU_PD_UNAVAILABLE
    h.projectDataSet = apiProjectDataSet;
    h.projectDataDelete = apiProjectDataDelete;
    if (model::modulatorsAvailable()) {
        h.modulatorCount = model::modulatorCount;
        h.modulatorAt = model::modulatorAt;
        h.modulatorOpenSelector = cb::selectorAvailable() ? model::modulatorOpenSelector : nullptr;
        h.modulatorRemove = model::modulatorRemove;
        h.modulatorMove = model::modulatorMove;
        h.modulatorsBypassAll = model::modulatorsBypassAll;
        h.modulatorsRemoveAll = model::modulatorsRemoveAll;
        h.modulatorsOpenWindow = model::modulatorsOpenWindow;
        h.insertKind = model::insertKind;
    }
    h.modulatorLearn = cb::modulationLearnAvailable() ? apiModulatorLearn : nullptr;
    h.paramTouch = model::paramTouch;
    bool conn = cb::modConnectionsAvailable();
    h.modulationList = conn ? apiModulationList : nullptr;
    h.modulatorOutputs = conn ? apiModulatorOutputs : nullptr;
    h.modulationConnect = conn ? apiModulationConnect : nullptr;
    h.modulationSet = conn ? apiModulationSet : nullptr;
    h.modulationRemove = conn ? apiModulationRemove : nullptr;
    h.modulationRetarget = conn ? apiModulationRetarget : nullptr;
    h.paramRootValue = conn ? apiParamRootValue : nullptr;
    h.trackModPanel = model::modulatorsAvailable() && topbar::trackModPanelAvailable() ? apiTrackModPanel : nullptr;
    h.floatWindowSetAlwaysOnTop = childview::floatSetAlwaysOnTop;
    // Generation 4, skin extension (skinext.h).
    if (skinext::available()) {
        h.skinTemplateExtend = skinext::extend;
        h.skinTemplateRemove = skinext::remove;
        if (sym::get("UIWizard::registerNamedView")) {
            h.skinViewRegister = skinext::viewRegister;
            h.skinViewUnregister = skinext::viewUnregister;
        }
    }
    h.valueSetText = sym::get("Binding::StringValue::setString") ? skinext::valueSetText : nullptr;
    h.colorSetPageRefresh = skinext::colorSetPageRefreshAvailable() ? skinext::colorSetPageRefresh : nullptr;
    // Generation 4, Edit History (undo.cpp): NULL when its symbols / vtables did not check out on this build.
    const bool undoOk = undo::available();
    h.undoPush = undoOk ? undo::push : nullptr;
    h.undoGroupBegin = undoOk ? undo::groupBegin : nullptr;
    h.undoGroupEnd = undoOk ? undo::groupEnd : nullptr;
    h.undoGroupAbort = undoOk ? undo::groupAbort : nullptr;
    h.undoInProgress = undoOk ? undo::inProgress : nullptr;
    h.canvasTextInput = textinput::api;                 // Cubays 1.0.0, at 1608 (textinput.h)
    // Core services (service.h): one slot for every category.
    h.service = service::query;
    memset(h.reserved4, 0, sizeof h.reserved4);         // generation 4's free slots read NULL (CU_HOST_HAS_FN)
    if (gen < CUBAYS_API_VERSION)                      // a function pointer past what the mod's generation shares must not be there
        memset(reinterpret_cast<char*>(&h) + h.structSize, 0, sizeof(CuHost) - h.structSize);
    return &t->h;
}

// The track modulator fields are generation 3 (inside reserved3's old range): a generation-3 mod on an older 0.x core
// finds them NULL, never misread.
static_assert(CU_HOST_FIELD_GEN(modulatorCount) == 3 && CU_HOST_FIELD_GEN(paramTouch) == 3 && CU_HOST_FIELD_GEN(paramRootValue) == 3, "modulator fields: generation 3");
static_assert(CU_HOST_FIELD_GEN(trackQcHeader) == 3, "trackQcHeader: generation 3");
static_assert(CU_HOST_FIELD_GEN(floatWindowSetAlwaysOnTop) == 3, "floatWindowSetAlwaysOnTop: generation 3");
static_assert(offsetof(CuHost, floatWindowSetAlwaysOnTop) + sizeof(((CuHost*)nullptr)->floatWindowSetAlwaysOnTop) == CU_HOST_GEN3_SIZE, "floatWindowSetAlwaysOnTop ends generation 3");
static_assert(offsetof(CuHost, reserved4) + sizeof(((CuHost*)nullptr)->reserved4) == sizeof(CuHost), "reserved4 ends the table");
static_assert(CU_HOST_FIELD_GEN(skinTemplateExtend) == 4 && CU_HOST_FIELD_GEN(undoInProgress) == 4, "skin extension / Edit History fields: generation 4");
static_assert(CU_HOST_FIELD_GEN(service) == 4, "service: generation 4 (a core before 1.0.0 leaves it zeroed in reserved4)");
static_assert(CU_HOST_COMMON_SIZE_GEN(3) == 1520 && CU_HOST_COMMON_SIZE_GEN(4) == sizeof(CuHost), "generation 3 / 4 shared sizes");

// Who calls with `self` (Edit History, undo.cpp): 1 a live table (its mod's id and DLL), 0 a retired one (an unloaded
// build's), -1 not a CuHost table of the loader's.
int hostTableOwner(const CuHost* self, std::string* id, HMODULE* module)
{
    kept::end();            // as in liveHostId
    Table* t = tableOf(self);
    if (!t) return -1;
    HMODULE m = t->module.load();
    if (!m) return 0;
    if (id) *id = t->id;
    if (module) *module = m;
    return 1;
}

// The mod's DLL is about to be freed: its tables stop accepting queued work.
void retireHostTable(const std::string& id)
{
    auto it = g_current.find(id);
    if (it == g_current.end()) return;
    it->second->module = nullptr;
    g_current.erase(it);
}

bool liveHostId(const CuHost* self, std::string& idOut)
{
    kept::end();            // every service function that changes the project comes by here first
    Table* t = liveTableOf(self);
    if (!t) return false;
    idOut = t->id;
    return true;
}

} // namespace cucu
