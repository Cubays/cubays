#include <windows.h>
#include <shlobj.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <cubays/cubays.h>
#include "childview.h"
#include "controller.h"
#include "cubase.h"
#include "embed.h"
#include "hooks.h"
#include "i18n.h"
#include "json.h"
#include "keycmd.h"
#include "keycmd_logic.h"
#include "log.h"
#include "manager.h"
#include "manager_zip.h"
#include "model.h"
#include "mods.h"
#include "modsettings.h"
#include "notice.h"
#include "product.h"
#include "replacefile.h"
#include "runtime.h"
#include "safestart.h"
#include "service.h"
#include "settings.h"
#include "skinext.h"
#include "qc.h"
#include "topbar.h"
#include "inspector.h"
#include "undo.h"
#include "update_logic.h"
#include "zone_logic.h"
#include "zonetab.h"

namespace cucu {

bool peExportU32(const std::wstring& path, const char* name, uint32_t& out);   // below: read from a DLL file, nothing mapped

const CuHost* makeHostTable(ModInfo& mod);          // api.cpp
void retireHostTable(const std::string& id);        // api.cpp

namespace {

std::vector<ModInfo> g_mods;
std::string g_hostVersion;
int g_watchTicker = 0;
int g_watchDiv = 0;
bool g_inWatch = false;
unsigned g_shadowSeq = 0;                   // unique shadow names for the whole session

struct Pending { ULONGLONG stamp; ULONGLONG since; };
std::map<std::string, Pending> g_pending;   // folder name -> last seen stamp + since when
std::map<std::string, ULONGLONG> g_rejected; // new folders that failed to load, at that stamp
std::map<std::string, uint32_t> g_zonePrefs; // persisted user zone choices from mods.json

// Each mod's manifest path (built-in entries left out), for readers off the UI thread (modManifest): g_mods is the UI
// thread's alone, a reload rewrites an entry and a new mod moves them all. Published again after every such change.
std::map<std::string, std::wstring> g_manifests;
LoaderMutex g_manifestsMx;

void publishManifests()
{
    std::map<std::string, std::wstring> m;
    for (const auto& x : g_mods)
        if (!x.builtin) m[x.id] = x.dir + L"\\mod.json";
    std::lock_guard<LoaderMutex> lock(g_manifestsMx);
    g_manifests.swap(m);
}

bool readFile(const std::wstring& p, std::string& out)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss; ss << f.rdbuf(); out = ss.str();
    return true;
}

uint32_t parseZoneName(const std::string& s) { return zone::parseZoneKey(s); }

const char* zoneName(uint32_t z) { return *zone::zoneKey(z) ? zone::zoneKey(z) : "lower"; }

std::string jsonEsc(const std::string& s)
{
    std::string o;
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
        else if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += (char)c;
    }
    return o;
}

struct CrashEntry { std::string date, reason; };

// Rework R10: in-memory crashed entries added during this session (safestart::start), kept even if mods.json
// could not be saved or was unreadable, so the crashed mod still stays off this session until switched on again.
std::map<std::string, CrashEntry> g_sessionCrashed;

struct UninstallChoice {                        // what an uninstall deletes with the files (both kept by default)
    bool settings = false;                      // settings\<id>.json
    bool keys = false;                          // its kept key command bindings (keycommands.json)
    bool gone = false;                          // its files are already gone: only the key deletion waits (keycommands.json was unreadable)
};

struct ModsPrefs {
    std::set<std::string> disabled;
    std::map<std::string, CrashEntry> crashed;
    std::map<std::string, uint32_t> zones;
    std::map<std::string, UninstallChoice> uninstall;   // id -> what goes with the folder (sweepUninstalls)
};

std::string localDate()
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    char buf[32];
    snprintf(buf, sizeof buf, "%04u-%02u-%02u %02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    return buf;
}

ModsPrefs loadPrefs(bool* unreadable = nullptr)
{
    ModsPrefs r;
    std::wstring path = dataDir() + L"\\mods.json";
    std::string txt;
    if (!readFile(path, txt)) {
        DWORD attrs = GetFileAttributesW(path.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES) {
            CU_LOGW("mods.json: exists but could not be read - keeping file untouched");
            if (unreadable) *unreadable = true;
        }
        for (auto& [id, c] : g_sessionCrashed) r.crashed[id] = c;
        return r;
    }
    json::Value v; std::string err;
    if (!json::parse(txt, v, err)) {
        CU_LOGW("mods.json: %s - moving corrupt file aside to mods.json.corrupt", err.c_str());
        MoveFileExW(path.c_str(), (path + L".corrupt").c_str(), MOVEFILE_REPLACE_EXISTING);
        for (auto& [id, c] : g_sessionCrashed) r.crashed[id] = c;
        return r;
    }
    for (auto& x : v["disabled"].a) r.disabled.insert(x.str());
    for (auto& x : v["crashed"].a)
        if (!x["id"].str().empty()) r.crashed[x["id"].str()] = { x["date"].str(), x["reason"].str() };
    for (auto& [id, c] : g_sessionCrashed)
        if (!r.crashed.count(id)) r.crashed[id] = c;
    if (v["zones"].kind == json::Value::Obj) {
        for (auto& [k, x] : v["zones"].o) {
            uint32_t z = parseZoneName(x.str());
            if (z) r.zones[k] = z;
        }
    }
    for (auto& x : v["uninstall"].a) {
        if (x.kind == json::Value::Str && !x.s.empty()) r.uninstall[x.s] = UninstallChoice{};
        else if (!x["id"].str().empty()) r.uninstall[x["id"].str()] = UninstallChoice{ x["deleteSettings"].boolean(false), x["deleteKeys"].boolean(false), x["filesGone"].boolean(false) };
    }
    return r;
}

void savePrefs(const ModsPrefs& p)
{
    std::wstring path = dataDir() + L"\\mods.json";
    std::wstring tmp = path + L".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) {
            CU_LOGW("mods.json: %s could not be opened for writing, the change is not saved", narrow(tmp).c_str());
            return;
        }
        f << "{\n  \"disabled\": [";
        size_t i = 0;
        for (auto& id : p.disabled) f << (i++ ? ", " : "") << "\"" << jsonEsc(id) << "\"";
        f << "]";
        if (!p.crashed.empty()) {
            f << ",\n  \"crashed\": [";
            size_t k = 0;
            for (auto& [id, c] : p.crashed)
                f << (k++ ? ",\n    " : "\n    ") << "{ \"id\": \"" << jsonEsc(id) << "\", \"date\": \"" << jsonEsc(c.date)
                  << "\", \"reason\": \"" << jsonEsc(c.reason) << "\" }";
            f << "\n  ]";
        }
        if (!p.zones.empty()) {
            f << ",\n  \"zones\": {\n";
            size_t j = 0;
            for (auto& [id, z] : p.zones) {
                f << "    \"" << jsonEsc(id) << "\": \"" << zoneName(z) << "\""
                  << (++j < p.zones.size() ? ",\n" : "\n");
            }
            f << "  }";
        }
        if (!p.uninstall.empty()) {
            f << ",\n  \"uninstall\": [";
            size_t k = 0;
            for (auto& [id, del] : p.uninstall)
                f << (k++ ? ",\n    " : "\n    ") << "{ \"id\": \"" << jsonEsc(id) << "\", \"deleteSettings\": "
                  << (del.settings ? "true" : "false") << ", \"deleteKeys\": " << (del.keys ? "true" : "false")
                  << (del.gone ? ", \"filesGone\": true" : "") << " }";
            f << "\n  ]";
        }
        f << "\n}\n";
        f.close();                      // flushes; a short or failed write never replaces mods.json
        if (!f) {
            CU_LOGW("mods.json: writing %s failed, the change is not saved (mods.json unchanged)", narrow(tmp).c_str());
            DeleteFileW(tmp.c_str());
            return;
        }
    }
    if (!replaceFile(tmp, path)) {
        CU_LOGW("mods.json: could not be replaced (error %lu), the change is not saved", GetLastError());
        DeleteFileW(tmp.c_str());
    }
}

void onOwnerZonesChanged(const std::string& owner, uint32_t supported)
{
    ModInfo* m = findMod(owner);
    if (!m || m->builtin) return;
    uint32_t prev = m->lastSupportedZones ? m->lastSupportedZones : (m->module ? 0 : m->manifestZones);
    if (supported != 0) m->lastSupportedZones = supported;
    else if (m->enabled && m->module) m->lastSupportedZones = 0;
    uint32_t now = m->module ? m->lastSupportedZones
                             : (m->lastSupportedZones ? m->lastSupportedZones : m->manifestZones);
    if (prev != now && (zone::zoneCount(prev) > 1 || zone::zoneCount(now) > 1))   // the Location choice changes
        postToUi([] { manager::refresh(); });
}

std::vector<unsigned> splitVersion(const std::string& s)
{
    std::vector<unsigned> v;
    size_t p = 0;
    while (p <= s.size()) {
        size_t e = s.find('.', p);
        if (e == std::string::npos) e = s.size();
        v.push_back((unsigned)strtoul(s.substr(p, e - p).c_str(), nullptr, 10));
        p = e + 1;
    }
    return v;
}

// Manifest "16.0.5" matches Cubase 16.0.5 (file version 16.0.5.<build>) only;
// a 4th component pins one exact build ("16.0.5.174").
bool versionMatches(const std::vector<std::string>& want, const std::string& have)
{
    if (want.empty()) return true;
    auto h = splitVersion(have);
    while (h.size() < 4) h.push_back(0);
    for (auto& w : want) {
        auto m = splitVersion(w);
        if (m.size() < 3) continue;
        if (m[0] != h[0] || m[1] != h[1] || m[2] != h[2]) continue;
        if (m.size() >= 4 && m[3] != h[3]) continue;
        return true;
    }
    return false;
}

ULONGLONG writeTime(const std::wstring& p)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a)) return 0;
    return ((ULONGLONG)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
}

ULONGLONG fileStampOf(const std::wstring& p)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a)) return 0x9E3779B97F4A7C15ull;   // "missing"
    ULONGLONG t = ((ULONGLONG)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
    return t + (((ULONGLONG)a.nFileSizeHigh << 32) | a.nFileSizeLow);
}

// Only the files the loader actually reads: mod.json, the DLL and the skin
// files it names. Build folders, logs or editor temp files next to them do not
// trigger reloads.
ULONGLONG folderStamp(const std::wstring& dir)
{
    ULONGLONG s = fileStampOf(dir + L"\\mod.json");
    std::string txt, err;
    json::Value v;
    if (!readFile(dir + L"\\mod.json", txt) || !json::parse(txt, v, err)) return s;
    auto add = [&](const std::string& rel) {
        if (rel.empty()) return;
        std::wstring p = dir + L"\\" + widen(rel);
        std::replace(p.begin(), p.end(), L'/', L'\\');
        s = s * 1099511628211ull ^ fileStampOf(p);
    };
    add(v["dll"].str());
    for (auto& e : v["skin"].a) add(e.str());
    return s;
}

void collectSkin(ModInfo& m, const json::Value& list)
{
    m.skin.clear();
    for (auto& e : list.a) {
        std::string rel = e.str();
        if (rel.empty()) continue;
        std::wstring p = m.dir + L"\\" + widen(rel);
        std::replace(p.begin(), p.end(), L'/', L'\\');
        SkinFile f;
        if (!readFile(p, f.bytes)) { CU_LOGW("[%s] missing skin file %s", m.id.c_str(), rel.c_str()); continue; }
        std::string base = rel;
        std::replace(base.begin(), base.end(), '\\', '/');
        if (base.rfind("skin/", 0) == 0) base = base.substr(5);
        f.virtualPath = "mods/" + m.id + "/" + base;
        m.skin.push_back(std::move(f));
    }
}

// Reads a mod folder's manifest into m (keeps runtime state such as module).
bool readManifest(const std::wstring& dir, const std::wstring& folder, ModInfo& m, const ModsPrefs& prefs)
{
    std::string txt, err;
    if (!readFile(dir + L"\\mod.json", txt)) return false;
    json::Value v;
    if (!json::parse(txt, v, err)) { CU_LOGE("%s\\mod.json: %s", narrow(folder).c_str(), err.c_str()); return false; }
    std::string id = v["id"].str(narrow(folder));
    if (id != narrow(folder)) {
        CU_LOGE("mod folder '%s' does not match id '%s' - skipped", narrow(folder).c_str(), id.c_str());
        return false;
    }
    if (manager::reservedModId(id)) {
        CU_LOGE("mod id '%s' is reserved by the loader - skipped", id.c_str());
        return false;
    }
    m.id = id;
    m.dir = dir;
    m.name.clear();
    m.nameZh.clear();
    json::textPair(v["name"], m.name, m.nameZh);
    m.name = modsettings::sanitizeText(m.name, 256);
    m.nameZh = modsettings::sanitizeText(m.nameZh, 256);
    if (m.name.empty()) m.name = !m.nameZh.empty() ? m.nameZh : m.id;
    m.version = v["version"].str("0.0.0");
    m.repo = update::manifestRepo(v);
    m.minCubays = update::manifestMinCubays(v);
    m.author = v["author"].str();
    m.description.clear();
    m.descriptionZh.clear();
    json::textPair(v["description"], m.description, m.descriptionZh);
    m.description = modsettings::sanitizeText(m.description, 2048);
    m.descriptionZh = modsettings::sanitizeText(m.descriptionZh, 2048);
    if (m.description.empty()) m.description = m.descriptionZh;
    m.cubaseVersions.clear();
    for (auto& c : v["cubase"].a) m.cubaseVersions.push_back(c.str());
    m.dllPath = v["dll"].str().empty() ? std::wstring() : dir + L"\\" + widen(v["dll"].str());
    // The host API its DLL was built for, read from the file now: a mod that will be refused for a newer API must register no key
    // command at Cubase start either (keycmd::start runs before loadMod).
    m.fileApi = 0;
    if (!m.dllPath.empty() && !peExportU32(m.dllPath, CU_MOD_API_NAME, m.fileApi)) m.fileApi = 0;
    m.apiTooNew = m.fileApi > (uint32_t)CUBAYS_API_VERSION;
    m.hotReload = v["hotReload"].boolean(true);
    m.keepHooksOnExit = v["keepHooksOnExit"].boolean(false);
    m.manifestZones = 0;
    for (auto& z : v["zones"].a) m.manifestZones |= parseZoneName(z.str());
    m.defaultZone = parseZoneName(v["defaultZone"].str());
    auto crash = prefs.crashed.find(m.id);
    m.crashed = crash == prefs.crashed.end() ? std::string() : crash->second.date.empty() ? "?" : crash->second.date;
    { auto u = prefs.uninstall.find(m.id); m.uninstallPending = u != prefs.uninstall.end() && !u->second.gone; }
    m.enabled = !prefs.disabled.count(m.id) && m.crashed.empty() && !m.uninstallPending;
    m.compatible = versionMatches(m.cubaseVersions, g_hostVersion);
    collectSkin(m, v["skin"]);
    m.commands.clear();
    for (auto& c : v["commands"].a) {
        CommandDecl d;
        d.id = c["id"].str();
        json::textPair(c["label"], d.labelEn, d.labelZh);
        if (!keycmd::validId(d.id)) { CU_LOGE("[%s] command id '%s' is not [A-Za-z0-9._-] - skipped", m.id.c_str(), d.id.c_str()); continue; }
        if (std::any_of(m.commands.begin(), m.commands.end(), [&](auto& x) { return x.id == d.id; })) {
            CU_LOGE("[%s] command id '%s' declared twice - second skipped", m.id.c_str(), d.id.c_str());
            continue;
        }
        if (d.labelEn.empty() && d.labelZh.empty()) d.labelEn = d.id;
        m.commands.push_back(std::move(d));
    }
    m.stamp = folderStamp(dir);
    return true;
}

// The settings UI module: no manifest, always on, never listed.
bool builtinUi(ModInfo& m)
{
    m.id = product::kUiModuleId;
    m.name = "Settings UI";
    m.dir = dataDir() + product::kUiModuleDir;
    m.dllPath = m.dir + L"\\" + product::kUiModuleDll;
    m.builtin = true;
    m.stamp = fileStampOf(m.dllPath);
    return GetFileAttributesW(m.dllPath.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring shadowDir()
{
    PWSTR p = nullptr;
    std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p))) { r = std::wstring(p) + L"\\Cubays"; CoTaskMemFree(p); }
    CreateDirectoryW(r.c_str(), nullptr);
    r += L"\\shadow";
    CreateDirectoryW(r.c_str(), nullptr);
    return r;
}

int guardedMain(const ModInfo& m, CuModMainFn fn, const CuHost* host)
{
    int rc = -2;                       // stays -2 when it faulted (callMod logged it and marked the mod)
    callMod(m.id, CU_MOD_MAIN_NAME, [&] { rc = fn(host); });
    return rc;
}

void guardedExit(const ModInfo& m, CuModExitFn fn)
{
    callMod(m.id, CU_MOD_EXIT_NAME, [&] { fn(); });   // skipped for a faulted mod
}

// Every loader callback and table of the mod is disconnected, no events or UI work reach it; its DLL stays mapped.
void disconnect(ModInfo& m)
{
    model::unsubscribeOwner(m.id);
    keycmd::ownerUnloading(m.id);   // its key commands stay in Cubase (swallowed) but never call it again
    modsettings::unsubscribeOwner(m.id);
    service::modBeginUnload(m.id);  // stop new service subscriptions and drop active ones before teardown
    if (m.faulted) childview::quarantineOwner(m.id);   // again: the fault may have been marked off the UI thread
    childview::beginOwnerUnload(m.id);
    undo::Unloading undoUnloading(m.id);   // its undo* calls answer CU_UNDO_REENTRANT while it is taken apart
    topbar::cleanupOwner(m.id);
    qc::cleanupOwner(m.id);         // its Quick Controls learn ends, every listener off
    embed::cleanupOwner(m.id);
    // Its child views and floating windows go. A faulted mod: callMod skips every descriptor callback, and before each
    // window operation the windows whose procedure lies in its image are disarmed (childview.cpp guardOwner), so none
    // of its code runs. A hooked mod whose CubaysModMain failed is not faulted: parking calls its visibility / host
    // callbacks as usual, its windows keep their procedures (only focus and onDestroyed are held back while unloading).
    childview::cleanupOwner(m.id);
    settings::dropPageProvider(m.id);
    skinext::ownerUnloading(m.id);
    model::endEditsOf(m.id);
    zone::detachOwner(m.id);        // views stay in Cubase, now showing a placeholder; controllers killed
    inspector::detachOwner(m.id);
    childview::cleanupOwner(m.id);
    childview::endOwnerUnload(m.id);
    undo::detachOwner(m);           // its Edit History groups committed, its entries tombstones (freeFn only if not faulted)
    service::modDisconnect(m.id, m.faulted);   // every started core service drops what the mod registered
    retireHostTable(m.id);
    purgeQueued(m.module);
}

void mergeSkin(ModInfo& m)
{
    for (auto& f : m.skin) {
        if (f.virtualPath.size() < 4 || f.virtualPath.compare(f.virtualPath.size() - 4, 4, ".xml") != 0) continue;
        bool missing = false;
        for (auto& t : cb::templateNames(f.bytes.c_str())) missing |= !cb::skinHasTemplate(t.c_str());
        if (!missing) continue;     // already merged (templates are never replaced, only added)
        if (cb::skinAddXml(f.bytes.c_str())) CU_LOGI("[%s] skin %s merged", m.id.c_str(), f.virtualPath.c_str());
        else { m.error = "skin XML did not parse: " + f.virtualPath; CU_LOGE("[%s] %s", m.id.c_str(), m.error.c_str()); }
    }
}

// Unload of a faulted mod: no FreeLibrary (a thread, a window procedure or a Cubase object may still point into it).
// The image stays mapped until Cubase exits; the next load maps a fresh shadow copy, the stale one is deleted at the
// next start.
void leaveMapped(ModInfo& m)
{
    m.module = nullptr;
    m.shadowPath.clear();
    CU_LOGI("[%s] unloaded (faulted build left mapped)", m.id.c_str());
}

// A mod that cannot reload changed (or went) on disk: it keeps running the old files until Cubase restarts.
void markRestart(ModInfo& m, notice::Change how)
{
    m.restartNeeded = true;
    CU_LOGI("watcher: %s %s on disk, applies after a Cubase restart", m.id.c_str(),
            how == notice::Change::Removed ? "removed" : "changed");
    notice::report("mod:" + m.id, m.nameFor(i18n::uiLanguage()), how);
}

std::wstring settingsFile(const std::string& id) { return dataDir() + L"\\settings\\" + widen(id) + L".json"; }

void deleteSettingsFile(const std::string& id)
{
    std::wstring p = settingsFile(id);
    if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    if (DeleteFileW(p.c_str())) CU_LOGI("uninstall %s: settings file deleted", id.c_str());
    else CU_LOGW("uninstall %s: settings file could not be deleted (%lu)", id.c_str(), GetLastError());
}

// Off every mods.json list (the mod is gone).
void forgetPrefs(ModsPrefs& p, const std::string& id)
{
    p.disabled.erase(id);
    p.crashed.erase(id);
    p.zones.erase(id);
    p.uninstall.erase(id);
}

} // namespace

std::vector<ModInfo>& mods() { return g_mods; }

ModInfo* findMod(const std::string& id)
{
    for (auto& m : g_mods) if (m.id == id) return &m;
    return nullptr;
}

bool modManifest(const std::string& id, std::wstring& path)
{
    std::lock_guard<LoaderMutex> lock(g_manifestsMx);
    auto it = g_manifests.find(id);
    if (it == g_manifests.end()) return false;
    path = it->second;
    return true;
}

std::vector<ModInfo>& discoverMods(const std::string& hostVersion)
{
    g_hostVersion = hostVersion;
    g_mods.clear();
    ModsPrefs prefs = loadPrefs();
    g_zonePrefs = prefs.zones;
    zone::setModHooks(&modPreferredZone, &onOwnerZonesChanged);
    std::wstring root = modsDir();
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((root + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) { publishManifests(); return g_mods; }
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
        ModInfo m;
        if (!readManifest(root + L"\\" + fd.cFileName, fd.cFileName, m, prefs)) continue;
        CU_LOGI("mod %s %s (%s)%s%s", m.id.c_str(), m.version.c_str(), m.name.c_str(),
                !m.crashed.empty() ? " [off after a crash]" : m.enabled ? "" : " [disabled]",
                m.compatible ? "" : " [incompatible host version]");
        g_mods.push_back(std::move(m));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(g_mods.begin(), g_mods.end(), [](auto& a, auto& b) { return a.id < b.id; });
    ModInfo ui;
    if (builtinUi(ui)) g_mods.push_back(std::move(ui));        // last: loads after the mods it lists
    else CU_LOGW("settings UI module missing (%s) - the Mods page uses the fallback", narrow(ui.dllPath).c_str());
    publishManifests();
    return g_mods;
}

void cleanShadowCopies()
{
    std::wstring d = shadowDir();
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((d + L"\\*.dll").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do { DeleteFileW((d + L"\\" + fd.cFileName).c_str()); } while (FindNextFileW(h, &fd));   // in-use ones just stay
    FindClose(h);
}

// The value of a mod's data export `name` (a uint32), read from the DLL file without running or mapping it. False when the file has
// no such export or is not a PE image this reads.
bool peExportU32(const std::wstring& path, const char* name, uint32_t& out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    auto read = [&](uint64_t off, void* dst, size_t n) { f.clear(); f.seekg((std::streamoff)off); f.read((char*)dst, (std::streamsize)n); return (size_t)f.gcount() == n; };
    IMAGE_DOS_HEADER dos{};
    if (!read(0, &dos, sizeof dos) || dos.e_magic != IMAGE_DOS_SIGNATURE) return false;
    IMAGE_NT_HEADERS64 nt{};
    if (!read(dos.e_lfanew, &nt, sizeof nt) || nt.Signature != IMAGE_NT_SIGNATURE || nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return false;
    std::vector<IMAGE_SECTION_HEADER> secs(nt.FileHeader.NumberOfSections);
    if (secs.empty() || secs.size() > 96 ||
        !read((uint64_t)dos.e_lfanew + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) + nt.FileHeader.SizeOfOptionalHeader, secs.data(), secs.size() * sizeof secs[0]))
        return false;
    auto toOff = [&](uint32_t rva, uint64_t& off) {
        for (auto& sh : secs)
            if (rva >= sh.VirtualAddress && rva < sh.VirtualAddress + std::max(sh.Misc.VirtualSize, sh.SizeOfRawData)) { off = (uint64_t)sh.PointerToRawData + (rva - sh.VirtualAddress); return true; }
        return false;
    };
    const IMAGE_DATA_DIRECTORY ed = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    uint64_t eo = 0;
    IMAGE_EXPORT_DIRECTORY ex{};
    if (!ed.VirtualAddress || !toOff(ed.VirtualAddress, eo) || !read(eo, &ex, sizeof ex) || ex.NumberOfNames > 65536) return false;
    uint64_t no = 0, oo = 0, fo = 0;
    if (!toOff(ex.AddressOfNames, no) || !toOff(ex.AddressOfNameOrdinals, oo) || !toOff(ex.AddressOfFunctions, fo)) return false;
    const size_t want = strlen(name);
    for (uint32_t i = 0; i < ex.NumberOfNames; ++i) {
        uint32_t nameRva = 0;
        uint64_t so = 0;
        char buf[64] = {};
        if (!read(no + 4ull * i, &nameRva, 4) || !toOff(nameRva, so) || !read(so, buf, std::min(sizeof buf - 1, want + 1))) continue;
        if (strcmp(buf, name) != 0) continue;
        uint16_t ord = 0;
        uint32_t fnRva = 0;
        uint64_t vo = 0;
        return read(oo + 2ull * i, &ord, 2) && read(fo + 4ull * ord, &fnRva, 4) && toOff(fnRva, vo) && read(vo, &out, 4);
    }
    return false;
}

bool loadMod(ModInfo& m)
{
    if (m.faulted && m.module) return false;   // stopped after a fault: only a reload (or a restart) runs it again
    m.error.clear();
    // A mod built for a newer host API is refused below once its DLL is loaded, but its key commands are registered before that:
    // the manifest read took the export from the file (ModInfo::apiTooNew, also what keycmd::start asks), so it registers none.
    if (!m.builtin && m.enabled && m.compatible && !m.module && m.apiTooNew) {
        m.error = "built for host API " + std::to_string(m.fileApi) + ", this Cubays has " + std::to_string(CUBAYS_API_VERSION);
        CU_LOGE("[%s] refused: %s", m.id.c_str(), m.error.c_str());
        return false;
    }
    keycmd::declare(m);                // a mod that is on and made for this build gets its commands now (no-op when known or off / refused)
    if (!m.enabled || !m.compatible) return false;
    if (!m.builtin && safestart::safeMode() != safestart::Safe::No) return false;   // safe mode: no mod this session
    mergeSkin(m);
    if (m.dllPath.empty() || m.module) return true;

    // Shadow copy: Cubase never locks the file in the mod folder, so it can be
    // rebuilt or replaced at any time and the watcher reloads it.
    ++m.generation;
    std::wstring shadow = shadowDir() + L"\\" + widen(m.id) + L"." + std::to_wstring(GetCurrentProcessId()) +
                          L"." + std::to_wstring(++g_shadowSeq) + L".dll";
    if (!CopyFileW(m.dllPath.c_str(), shadow.c_str(), FALSE)) {
        m.error = "cannot copy DLL (" + std::to_string(GetLastError()) + ")";
        CU_LOGE("[%s] %s", m.id.c_str(), m.error.c_str());
        return false;
    }
    // Dependencies resolve from the mod folder, not the shadow folder.
    DLL_DIRECTORY_COOKIE cookie = AddDllDirectory(m.dir.c_str());
    m.module = LoadLibraryExW(shadow.c_str(), nullptr,
                              LOAD_LIBRARY_SEARCH_USER_DIRS | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (cookie) RemoveDllDirectory(cookie);
    if (!m.module) {
        m.error = "LoadLibrary failed " + std::to_string(GetLastError());
        CU_LOGE("[%s] %s", m.id.c_str(), m.error.c_str());
        DeleteFileW(shadow.c_str());
        return false;
    }
    m.shadowPath = shadow;
    m.faulted = false;                 // a fresh copy
    m.faultStop = FaultStop::None;
    auto main = (CuModMainFn)GetProcAddress(m.module, CU_MOD_MAIN_NAME);
    if (!main) {
        m.error = "no " CU_MOD_MAIN_NAME " export";
        CU_LOGE("[%s] %s", m.id.c_str(), m.error.c_str());
        unloadMod(m);
        m.error = "no " CU_MOD_MAIN_NAME " export";
        return false;
    }
    // The CuHost layout the mod was built against (cubays.h, CubaysModApi). Newer than this core: its slots are not ours,
    // refused. None: built before the merged layout (a-combo, zones-core, older): it gets the host table up to
    // CU_HOST_COMMON_SIZE only, so it cannot call a function that sits elsewhere in its layout; it falls back or declines.
    m.hostApi = 0;
    if (auto* api = (const uint32_t*)GetProcAddress(m.module, CU_MOD_API_NAME)) m.hostApi = *api;
    if (m.hostApi > CUBAYS_API_VERSION) {
        m.error = "built for host API " + std::to_string(m.hostApi) + ", this Cubays has " + std::to_string(CUBAYS_API_VERSION);
        CU_LOGE("[%s] refused: %s", m.id.c_str(), m.error.c_str());
        FreeLibrary(m.module);          // CubaysModMain never ran: no CubaysModExit either
        m.module = nullptr;
        if (!m.shadowPath.empty()) { DeleteFileW(m.shadowPath.c_str()); m.shadowPath.clear(); }
        return false;
    }
    if (m.hostApi == 0)
        CU_LOGW("[%s] built before the merged CuHost layout (no %s export): it gets the host table up to byte %d only; "
                "rebuild it against this SDK", m.id.c_str(), CU_MOD_API_NAME, CU_HOST_COMMON_SIZE);
    else if (m.hostApi < CUBAYS_API_VERSION)
        CU_LOGW("[%s] built for host API %u, this Cubays has %d: it gets the host table up to byte %d only; rebuild it against "
                "this SDK", m.id.c_str(), (unsigned)m.hostApi, CUBAYS_API_VERSION, (int)CU_HOST_COMMON_SIZE_GEN(m.hostApi));
    uint32_t prevSup = m.lastSupportedZones ? m.lastSupportedZones : m.manifestZones;
    m.lastSupportedZones = 0;
    zone::beginOwnerLoad(m.id);
    inspector::beginOwnerLoad(m.id);
    keycmd::ownerLoading(m.id);        // commandSetHandler accepted again
    std::string hookError;
    hooks::beginModStart(m.id);
    int rc = guardedMain(m, main, makeHostTable(m));
    bool hooked = hooks::endModStart(rc == 0, hookError);   // its hooks still waiting become active, or go when it failed
    bool ok = rc == 0 && hooked;
    zone::endOwnerLoad(m.id, ok);
    inspector::endOwnerLoad(m.id, ok);
    if (!ok) {
        std::string e = rc != 0 ? "entry returned " + std::to_string(rc) : "start failed";
        if (!hookError.empty()) e += ": " + hookError;
        CU_LOGE("[%s] %s", m.id.c_str(), e.c_str());
        if (m.usesPatches) {
            if (hooks::revertPatchesOf(m.id)) {
                m.usesPatches = false;
            } else {
                CU_LOGE("[%s] active code patches could not be reverted - keeping DLL mapped until restart", m.id.c_str());
            }
        }
        if (m.usesHooks) {
            hooks::clearKeepOnExit(m.id);
        }
        if (!m.usesHooks && !m.usesPatches) {
            unloadMod(m);
        } else {
            // Keep DLL mapped (active hooks or un-reverted patches), but disconnect
            // every loader callback/table so no events or UI work reach this mod.
            disconnect(m);
        }
        if (!m.faulted) m.error = e;   // a fault keeps its own reason
        return false;
    }
    uint32_t nowSup = modSupportedZones(m.id);
    if (prevSup != nowSup && (zone::zoneCount(prevSup) > 1 || zone::zoneCount(nowSup) > 1))
        postToUi([] { manager::refresh(); });
    CU_LOGI("[%s] started (generation %d)", m.id.c_str(), m.generation);
    return true;
}

bool unloadMod(ModInfo& m, std::string* why)
{
    if (!m.module) return true;
    if (m.usesHooks) {
        if (why) *why = "mod installed hooks into Cubase; restart Cubase to reload it";
        return false;
    }
    if (m.usesPatches) {
        if (why) *why = "mod patched Cubase code; restart Cubase to reload it";
        return false;
    }
    if (inModCall()) {                  // never free code that may be on the stack
        if (why) *why = "busy (a mod callback is running); try again";
        return false;
    }
    if (m.faulted) {                    // stopped after a fault: no exit call, it is never called again
        disconnect(m);
        leaveMapped(m);
        return true;
    }
    model::unsubscribeOwner(m.id);      // no events into a module that is shutting down
    childview::beginOwnerUnload(m.id);  // suppress WM_SETFOCUS re-push while CubaysModExit destroys children
    undo::Unloading undoUnloading(m.id);   // its undo* calls answer CU_UNDO_REENTRANT until unloadMod returns
    keycmd::ownerUnloading(m.id);       // its key commands stay in Cubase (swallowed) but never call it again
    modsettings::unsubscribeOwner(m.id);
    service::modBeginUnload(m.id);      // refuse re-subscribe and drop active service callbacks during CubaysModExit
    if (auto ex = (CuModExitFn)GetProcAddress(m.module, CU_MOD_EXIT_NAME)) guardedExit(m, ex);
    bool patchesClean = hooks::revertPatchesOf(m.id);  // undo any patches added during exit
    model::unsubscribeOwner(m.id);      // drop any top-bar opt-in / subscriptions touched during CubaysModExit
    modsettings::unsubscribeOwner(m.id);
    topbar::cleanupOwner(m.id);         // close any open top-bar popups opened by this mod
    qc::cleanupOwner(m.id);             // end its Quick Controls learn, every listener off
    embed::cleanupOwner(m.id);          // detach any remaining embedded GUIs and restore Lower Zone height
    childview::cleanupOwner(m.id);      // destroy any remaining child views and floating windows owned by this mod
    settings::dropPageProvider(m.id);   // the Settings page no longer asks it for views
    skinext::ownerUnloading(m.id);      // drop its template extensions and named views before FreeLibrary
    model::endEditsOf(m.id);            // no half-open automation gesture left behind
    zone::detachOwner(m.id);            // views stay in Cubase, now showing a placeholder
    inspector::detachOwner(m.id);       // Inspector sections too
    childview::cleanupOwner(m.id);      // sweep any child view / float window created during CuCanvasClass::destroyed
    childview::disarmOwnerImage(m.id, m.module);   // a frame left waiting for a dialog (W2b) keeps no window running its code
    childview::endOwnerUnload(m.id);
    undo::detachOwner(m);               // its Edit History groups committed, then freeFn for each live entry before FreeLibrary
    service::modDisconnect(m.id, m.faulted);   // every started core service drops what the mod registered, before FreeLibrary
    retireHostTable(m.id);              // its threads can no longer queue work
    purgeQueued(m.module);              // drop work it already queued
    if (!patchesClean) {
        m.usesPatches = true;
        if (why) *why = "mod left active code patches that could not be reverted; restart Cubase";
        CU_LOGE("[%s] aborting FreeLibrary: active code patches could not be reverted", m.id.c_str());
        return false;
    }
    if (m.faulted) { leaveMapped(m); return true; }   // its exit faulted
    FreeLibrary(m.module);
    m.module = nullptr;
    if (!m.shadowPath.empty()) { DeleteFileW(m.shadowPath.c_str()); m.shadowPath.clear(); }
    CU_LOGI("[%s] unloaded", m.id.c_str());
    return true;
}

bool reloadMod(const std::string& id, std::string* why)
{
    ModInfo* m = findMod(id);
    if (!m) { if (why) *why = "unknown mod"; return false; }
    if (!m->builtin && safestart::safeMode() != safestart::Safe::No) {
        if (why) *why = "Cubays is in safe mode: restart Cubase normally to run mods";
        return false;
    }
    if (m->module && !m->hotReload) { if (why) *why = "mod opted out of hot reload"; return false; }
    if (!unloadMod(*m, why)) return false;
    // re-read manifest (version, dll name, skin) before loading again
    ModInfo fresh;
    std::wstring folder = m->dir.substr(m->dir.find_last_of(L'\\') + 1);
    if (m->builtin) {
        if (builtinUi(fresh)) { fresh.generation = m->generation; *m = std::move(fresh); }
    } else {
        bool unreadable = false;
        ModsPrefs prefs = loadPrefs(&unreadable);
        if (!unreadable) g_zonePrefs = prefs.zones;
        if (readManifest(m->dir, folder, fresh, prefs)) {
            fresh.generation = m->generation;
            fresh.lastSupportedZones = m->lastSupportedZones;
            *m = std::move(fresh);
        }
    }
    publishManifests();
    bool ok = loadMod(*m);
    if (!ok && why) *why = m->error;
    return ok;
}

bool modUninstallPending(const std::string& id)
{
    bool unreadable = false;
    ModsPrefs prefs = loadPrefs(&unreadable);
    if (!unreadable) { auto u = prefs.uninstall.find(id); return u != prefs.uninstall.end() && !u->second.gone; }
    ModInfo* m = findMod(id);
    return m && m->uninstallPending;
}

bool modUserDisabled(const std::string& id)
{
    bool unreadable = false;
    ModsPrefs prefs = loadPrefs(&unreadable);
    if (!unreadable) return prefs.disabled.count(id) != 0;
    ModInfo* m = findMod(id);                       // mods.json cannot be read: what is running is all there is to go on
    return m && !m->enabled && m->crashed.empty();
}

void setModEnabled(const std::string& id, bool on)
{
    if (on) g_sessionCrashed.erase(id);
    bool unreadable = false;
    ModsPrefs prefs = loadPrefs(&unreadable);
    // Switching an uninstalled mod on again keeps it: it is taken off "uninstall" too.
    if (on) { prefs.disabled.erase(id); prefs.crashed.erase(id); prefs.uninstall.erase(id); } else prefs.disabled.insert(id);
    if (!unreadable) {
        savePrefs(prefs);
        g_zonePrefs = prefs.zones;
    }
    ModInfo* m = findMod(id);
    if (!m) return;
    if (!on) keycmd::modSwitchedOff(*m);   // its kept key bindings stay as they are now until it is switched on again
    m->enabled = on;
    if (on) m->crashed.clear();
    if (on) {
        if (m->uninstallPending) CU_LOGI("uninstall %s: cancelled (switched on again)", id.c_str());
        m->uninstallPending = false;
        notice::withdraw("uninstall:" + id);
        notice::withdraw("off:" + id);
        loadMod(*m);
    } else {
        std::string why;
        if (unloadMod(*m, &why)) { zone::removeOwner(m->id); inspector::removeOwner(m->id); }   // disabled: the tab leaves its zone too
        else {
            m->error = why;
            // Hooks or patches stay in Cubase: it runs until the next start, and the notice says so.
            if (m->module && (m->usesHooks || m->usesPatches))
                notice::report("off:" + id, m->nameFor(i18n::uiLanguage()), notice::Change::TurnsOff);
        }
    }
}

bool settingsFileExists(const std::string& id)
{
    return GetFileAttributesW(settingsFile(id).c_str()) != INVALID_FILE_ATTRIBUTES;
}

Uninstall uninstallMod(const std::string& id, bool deleteSettings, bool deleteKeys, const std::function<bool()>& beforeUnload)
{
    ModInfo* m = findMod(id);
    if (!m || m->builtin) return Uninstall::Unknown;
    manager::BusyScope busy;
    if (!busy.held() || inModCall()) {
        CU_LOGI("uninstall %s: not now (%s)", id.c_str(), busy.held() ? "a mod callback is running" : "an install or uninstall is running");
        return Uninstall::Busy;
    }
    // From here nothing can refuse the uninstall (the unload below fails only inside a mod callback, excluded above), so what the
    // caller wants done first (clearing project data) never ends in a refusal.
    if (beforeUnload && !beforeUnload()) {
        CU_LOGI("uninstall %s: stopped before the unload - nothing changed", id.c_str());
        return Uninstall::Stopped;
    }
    m = findMod(id);                    // beforeUnload ran mod events: look the entry up again
    if (!m) return Uninstall::Unknown;
    const std::string name = m->nameFor(i18n::uiLanguage());
    bool keepsRunning = m->module && (m->usesHooks || m->usesPatches);
    Uninstall result = Uninstall::Pending;
    if (!keepsRunning) {
        std::string why;
        if (!unloadMod(*m, &why)) {
            keepsRunning = m->module && (m->usesHooks || m->usesPatches);   // patches its exit left behind
            if (!keepsRunning) {
                CU_LOGW("uninstall %s: not unloaded (%s) - nothing changed", id.c_str(), why.c_str());
                return Uninstall::Busy;
            }
            m->error = why;
        } else {
            zone::removeOwner(id);
            inspector::removeOwner(id);
        }
    }
    bool unreadable = false;
    ModsPrefs prefs = loadPrefs(&unreadable);
    if (!keepsRunning) {
        manager::RemoveOutcome r = manager::removeModFolder(modsDir(), id);
        if (r.result == manager::RemoveResult::Removed) {
            if (r.leftover) CU_LOGW("uninstall %s: %s", id.c_str(), r.error.c_str());
            CU_LOGI("uninstall %s: removed%s%s", id.c_str(), r.stagedDropped ? " (with its staged update)" : "",
                    deleteSettings ? ", settings deleted" : ", settings kept");
            if (deleteSettings) deleteSettingsFile(id);
            bool keysApplied = true;
            if (deleteKeys) keysApplied = keycmd::forgetMod(*m);   // its files are gone: the kept bindings go with them
            else keycmd::modSwitchedOff(*m);            // kept: a reinstall finds them (marked held: put back whatever Cubase's file says)
            g_sessionCrashed.erase(id);
            forgetPrefs(prefs, id);
            // keycommands.json cannot be read: the choice waits for a start that can (kept in mods.json like a pending uninstall)
            if (keycmd::keyDeletionWaits(deleteKeys, keysApplied)) prefs.uninstall[id] = UninstallChoice{ false, true, true };
            if (!unreadable) { savePrefs(prefs); g_zonePrefs = prefs.zones; }
            else g_zonePrefs.erase(id);
            g_mods.erase(std::remove_if(g_mods.begin(), g_mods.end(), [&](const ModInfo& x) { return x.id == id; }), g_mods.end());
            g_pending.erase(id);
            g_rejected.erase(id);
            publishManifests();
            notice::withdraw("off:" + id);
            notice::withdraw("mod:" + id);
            postToUi([] { manager::refresh(); });
            return Uninstall::Removed;
        }
        CU_LOGW("uninstall %s: %s - it is off now, its folder goes at the next start", id.c_str(), r.error.c_str());
        result = Uninstall::InUse;                      // settings and key commands go with the folder (sweepUninstalls)
    } else {
        CU_LOGI("uninstall %s: it has hooks or patches in Cubase - it runs until the next start, its folder goes then", id.c_str());
        if (!manager::dropStagedUpdate(modsDir(), id)) CU_LOGW("uninstall %s: its staged update could not be deleted", id.c_str());
    }
    prefs.disabled.insert(id);
    prefs.uninstall[id] = UninstallChoice{ deleteSettings, deleteKeys };
    if (!unreadable) savePrefs(prefs);
    else CU_LOGW("uninstall %s: mods.json could not be read - the uninstall is not saved for the next start", id.c_str());
    keycmd::modSwitchedOff(*m);                         // its kept key bindings stay as they are until its files really go
    m->enabled = false;
    m->uninstallPending = true;
    notice::withdraw("off:" + id);
    notice::report("uninstall:" + id, name, notice::Change::Uninstalled);
    postToUi([] { manager::refresh(); });
    return result;
}

void sweepUninstalls()
{
    bool unreadable = false;
    ModsPrefs prefs = loadPrefs(&unreadable);
    if (unreadable || prefs.uninstall.empty()) return;
    bool changed = false;
    for (auto it = prefs.uninstall.begin(); it != prefs.uninstall.end();) {
        std::string id = it->first;
        const UninstallChoice del = it->second;
        if (del.gone) {                                 // the files went in an earlier session; only the key deletion was waiting
            if (keycmd::keyDeletionWaits(del.keys, keycmd::forgetMod(id, {}))) { ++it; continue; }
            CU_LOGI("uninstall %s: key commands deleted (the request of an earlier session)", id.c_str());
            it = prefs.uninstall.erase(it);
            changed = true;
            continue;
        }
        manager::RemoveOutcome r = manager::removeModFolder(modsDir(), id);
        if (r.result != manager::RemoveResult::Removed) {
            CU_LOGE("uninstall %s: %s - kept on the list for the next start", id.c_str(), r.error.c_str());
            ++it;
            continue;
        }
        if (r.leftover) CU_LOGW("uninstall %s: %s", id.c_str(), r.error.c_str());
        CU_LOGI("uninstall %s: folder removed at start%s%s", id.c_str(), del.settings ? ", settings deleted" : "", del.keys ? ", key commands deleted" : "");
        if (del.settings) deleteSettingsFile(id);
        const bool keysApplied = !del.keys || keycmd::forgetMod(id, {});   // the same moment as the settings: the files are gone
        ++it;
        forgetPrefs(prefs, id);
        if (keycmd::keyDeletionWaits(del.keys, keysApplied)) prefs.uninstall[id] = UninstallChoice{ false, true, true };
        changed = true;
    }
    if (changed) savePrefs(prefs);
}

void addCrashed(const std::string& id, const std::string& reason)
{
    CrashEntry entry{ localDate(), reason };
    g_sessionCrashed[id] = entry;       // kept in memory even if mods.json is unreadable or fails to save (R10)
    bool unreadable = false;
    ModsPrefs prefs = loadPrefs(&unreadable);
    if (unreadable) return;             // do not overwrite an unreadable mods.json and wipe disabled/zones
    prefs.crashed[id] = entry;
    savePrefs(prefs);
}

uint32_t modSupportedZones(const std::string& id)
{
    uint32_t rt = zone::ownerSupportedZones(id);
    if (rt != 0) return rt;
    ModInfo* m = findMod(id);
    if (!m) return 0;
    if (m->module) return 0;
    return (m->manifestZones ? m->manifestZones : m->lastSupportedZones) & zone::availableZones();
}

uint32_t modPreferredZone(const std::string& id)
{
    if (auto it = g_zonePrefs.find(id); it != g_zonePrefs.end()) return it->second;
    if (ModInfo* m = findMod(id); m && m->defaultZone) return m->defaultZone;
    return 0;
}

uint32_t modActiveZone(const std::string& id)
{
    uint32_t a = zone::ownerActiveZone(id);
    if (a != 0) return a;
    uint32_t sup = modSupportedZones(id);
    return sup ? zone::pickZone(sup, modPreferredZone(id), 0) : 0;
}

void setModPreferredZone(const std::string& id, uint32_t targetZone)
{
    if (!zone::singleZone(targetZone)) return;
    bool unreadable = false;
    ModsPrefs prefs = loadPrefs(&unreadable);
    if (!unreadable) {
        prefs.zones[id] = targetZone;
        savePrefs(prefs);
        g_zonePrefs = prefs.zones;
    } else {
        g_zonePrefs[id] = targetZone;
    }
    if (diagEnabled()) CU_LOGI("[%s] zone location -> %s", id.c_str(), zoneName(targetZone));
    zone::setOwnerZone(id, targetZone);
}

int modFaulted(const std::string& id)
{
    ModInfo* m = findMod(id);
    if (!m || !m->faulted) return 0;
    return static_cast<int>(m->faultStop != FaultStop::None ? m->faultStop : FaultStop::ModFault);
}

HMODULE faultedImage(const std::string& id)
{
    ModInfo* m = findMod(id);
    return m && m->module && (m->faulted || modStopped(m->module)) ? m->module : nullptr;
}

void markFaulted(ModInfo& m, const std::string& reason, FaultStop kind)
{
    if (m.faulted) return;
    m.faulted = true;
    m.faultStop = kind != FaultStop::None ? kind : FaultStop::ModFault;
    m.error = reason;
    // Cubase put into its unstable mode (a hooked mod, a fault in Cubase code): the same advice as runtime.cpp's line.
    if (m.faultStop == FaultStop::ModFault)
        CU_LOGE("[%s] %s - the mod is stopped, Cubase keeps running (%s)", m.id.c_str(), reason.c_str(),
                cb::cubaseUnstable()                          ? "Cubase is in its unstable mode: save, then restart Cubase"
                : m.hotReload && !m.usesHooks && !m.usesPatches ? "reload it or restart Cubase to run it again"
                                                               : "it cannot hot-reload: restart Cubase to run it again");
    else if (m.faultStop == FaultStop::CoreFault)
        CU_LOGW("[%s] stopped for this session because a Cubays core fault cut its callback short (not this mod's fault)",
                m.id.c_str());
    // Its window procedures in child views / floating windows first, before any message moves focus or hides them
    // (childview.cpp guardOwner; off the UI thread the next core operation on them, or disconnect, does it).
    if (onUiThread()) childview::quarantineOwner(m.id);
    // The rest after the stack has unwound (tasks never run inside a mod frame): its frames may still be below us.
    HMODULE mod = m.module;
    FaultStop stopKind = m.faultStop;
    postToUi([id = m.id, mod, stopKind] {
        ModInfo* f = findMod(id);
        if (!f || !f->faulted || !f->module || f->module != mod) return;   // reloaded or unloaded meanwhile
        disconnect(*f);
        const char* why = stopKind == FaultStop::CoreFault ? "Cubays core fault in its callback"
                        : stopKind == FaultStop::ModFault  ? "its fault"
                                                           : "Cubase fault in its nested loop";
        CU_LOGI("[%s] detached after %s (DLL stays mapped)", id.c_str(), why);
        manager::refresh();
    });
}

void startMods()
{
    for (auto& m : g_mods) loadMod(m);
}

void stopMods()
{
    for (auto it = g_mods.rbegin(); it != g_mods.rend(); ++it) {
        modsettings::unsubscribeOwner(it->id);
        if (!it->module) continue;
        settings::dropPageProvider(it->id);
        ctrl::killOwner(it->id);
        childview::beginOwnerUnload(it->id);
        if (auto ex = (CuModExitFn)GetProcAddress(it->module, CU_MOD_EXIT_NAME)) guardedExit(*it, ex);
        settings::dropPageProvider(it->id);
        ctrl::killOwner(it->id);
        retireHostTable(it->id);
        purgeQueued(it->module);
        childview::endOwnerUnload(it->id);
        // Not unloaded: Cubase may still release views/controllers whose vtables
        // live in the mod after we are terminated. The process is exiting anyway.
    }
}

// ------------------------------------------------------------------ watcher
static void watchScan()
{
    ULONGLONG now = GetTickCount64();
    std::wstring root = modsDir();
    bool changed = false;

    // current folders + their stamps
    std::map<std::string, std::pair<std::wstring, ULONGLONG>> found;   // folder -> (name, stamp)
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((root + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
            found[narrow(fd.cFileName)] = { fd.cFileName, folderStamp(root + L"\\" + fd.cFileName) };
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    // 0. the built-in UI module: reload when its DLL changed and settled
    for (auto& m : g_mods) {
        if (!m.builtin) continue;
        ULONGLONG stamp = fileStampOf(m.dllPath);
        const std::string key = "\x01" + m.id;              // cannot clash with a folder name
        if (stamp == m.stamp) { g_pending.erase(key); continue; }
        auto& p = g_pending[key];
        if (p.stamp != stamp || !p.since) { p.stamp = stamp; p.since = now; continue; }
        if (now - p.since < 700) continue;
        g_pending.erase(key);
        CU_LOGI("watcher: %s changed, reloading", m.id.c_str());
        std::string why, id = m.id;
        bool ok = reloadMod(id, &why);
        if (!ok) CU_LOGE("watcher: %s reload failed: %s", id.c_str(), why.c_str());
        if (ModInfo* r = findMod(id)) r->stamp = stamp;
        if (ok) notice::withdraw("ui");
        else notice::report("ui", "", notice::Change::Updated);          // the installed module is not the one running
        changed = true;
        break;                                               // g_mods may have changed
    }

    // 1. removals first, so a rename (old folder gone, new one there) frees the id
    for (size_t i = 0; i < g_mods.size();) {
        if (g_mods[i].builtin || found.count(g_mods[i].id)) { ++i; continue; }
        std::string why;
        if (unloadMod(g_mods[i], &why)) {
            zone::removeOwner(g_mods[i].id);
            inspector::removeOwner(g_mods[i].id);
            CU_LOGI("watcher: %s removed", g_mods[i].id.c_str());
            g_mods.erase(g_mods.begin() + i);
            publishManifests();
        } else {
            g_mods[i].error = why;
            if ((g_mods[i].usesHooks || g_mods[i].usesPatches) && g_mods[i].module && !g_mods[i].restartNeeded) markRestart(g_mods[i], notice::Change::Removed);
            ++i;
        }
        changed = true;
    }
    for (auto it = g_rejected.begin(); it != g_rejected.end();)
        it = found.count(it->first) ? std::next(it) : g_rejected.erase(it);

    // 2. changed / new folders, once their files stopped changing (builds write in bursts)
    ModsPrefs prefs;
    bool prefsRead = false;
    for (auto& [folder, fs] : found) {
        const std::wstring& name = fs.first;
        ULONGLONG stamp = fs.second;
        ModInfo* m = findMod(folder);
        if (m && m->builtin) continue;                 // a folder named like a built-in id (rejected anyway)
        bool known = m ? m->stamp == stamp : (g_rejected.count(folder) && g_rejected[folder] == stamp);
        if (known) { g_pending.erase(folder); continue; }
        auto& p = g_pending[folder];
        if (p.stamp != stamp || !p.since) { p.stamp = stamp; p.since = now; continue; }
        if (now - p.since < 700) continue;
        g_pending.erase(folder);
        changed = true;
        if (!prefsRead) {
            bool unreadable = false;
            prefs = loadPrefs(&unreadable);
            if (!unreadable) g_zonePrefs = prefs.zones;
            prefsRead = true;
        }

        if (!m) {
            ModInfo nm;
            std::wstring dir = root + L"\\" + name;
            if (!readManifest(dir, name, nm, prefs)) { g_rejected[folder] = stamp; continue; }
            g_rejected.erase(folder);
            nm.stamp = stamp;
            CU_LOGI("watcher: new mod %s", nm.id.c_str());
            g_mods.push_back(std::move(nm));
            std::sort(g_mods.begin(), g_mods.end(), [](auto& a, auto& b) { return a.id < b.id; });
            publishManifests();
            if (ModInfo* added = findMod(folder)) loadMod(*added);
        } else if (safestart::safeMode() != safestart::Safe::No) {
            m->stamp = stamp;
            CU_LOGI("watcher: %s changed on disk (not loaded in safe mode)", m->id.c_str());
        } else if (!m->hotReload && m->module) {
            m->stamp = stamp;
            m->error = "changed on disk; restart Cubase to load the new version";
            markRestart(*m, notice::Change::Updated);
        } else {
            CU_LOGI("watcher: %s changed, reloading", m->id.c_str());
            std::string why;
            bool ok = reloadMod(m->id, &why);
            if (ModInfo* r = findMod(folder)) {
                r->stamp = stamp;            // recorded either way: a broken mod.json does not loop
                if (!ok) {
                    r->error = why;
                    if ((r->usesHooks || r->usesPatches) && r->module) markRestart(*r, notice::Change::Updated);   // reload refused: hooks / patches stay in Cubase
                }
            }
        }
    }
    if (changed) manager::refresh();
}

static void watchTick()
{
    if (++g_watchDiv % 30) return;     // ~1 s on the 30 Hz ticker
    // Timer messages also arrive inside modal loops a mod runs (file dialogs,
    // message boxes): never unload a module from under its own stack.
    if (g_inWatch || inModCall()) return;
    g_inWatch = true;
    callCore("mod watcher scan", [] { watchScan(); });   // a fault must not leave g_inWatch set (watcher dead)
    g_inWatch = false;
}

void startWatcher()
{
    if (!g_watchTicker) g_watchTicker = addTicker(&watchTick, "mod watcher");
}

} // namespace cucu
