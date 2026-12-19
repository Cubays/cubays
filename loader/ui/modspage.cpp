#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "../src/modtext_logic.h"
#include "../src/zone_logic.h"
#include "modspage.h"
#include "skinui.h"
#include "ui.h"

namespace cucu::modspage {

namespace {

using ui::host;
using ui::api;
using ui::tr;
using ui::zh;

// Per-input logging (every key in the search field, every switch and setting change) is for developing the page: it
// only runs with CUBAYS_DIAG=1 in the environment, and never writes what the user typed.
bool diagLog()
{
    static const bool on = [] {
        wchar_t buf[8]{};
        DWORD n = GetEnvironmentVariableW(L"CUBAYS_DIAG", buf, 8);
        return n == 1 && buf[0] == L'1';
    }();
    return on;
}

// Milliseconds since construction: how long a page takes to build and to open is logged (the Changelog lines are the biggest part).
struct Stopwatch {
    LARGE_INTEGER t0{}, freq{};
    Stopwatch() { QueryPerformanceFrequency(&freq); QueryPerformanceCounter(&t0); }
    double ms() const
    {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        return double(t.QuadPart - t0.QuadPart) * 1000.0 / double(freq.QuadPart);
    }
};

// A copy of the loader's entry: its strings are only valid until the list changes.
struct Mod {
    std::string id, name, version, author, description, error;
    bool enabled = false, compatible = true, loaded = false, hasDll = false, hotReload = true, usesHooks = false;
    uint32_t supportedZones = 0, activeZone = 0;
    bool restartNeeded = false;     // its files changed on disk and it cannot reload: applies after a Cubase restart
    int faulted = 0;                // 1: mod callback crashed; 2: stopped after Cubase fault in its nested dialog loop
    std::string crashed;            // on mods.json "crashed": since when; off until switched on again
    bool uninstallPending = false;  // uninstalled, runs until Cubase restarts (hooks), its files go then
};

// The installed core (or this module) differs from the running one.
bool coreRestartPending()
{
    return CU_UI_API_HAS(api(), restartPending) && api()->restartPending(nullptr) != 0;
}

int safeMode() { return CU_UI_API_HAS(api(), safeMode) ? api()->safeMode() : 0; }

bool devMode()
{
    if (CU_UI_API_HAS(api(), developerMode) && api()->developerMode)
        return api()->developerMode() != 0;
    wchar_t buf[8]{};
    DWORD n = GetEnvironmentVariableW(L"CUBAYS_DEV", buf, 8);
    return n == 1 && buf[0] == L'1';
}

std::string coreVersionText()
{
    if (CU_UI_API_HAS(api(), coreVersion) && api()->coreVersion) {
        const char* v = api()->coreVersion();
        if (v && *v) return v;
    }
    return {};
}

std::vector<Mod> listMods()
{
    std::vector<Mod> r;
    int n = api()->modCount();
    const bool hasZoneInfo = CU_UI_API_HAS(api(), modZoneInfo) && api()->modZoneInfo != nullptr;
    for (int i = 0; i < n; ++i) {
        CuModEntry e{};
        if (!api()->modAt(i, &e)) continue;
        Mod m;
        m.id = e.id ? e.id : "";
        m.name = e.name ? e.name : "";
        m.version = e.version ? e.version : "";
        m.author = e.author ? e.author : "";
        m.description = e.description ? e.description : "";
        m.error = e.error ? e.error : "";
        m.enabled = e.enabled != 0;
        m.compatible = e.compatible != 0;
        m.loaded = e.loaded != 0;
        m.hasDll = e.hasDll != 0;
        m.hotReload = e.hotReload != 0;
        m.usesHooks = e.usesHooks != 0;
        if (hasZoneInfo) api()->modZoneInfo(m.id.c_str(), &m.supportedZones, &m.activeZone);
        m.restartNeeded = CU_UI_API_HAS(api(), restartPending) && api()->restartPending(e.id) != 0;
        m.faulted = CU_UI_API_HAS(api(), modFaulted) ? api()->modFaulted(e.id) : 0;
        const char* crashed = CU_UI_API_HAS(api(), modCrashed) ? api()->modCrashed(e.id) : nullptr;
        m.crashed = crashed ? crashed : "";
        m.uninstallPending = CU_UI_API_HAS(api(), modUninstallPending) && api()->modUninstallPending &&
                             api()->modUninstallPending(e.id) != 0;
        r.push_back(std::move(m));
    }
    return r;
}

enum class Kind { Command, ModEnabled, ModReload, ModZone, Search, Display, Shown, Open, Demo, Setting, ClearThis, ClearAll,
                  Uninstall, ModsTab, UpdateInstall, Changelog, ChangelogMore, Intro,
                  UpdateMode, UpdateTarget, UpdateFrequency, Mirrors, VersionsLoad, VersionsHide, VersionInstall, ModAutoUpdate, Scroll,
                  RestoreMod, RestoreCubays };
struct Slot { Kind kind; std::string id; std::string name; std::string version = {}; };   // version: VersionInstall

// What a mod's declared setting needs when its control changes (Kind::Setting slots).
struct SettingSlot {
    std::string modId, key;
    int type = CU_SETTING_BOOL, min = 0, max = 0;
    std::vector<std::string> options;       // choice: stored text per index
};

// One controller per surface (Settings > Mods, the Mods zone tab) and load of this module: every page view of that
// surface binds to it, so the two pages keep their own search text and open rows. It is never released: open views may
// still hold it, and the loader makes it inert when this build unloads.
struct Surface {
    int id = CU_UI_SURFACE_SETTINGS;
    CuController ctrl = nullptr;
    std::map<std::string, int> tagOf;         // value name -> tag
    std::map<int, Slot> slots;                // tag -> meaning
    std::map<int, SettingSlot> settingSlots;  // tag -> mod setting it edits
    std::map<int, uint32_t> zoneChoices;      // Location tag -> the zones it lists (zone::locationZone)
    std::map<std::string, std::string> settingNames;   // setting spec -> value name (keys and ids never reach a binding path)
    int nextTag = 1;
    bool syncing = false;                     // our own value writes, not user input
    std::string lastXml;
    std::string lastName;
    std::string focus;                        // Settings only: the mod to show once the page is built (applyFocus)
    std::set<std::string> changelogAll;       // items (mod id, "" = Cubays) whose whole changelog is on the page, not the latest versions
    // A page that replaces the shown one (refresh) puts the reader back where the shown one was scrolled to. keepPlace is set when
    // that swap is queued and cleared by a task queued behind it: it covers the pages the swap makes (one for every window that shows
    // the tab) and never a page that is opened anew (the tab shown again, Settings opened again), which starts at its top.
    bool keepPlace = false;
    bool keepTaken = false;                   // the first page of this swap has read the position and queued the task that restores it
    int keepArm = 0;                          // counts the swaps asked for: a task that ends one must not end a later one
    std::string keepWhy;                      // what asked for the swap, and since when (the log)
    Stopwatch keepSince;
};
Surface g_surfaces[2];
Surface& g_settings = g_surfaces[CU_UI_SURFACE_SETTINGS];
// Page templates by content: both surfaces build the same page, so they share one template (skin names never repeat,
// and templates are never removed: no second copy for the other surface).
std::map<std::string, std::string> g_templates;
std::string g_prefix;                       // template names: unique for this load
int g_gen = 0;

void set(Surface& S, int tag, int v);
void sync(void* user);
bool refresh(Surface& S, const char* why);

int value(Surface& S, const std::string& name, Kind kind, const std::string& id = {})
{
    auto it = S.tagOf.find(name);
    if (it != S.tagOf.end()) return it->second;
    int tag = S.nextTag++;
    int r = (kind == Kind::Search || kind == Kind::Display || kind == Kind::Mirrors) ? host()->valueAddText(S.ctrl, tag, name.c_str())
                                                            : host()->valueAdd(S.ctrl, tag, name.c_str());
    if (r != 0) {
        UI_LOGW("mods page: value %s not added", name.c_str());
        return 0;
    }
    S.tagOf[name] = tag;
    S.slots[tag] = { kind, id, name };
    return tag;
}

int tagOf(Surface& S, const std::string& name)
{
    auto it = S.tagOf.find(name);
    return it != S.tagOf.end() ? it->second : 0;
}

std::string text(Surface& S, int tag)
{
    char buf[4096];
    if (!tag || host()->valueGetText(S.ctrl, tag, buf, sizeof buf) < 0) return {};
    return buf;
}

// Every word of the query must appear in the mod's name, author, id or description.
bool matches(const Mod& m, const std::string& query)
{
    return modtext::searchMatches(m.name, m.author, m.id, m.description, query);
}

// Shows the rows that match the search text (exposures bound to "show.<id>") and updates the live count.
void applySearch(Surface& S, const std::vector<Mod>& mods)
{
    std::string q = text(S, tagOf(S, "mods.search"));
    bool filtered = !modtext::splitSearchTokens(modtext::foldForSearch(q)).empty();
    size_t shown = 0;
    for (auto& m : mods) {
        bool hit = matches(m, q);
        if (hit) ++shown;
        set(S, tagOf(S, "show." + m.id), hit ? 1 : 0);
    }
    set(S, tagOf(S, "mods.none"), shown > 0 || mods.empty() ? 0 : 1);
    if (int cntTag = tagOf(S, "mods.count"); cntTag && CU_UI_API_HAS(api(), valueSetText) && api()->valueSetText) {
        std::string cnt = modtext::formatModCount(shown, mods.size(), filtered, zh());
        if (text(S, cntTag) != cnt) {
            S.syncing = true;
            api()->valueSetText(S.ctrl, cntTag, cnt.c_str());
            S.syncing = false;
        }
    }
}

void set(Surface& S, int tag, int v)
{
    if (!tag || host()->valueGetBool(S.ctrl, tag) == v) return;
    S.syncing = true;
    host()->valueSetBool(S.ctrl, tag, v);
    S.syncing = false;
}

// Closes every open mod row and returns their tags. Cubase lays out a row that is created open one row short (the last button of
// its body is cut off), and one that is opened on a page already in place in full: a page is built with its rows closed and
// they are opened again once it is in place (see createView).
std::vector<int> closeOpenRows(Surface& S)
{
    std::vector<int> rows;
    for (const auto& [tag, slot] : S.slots)
        if (slot.kind == Kind::Open && host()->valueGetBool(S.ctrl, tag)) rows.push_back(tag);
    for (int tag : rows) set(S, tag, 0);
    return rows;
}

// Lets Cubase carry out the view updates it has queued (a section that opens, a scroll view's range, a scroll view's position) now
// rather than at its next idle, so a page is final before anything is drawn.
void flushViews()
{
    if (CU_UI_API_HAS(api(), flushViewUpdates) && api()->flushViewUpdates) api()->flushViewUpdates();
}

// ---- mod settings: the controls of a mod's mod.json "settings" ----
// Values are the mod's own settings\<id>.json (the file its settingGet reads, on every call), so a
// change here reaches the running mod at its next read: nothing to reload.
const char* pick(const char* zhText, const char* enText)
{
    return (zh() && zhText && *zhText) ? zhText : (enText ? enText : "");
}

// Stored text is read as leniently as the mods read it (Cuantify's settings parsers): whitespace is
// ignored and letter case does not matter; an integer is its leading digits (trailing text is
// ignored) and clamped to min..max. Text that means nothing shows the declared default.
std::string squash(const std::string& t)
{
    std::string o;
    for (unsigned char c : t)
        if (!isspace(c)) o += (char)(c < 0x80 ? tolower(c) : c);
    return o;
}

bool parseBoolText(const std::string& t, bool& out)
{
    std::string l = squash(t);
    if (l == "true" || l == "1" || l == "on" || l == "yes") { out = true; return true; }
    if (l == "false" || l == "0" || l == "off" || l == "no") { out = false; return true; }
    return false;
}

// Control value for stored text; false when the text means nothing for this setting.
bool settingValueOf(const SettingSlot& ss, const std::string& text, int& out)
{
    if (ss.type == CU_SETTING_BOOL) {
        bool b = false;
        if (!parseBoolText(text, b)) return false;
        out = b ? 1 : 0;
        return true;
    }
    if (ss.type == CU_SETTING_INT) {
        char* end = nullptr;
        long v = strtol(text.c_str(), &end, 10);
        if (end == text.c_str()) return false;
        out = (int)(v < ss.min ? ss.min : v > ss.max ? ss.max : v);
        return true;
    }
    std::string want = squash(text);
    for (size_t i = 0; i < ss.options.size(); ++i)
        if (squash(ss.options[i]) == want) { out = (int)i; return true; }
    return false;
}

void setNumber(Surface& S, int tag, int v)
{
    if (!tag || api()->valueGetInt(S.ctrl, tag) == v) return;
    S.syncing = true;
    api()->valueSetInt(S.ctrl, tag, v);
    S.syncing = false;
}

// The page's scroll position in pixels, kept on the surface's controller: the page's scroll view writes it as it is scrolled
// (skinui::Page::xml), and a page that replaces it is scrolled back to it (createView). Empty when the loader has no scroll values:
// a rebuilt page then starts at its top, as it always did.
std::string scrollValue(Surface& S)
{
    if (!S.ctrl || !CU_UI_API_HAS(api(), valueAddScroll) || !api()->valueAddScroll) return {};
    const std::string name = "mods.scroll";
    if (tagOf(S, name)) return name;
    const int tag = S.nextTag++;
    if (api()->valueAddScroll(S.ctrl, tag, name.c_str()) != 0) {
        UI_LOGW("mods page: value %s not added", name.c_str());
        return {};
    }
    S.tagOf[name] = tag;
    S.slots[tag] = { Kind::Scroll, "", name };
    return name;
}

// The page's scroll position in pixels from its top: what its scroll view last wrote to the value (0 without a scroll value).
int scrollPlace(Surface& S)
{
    const int tag = tagOf(S, "mods.scroll");
    return tag ? std::max(0, api()->valueGetInt(S.ctrl, tag)) : 0;
}

// Scrolls the page to `pos` pixels from its top, or as far down as it goes. The scroll view only moves on a change of its value, and
// the value may already hold `pos` (the page was made with it) or the end of a page that is shorter now: it is taken to the top
// first, so there is always a change to follow, and the view has moved when this returns.
void scrollTo(Surface& S, int pos)
{
    const int tag = tagOf(S, "mods.scroll");
    if (!tag || pos <= 0) return;
    S.syncing = true;
    api()->valueSetInt(S.ctrl, tag, 0);
    api()->valueSetInt(S.ctrl, tag, pos);                // cut to the page's range
    S.syncing = false;
    flushViews();
}

// ---- Restore defaults (core 1.2.0) ----
// One button under a mod's settings and one under Cubays' own, while something differs from its default; while everything is at its
// default the button is not there and a dim line says so (an exposure per element, by value, so a change shows without a rebuild). The
// button asks first (askRestore); `kind` is RestoreMod (id = the mod) or RestoreCubays.
bool restoreAvailable()
{
    return CU_UI_API_HAS(api(), cubaysSettingsAtDefault) && api()->restoreModSettings && api()->restoreCubaysSettings &&
           api()->cubaysSettingsAtDefault && CU_UI_API_HAS(api(), cubaseAsk) && api()->cubaseAsk;
}

// Whether a declared setting reads as something else than its default (what the page shows; text as the core reads it for the mod).
bool settingDiffers(const std::string& modId, const CuModSetting& s)
{
    char buf[4096];
    const std::string def = s.defaultValue ? s.defaultValue : "";
    if (s.type == CU_SETTING_TEXT) {
        if (api()->modSettingGet(modId.c_str(), s.key, buf, sizeof buf) < 0) buf[0] = 0;
        return std::string(buf) != def;
    }
    SettingSlot ss;
    ss.type = s.type;
    ss.min = s.type == CU_SETTING_CHOICE ? 0 : s.min;
    ss.max = s.type == CU_SETTING_CHOICE ? s.optionCount - 1 : s.max;
    for (int k = 0; k < s.optionCount; ++k) ss.options.push_back(s.options[k].value);
    int v = 0, dv = 0;
    if (api()->modSettingGet(modId.c_str(), s.key, buf, sizeof buf) < 0 || !settingValueOf(ss, buf, v)) settingValueOf(ss, def, v);
    settingValueOf(ss, def, dv);
    return v != dv;
}

// A setting was changed on the other surface: this surface's control shows the value too (the page is not rebuilt for it).
void followSetting(Surface& X, const std::string& modId, const std::string& key)
{
    for (int i = 0, n = api()->modSettingCount(modId.c_str()); i < n; ++i) {
        CuModSetting s{};
        if (!api()->modSettingAt(modId.c_str(), i, &s) || key != s.key) continue;
        const std::string def = s.defaultValue ? s.defaultValue : "";
        for (auto& [tag, ss] : X.settingSlots) {
            if (ss.modId != modId || ss.key != key) continue;
            char buf[4096];
            if (s.type == CU_SETTING_TEXT) {
                if (api()->modSettingGet(modId.c_str(), s.key, buf, sizeof buf) < 0) buf[0] = 0;
                if (CU_UI_API_HAS(api(), valueSetText) && text(X, tag) != buf) {
                    X.syncing = true;
                    api()->valueSetText(X.ctrl, tag, buf);
                    X.syncing = false;
                }
                continue;
            }
            int v = 0;
            if (api()->modSettingGet(modId.c_str(), s.key, buf, sizeof buf) < 0 || !settingValueOf(ss, buf, v)) settingValueOf(ss, def, v);
            if (s.type == CU_SETTING_BOOL) set(X, tag, v);
            else setNumber(X, tag, v);
        }
        return;
    }
}

// Whether any setting the page lists for the mod differs from its default.
bool modDiffers(const std::string& id)
{
    int n = api()->modSettingCount(id.c_str());
    for (int i = 0; i < n; ++i) {
        CuModSetting s{};
        if (!api()->modSettingAt(id.c_str(), i, &s)) continue;
        if (s.type == CU_SETTING_TEXT && !CU_UI_API_HAS(api(), valueSetText)) continue;      // not listed
        if (settingDiffers(id, s)) return true;
    }
    return false;
}

// The button or the dim line, by value (key: "cubays" or "mod.<id>"); a surface that has no such element yet is left alone.
void showRestore(Surface& S, const std::string& key, bool differs)
{
    set(S, tagOf(S, "rd.on." + key), differs ? 1 : 0);
    set(S, tagOf(S, "rd.off." + key), differs ? 0 : 1);
}

// A setting changed (on either surface, or by the mod itself): both surfaces show the button or the line for its state at once, the
// page staying as it is. The Cubays section is the same for a change of its own settings (the loader applies those on its own queue,
// and its page sync follows: sync() brings this up to date too).
void updateRestoreMod(const std::string& id)
{
    if (!restoreAvailable()) return;
    const bool differs = modDiffers(id);
    for (Surface& X : g_surfaces)
        if (X.ctrl) showRestore(X, "mod." + id, differs);
}

void updateRestoreCubays()
{
    if (!restoreAvailable()) return;
    const bool differs = api()->cubaysSettingsAtDefault() == 0;
    for (Surface& X : g_surfaces)
        if (X.ctrl) showRestore(X, "cubays", differs);
}

void addRestore(Surface& S, skinui::Page& p, Kind kind, const std::string& id, bool differs)
{
    const std::string key = kind == Kind::RestoreCubays ? "cubays" : "mod." + id;
    const std::string button = "rd." + key, show = "rd.on." + key, none = "rd.off." + key;
    value(S, button, kind, id);
    value(S, show, Kind::Shown, id);
    value(S, none, Kind::Shown, id);
    showRestore(S, key, differs);
    p.gap();
    p.beginShow(show).buttons({ { button, tr("恢复默认值…", "Restore Defaults…"), "",
                                  kind == Kind::RestoreCubays
                                      ? tr("把这一节的设置恢复为默认值（先询问）", "Put the settings of this section back to their defaults (asks first)")
                                      : tr("把这个 Mod 的上述设置恢复为默认值（先询问）", "Put the settings above back to this mod's defaults (asks first)") } }).endShow();
    p.beginShow(none).hint(tr("所有设置都是默认值。", "All settings are at their defaults.")).endShow();
}

// A mod's settings inside its expanded row, in declaration order.
void addModSettings(Surface& S, skinui::Page& p, const Mod& m)
{
    if (!CU_UI_API_HAS(api(), valueSetInt)) return;
    int n = api()->modSettingCount(m.id.c_str());
    if (n <= 0) return;
    p.gap().heading(tr("设置", "Settings"));
    int listed = 0;
    bool differs = false;                     // a listed setting shows something else than its default
    for (int i = 0; i < n; ++i) {
        CuModSetting s{};
        if (!api()->modSettingAt(m.id.c_str(), i, &s)) continue;
        std::string label = pick(s.labelZh, s.labelEn), hint = pick(s.hintZh, s.hintEn);
        // A text field needs valueSetText to show the stored value (a core that has no text type never lists one).
        if (s.type == CU_SETTING_TEXT && !CU_UI_API_HAS(api(), valueSetText)) continue;
        SettingSlot ss;
        ss.modId = m.id;
        ss.key = s.key;
        ss.type = s.type;
        ss.min = s.type == CU_SETTING_CHOICE ? 0 : s.min;
        ss.max = s.type == CU_SETTING_CHOICE ? s.optionCount - 1 : s.max;
        std::vector<std::string> captions;
        std::string spec = m.id + "\n" + s.key + "\n" + std::to_string(s.type) + "\n" + std::to_string(ss.min) + "\n" + std::to_string(ss.max);
        for (int k = 0; k < s.optionCount; ++k) {
            ss.options.push_back(s.options[k].value);
            captions.push_back(pick(s.options[k].labelZh, s.options[k].labelEn));
            spec += "\n" + ss.options.back();
        }
        // The control's value is named by this load's counter, not by the mod's key (a key may hold
        // characters a binding path reads as something else). A changed declaration is a new value.
        auto nit = S.settingNames.find(spec);
        if (nit == S.settingNames.end())
            nit = S.settingNames.emplace(spec, "setting." + std::to_string(S.settingNames.size() + 1)).first;
        const std::string& name = nit->second;
        int tag = tagOf(S, name);
        if (!tag) {
            tag = S.nextTag++;
            int r = s.type == CU_SETTING_BOOL ? host()->valueAdd(S.ctrl, tag, name.c_str())
                  : s.type == CU_SETTING_TEXT ? host()->valueAddText(S.ctrl, tag, name.c_str())
                                              : api()->valueAddInt(S.ctrl, tag, name.c_str(), ss.min, ss.max);
            if (r != 0) {
                UI_LOGW("mods page: value %s not added (%s.%s)", name.c_str(), m.id.c_str(), s.key);
                continue;
            }
            S.tagOf[name] = tag;
            S.slots[tag] = { Kind::Setting, m.id, name };
            S.settingSlots[tag] = ss;
        }
        // Shown value: what the mod's file says, else the declared default.
        char buf[4096];
        int v = 0;
        ++listed;
        differs |= settingDiffers(m.id, s);
        if (s.type == CU_SETTING_TEXT) {
            // The core answers with what the mod reads: the stored text, else the default (missing, empty or bad).
            if (api()->modSettingGet(m.id.c_str(), s.key, buf, sizeof buf) < 0) buf[0] = 0;
            if (text(S, tag) != buf) {
                S.syncing = true;
                api()->valueSetText(S.ctrl, tag, buf);
                S.syncing = false;
            }
            p.textEntry(name, label, hint, s.defaultValue ? s.defaultValue : "");
            continue;
        }
        if (api()->modSettingGet(m.id.c_str(), s.key, buf, sizeof buf) < 0 || !settingValueOf(ss, buf, v))
            settingValueOf(ss, s.defaultValue ? s.defaultValue : "", v);
        if (s.type == CU_SETTING_BOOL) set(S, tag, v);
        else setNumber(S, tag, v);

        if (s.type == CU_SETTING_BOOL) {
            p.toggle(name, label, hint);
        } else if (s.type == CU_SETTING_INT) {
            p.valueBox(name, label, hint.empty() ? std::to_string(s.min) + " .. " + std::to_string(s.max) : hint,
                       pick(s.unitsZh, s.unitsEn));
        } else {
            p.label(label).radioGroup(name, captions, hint);
        }
    }
    if (listed > 0 && restoreAvailable()) addRestore(S, p, Kind::RestoreMod, m.id, differs);
}

void applySetting(Surface& S, int tag)
{
    auto it = S.settingSlots.find(tag);
    if (it == S.settingSlots.end()) return;
    const SettingSlot& ss = it->second;
    std::string text;
    if (ss.type == CU_SETTING_BOOL) {
        text = host()->valueGetBool(S.ctrl, tag) ? "true" : "false";
    } else if (ss.type == CU_SETTING_TEXT) {
        text = modspage::text(S, tag);      // stored as typed; the core cleans it ("" = the default)
    } else {
        int v = api()->valueGetInt(S.ctrl, tag);
        if (ss.type == CU_SETTING_CHOICE) {
            if (v < 0 || v >= (int)ss.options.size()) return;
            text = ss.options[v];
        } else {
            text = std::to_string(v < ss.min ? ss.min : v > ss.max ? ss.max : v);
        }
    }
    api()->modSettingSet(ss.modId.c_str(), ss.key.c_str(), text.c_str());
    if (diagLog()) UI_LOGI("mods page: setting %s.%s changed", ss.modId.c_str(), ss.key.c_str());   // stored for the mod's next settingGet
    for (Surface& X : g_surfaces)              // the pages were not rebuilt for this change: the other surface shows it, and the button follows
        if (&X != &S && X.ctrl) followSetting(X, ss.modId, ss.key);
    updateRestoreMod(ss.modId);
}

// ---- per-project data: the clear buttons (core 0.9.0) ----
bool hasProjectData() { return CU_UI_API_HAS(api(), cubaseAsk) && api()->modProjectData && api()->cubaseAsk; }

// The blocks are in the page for every mod and shown by value, so what the mod has stored never changes the layout.
// Returns the bits; `project` gets the active project's name.
int showProjectData(Surface& S, const std::string& id, std::string* project = nullptr)
{
    char name[2048] = "";     // a file name is at most 255 UTF-16 units: at most 1020 bytes of UTF-8
    int bits = hasProjectData() ? api()->modProjectData(id.c_str(), name, (int)sizeof name) : 0;
    if (project) *project = name;
    if (!tagOf(S, "pd.this." + id)) return bits;
    set(S, tagOf(S, "pd.this." + id), (bits & 1) ? 1 : 0);
    set(S, tagOf(S, "pd.other." + id), bits == 2 ? 1 : 0);
    return bits;
}

// Another project became active while Settings is open: the blocks follow it.
int g_eventToken = 0;
void onEvent(void*, CuEvent ev)
{
    if (ev != CU_EVENT_PROJECT_CHANGED || !hasProjectData()) return;
    for (Surface& S : g_surfaces)
        if (S.ctrl)
            for (auto& m : listMods()) showProjectData(S, m.id);
}

std::string modName(const std::string& id)
{
    for (auto& m : listMods())
        if (m.id == id) return m.name.empty() ? m.id : m.name;
    return id;
}

// A clear that did not complete (clearModProjectData < 0): says why, with the log a click away. False when it did not.
bool clearFailed(const std::string& id, const std::string& name, int r)
{
    const char* why = nullptr;
    if (r == -1) why = tr("Cubase 正在保存项目，没有清除任何数据。请等保存完成后再试。",
                          "Cubase is saving the project, so nothing was cleared. Try again when the save is done.");
    else if (r == -2) why = tr("有些数据没能删除（文件被占用或只读）。详情见 Cubays 日志。",
                               "Some of the data could not be deleted (a file is in use or read-only). The Cubays log has the details.");
    else if (r == -3) why = tr("当前项目已经换了，没有清除任何数据。",
                               "Another project is active now, so nothing was cleared.");
    if (!why) return false;
    UI_LOGW("mods page: clear of %s did not complete (%d)", id.c_str(), r);
    std::string text = tr("“", "\"") + name + tr("”的数据：", "\" data: ") + why;
    if (api()->cubaseAsk(text.c_str(), tr("确定", "OK"), tr("打开日志", "Open Log")) == 2) api()->openLog();
    return true;
}

// Cubase's own question first, Cancel as its first button (Enter cancels, as in Cubase's own Back up questions); only a
// click on "Clear" (the second button) clears: Esc and the title bar's X close the box without a button (0). The state is read again first: the page may show another project than the active one. Runs after the
// push's callback (the box is modal).
void askClear(Surface& S, const std::string& id, bool all)
{
    std::string project;
    int bits = showProjectData(S, id, &project);
    if (all ? !(bits & 2) : !(bits & 1)) {
        UI_LOGI("mods page: clear of %s not asked - nothing to clear for %s now", id.c_str(), all ? "any project" : "the active project");
        return;
    }
    std::string name = modName(id);
    std::string q = all
        ? tr("要清除“", "Clear the data \"") + name +
          tr("”为这台电脑上所有项目保存的数据吗？包括这些项目文件夹中的共享数据。此操作无法撤销。",
             "\" keeps for every project on this computer, including the shared data in those project folders? This cannot be undone.")
        : tr("要清除“", "Clear the data \"") + name + tr("”为项目“", "\" keeps for the project \"") + project +
          tr("”保存的数据吗？包括项目文件夹中的共享数据。此操作无法撤销。",
             "\", including its shared data in the project folder? This cannot be undone.");
    int a = api()->cubaseAsk(q.c_str(), tr("取消", "Cancel"), tr("清除", "Clear"));
    bool confirmed = a == 2;
    UI_LOGI("mods page: clear %s data of %s - %s", all ? "all projects'" : "this project's", id.c_str(),
            confirmed ? "confirmed (Clear)" : a == 1 ? "cancelled (Cancel)" : a == 0 ? "cancelled (box closed without a button)"
                                                                         : "no question box on this build, nothing done");
    if (confirmed) {
        int r = api()->clearModProjectData(id.c_str(), all ? 1 : 0, project.c_str());
        clearFailed(id, name, r);
    }
    showProjectData(S, id);
}

// ---- Restore defaults: the question and the call (core 1.2.0) ----
// Cubase's own question first, Cancel as its first button (Enter cancels); only a click on "Restore Defaults" (the second button)
// restores: Esc and the title bar's X close the box without a button (0). It names the mod, and says what stays. Runs after the push's
// callback (the box is modal). The core takes the declared settings out of the mod's file, tells the mod as for a change on the page,
// and syncs the pages; they are brought up to date here as well, so that they show the defaults when this returns.
void restoreFailed(const std::string& name)
{
    std::string text = tr("“", "\"") + name + tr("”的设置没能恢复：设置文件无法读取或写入，其中的值保持原样。",
                                                 "\" settings could not be restored: the settings file cannot be read or written, so its values stay as they were.");
    UI_LOGW("mods page: restore defaults of %s did not complete", name.c_str());
    if (api()->cubaseAsk(text.c_str(), tr("确定", "OK"), tr("打开日志", "Open Log")) == 2) api()->openLog();
}

void askRestore(bool cubays, const std::string& id)
{
    if (!restoreAvailable()) return;
    const std::string name = cubays ? "Cubays" : modName(id);
    if (cubays && api()->cubaysSettingsAtDefault() != 0) {          // the page shows the button only otherwise: the state changed since
        UI_LOGI("mods page: restore defaults of Cubays not asked - everything is at its default");
        return;
    }
    std::string q = cubays
        ? tr("要把 Cubays 的设置恢复为默认值吗？Mods 标签、自动更新、自动安装的范围、检查频率和下载镜像会改回默认值。各个 Mod 自己的自动更新开关、Mod 的设置和快捷键不受影响。此操作无法撤销。",
             "Restore the Cubays settings to their defaults? The Mods tab, automatic updates, which updates to install, how often to check and the download mirrors go back to their defaults. Each mod's own Auto update switch, the mods' settings and key commands stay. This cannot be undone.")
        : tr("要把“", "Restore the settings of \"") + name +
          tr("”的设置恢复为默认值吗？只有这里列出的设置会改变；它自己记住的内容（窗口大小、分隔条位置等）、快捷键和项目数据不受影响。此操作无法撤销。",
             "\" to their defaults? Only the settings listed here change; what it remembers on its own (window sizes, positions), its key commands and its project data stay. This cannot be undone.");
    int a = api()->cubaseAsk(q.c_str(), tr("取消", "Cancel"), tr("恢复默认值", "Restore Defaults"));
    UI_LOGI("mods page: restore defaults of %s - %s", cubays ? "Cubays" : id.c_str(),
            a == 2 ? "confirmed (Restore Defaults)" : a == 1 ? "cancelled (Cancel)" : a == 0 ? "cancelled (box closed without a button)"
                                                                                          : "no question box on this build, nothing done");
    if (a != 2) return;
    int r = cubays ? api()->restoreCubaysSettings() : api()->restoreModSettings(id.c_str());
    UI_LOGI("mods page: restore defaults of %s -> %d", cubays ? "Cubays" : id.c_str(), r);
    if (r < 0) restoreFailed(name);
    for (Surface& X : g_surfaces)
        if (X.ctrl) refresh(X, "settings restored to their defaults");
}

void addProjectData(Surface& S, skinui::Page& p, const Mod& m)
{
    if (!hasProjectData()) return;
    std::string th = "pd.this." + m.id, ot = "pd.other." + m.id;
    value(S, th, Kind::Shown, m.id);
    value(S, ot, Kind::Shown, m.id);
    value(S, "pdclear.this." + m.id, Kind::ClearThis, m.id);
    value(S, "pdclear.all." + m.id, Kind::ClearAll, m.id);
    skinui::Button one{ "pdclear.this." + m.id, tr("清除这个项目的", "Clear for This Project"), "",
                        tr("删除这个 Mod 为当前项目保存的数据（先询问）", "Delete what this mod keeps for the open project (asks first)") };
    skinui::Button every{ "pdclear.all." + m.id, tr("清除所有项目的", "Clear for All Projects"), "",
                          tr("删除这个 Mod 为这台电脑上所有项目保存的数据（先询问）",
                             "Delete what this mod keeps for every project on this computer (asks first)") };
    // One element per exposure, as the page's other shown-by-value lines.
    for (const std::string* v : { &th, &ot }) p.beginShow(*v).gap().endShow().beginShow(*v).heading(tr("项目数据", "Project Data")).endShow();
    p.beginShow(th).note(tr("它为当前项目保存了数据。", "It keeps data for the open project.")).endShow()
     .beginShow(th).buttons({ one, every }).endShow();
    p.beginShow(ot).note(tr("它为这台电脑上的其他项目保存了数据。", "It keeps data for other projects on this computer.")).endShow()
     .beginShow(ot).buttons({ every }).endShow();
    showProjectData(S, m.id);
}

// ---- uninstall (core 0.20.0) ----
bool canUninstall()
{
    return CU_UI_API_HAS(api(), modSettingsStored) && api()->uninstallMod && api()->cubaseAsk && hasProjectData();
}

// The questions, in Cubase's own box, each with the safe answer first (Enter keeps everything): uninstall at all, then
// the project data (only when there is some), then the mod's own settings file (only when it is there), then its kept key commands (only when it has some). Esc or the X on
// any of them stops the uninstall with nothing changed. Then the core uninstalls, as its own task (this runs inside a mod
// call, where a mod cannot be unloaded): the data goes there, once the uninstall cannot be refused, before the unload (so
// the mod still hears CU_EVENT_PROJECT_DATA_CLEARED), and the core shows a failure or a folder in use itself. Runs after
// the push's callback (the boxes are modal).
void askUninstall(const std::string& id)
{
    Mod m;
    bool found = false;
    for (auto& x : listMods()) if (x.id == id) { m = x; found = true; }
    if (!found || !canUninstall()) return;
    std::string name = m.name.empty() ? m.id : m.name;
    std::string v = m.version.empty() ? "" : " " + m.version;
    std::string q = tr("要卸载“", "Uninstall \"") + name + tr("”", "\"") + v +
                    tr(v.empty() ? "吗？" : " 吗？", "?") +
                    tr("它的文件会从 Mods 文件夹中删除。此操作无法撤销。", " Its files are deleted from the Mods folder. This cannot be undone.");
    if (m.usesHooks && m.loaded)
        q += tr("它挂钩了 Cubase 的代码，所以会一直运行到 Cubase 重启；它的文件在下次启动时删除。",
                " It hooks into Cubase, so it keeps running until Cubase restarts; its files are deleted at the next start.");
    int a = api()->cubaseAsk(q.c_str(), tr("取消", "Cancel"), tr("卸载", "Uninstall"));
    if (a != 2) {
        UI_LOGI("mods page: uninstall of %s %s", id.c_str(), a == 1 ? "cancelled (Cancel)" : a == 0 ? "cancelled (box closed)" : "not asked (no question box)");
        return;
    }
    bool deleteData = false;
    int bits = api()->modProjectData(id.c_str(), nullptr, 0);
    if (bits) {
        std::string d = tr("“", "\"") + name +
                        tr("”为这台电脑上的项目保存了数据。要一并删除这些数据吗？包括这些项目文件夹中的共享数据。此操作无法撤销。",
                           "\" keeps data for projects on this computer. Delete that data too, including the shared data in those project folders? This cannot be undone.");
        a = api()->cubaseAsk(d.c_str(), tr("保留数据", "Keep Data"), tr("删除数据", "Delete Data"));
        if (a != 1 && a != 2) { UI_LOGI("mods page: uninstall of %s cancelled at the data question", id.c_str()); return; }
        deleteData = a == 2;
    }
    bool deleteSettings = false, deleteKeys = false;
    const int stored = api()->modSettingsStored(id.c_str());        // bit 1 settings file, bit 2 kept key command bindings
    if (stored & 1) {
        std::string t = tr("也要删除“", "Delete the settings of \"") + name +
                        tr("”的设置吗？保留的话，以后再安装它时会沿用这些设置。",
                           "\" too? Kept, they are used again if you install it later.");
        a = api()->cubaseAsk(t.c_str(), tr("保留设置", "Keep Settings"), tr("删除设置", "Delete Settings"));
        if (a != 1 && a != 2) { UI_LOGI("mods page: uninstall of %s cancelled at the settings question", id.c_str()); return; }
        deleteSettings = a == 2;
    }
    if (stored & 2) {
        std::string t = tr("也要删除“", "Delete the key commands of \"") + name +
                        tr("”的快捷键吗？保留的话，以后再安装它时会恢复这些快捷键。",
                           "\" too? Kept, they are put back if you install it later.");
        a = api()->cubaseAsk(t.c_str(), tr("保留快捷键", "Keep Key Commands"), tr("删除快捷键", "Delete Key Commands"));
        if (a != 1 && a != 2) { UI_LOGI("mods page: uninstall of %s cancelled at the key commands question", id.c_str()); return; }
        deleteKeys = a == 2;
    }
    int r = api()->uninstallMod(id.c_str(), (deleteSettings ? CU_UNINSTALL_DELETE_SETTINGS : 0) | (deleteData ? CU_UNINSTALL_CLEAR_DATA : 0) |
                                                (deleteKeys ? CU_UNINSTALL_DELETE_KEYS : 0));
    UI_LOGI("mods page: uninstall %s -> %d (queued; data %s, settings %s, key commands %s)", id.c_str(), r, deleteData ? "to be deleted" : "kept",
            deleteSettings ? "to be deleted" : "kept", deleteKeys ? "to be deleted" : "kept");
}

void addUninstall(Surface& S, skinui::Page& p, const Mod& m)
{
    if (!canUninstall() || m.uninstallPending) return;
    value(S, "uninstall." + m.id, Kind::Uninstall, m.id);
    p.gap().buttons({ { "uninstall." + m.id, tr("卸载…", "Uninstall…"), "",
                        tr("从 Mods 文件夹中删除这个 Mod（先询问）", "Remove this mod from the Mods folder (asks first)") } });
}

// ---- introduction page (core 1.0.0) ----
// A mod may bundle docs\index.html: Introduction opens it in the system's browser (a local file, so it works offline and is always the
// page of the installed version). The core decides whether the file is there and inside the mod's folder, and opens it.
bool introAvailable()
{
    return CU_UI_API_HAS(api(), openModIntro) && api()->modIntro && api()->openModIntro;
}

// What an Introduction press found, shown under the row's button until the page is built again: "gone" replaces the button (the file
// went after the page was built), "failed" is the system not starting the browser. Shared by both surfaces.
std::set<std::string> g_introGone, g_introFailed;

void addIntro(Surface& S, skinui::Page& p, const Mod& m)
{
    if (!introAvailable()) return;
    if (!api()->modIntro(m.id.c_str())) {
        if (g_introGone.count(m.id)) p.gap().hint(tr("这个 Mod 的介绍页已经不在它的文件夹里了。", "This mod's introduction page is no longer in its folder."));
        return;
    }
    g_introGone.erase(m.id);
    value(S, "intro." + m.id, Kind::Intro, m.id);
    p.gap().buttons({ { "intro." + m.id, tr("介绍", "Introduction"), "arrowTopRightIcon",
                        tr("在浏览器中打开这个 Mod 自带的介绍页（本地文件，无需联网）",
                           "Open this mod's introduction page in your web browser (a local file, no internet needed)") } });
    if (g_introFailed.count(m.id))
        p.hint(tr("系统没能打开介绍页。请确认已设置默认浏览器。", "Windows could not open the introduction page. Check that a default web browser is set."));
}

void openIntro(const std::string& id)
{
    if (!introAvailable()) return;
    const int r = api()->openModIntro(id.c_str());
    UI_LOGI("mods page: Introduction of %s -> %d", id.c_str(), r);
    if (r == 1) {
        if (g_introFailed.erase(id) == 0 && g_introGone.erase(id) == 0) return;
    } else if (r == 0) {
        g_introGone.insert(id);       // the file went since the page was built: the line replaces the button
    } else {
        g_introFailed.insert(id);
    }
    for (Surface& x : g_surfaces) refresh(x, "introduction page");
}

// ---- update check and changelog viewer (core 1.0.0) ----
bool updatesAvailable()
{
    return CU_UI_API_HAS(api(), setAutoUpdateCheck) && api()->updateStatus && api()->updateItem && api()->checkForUpdates &&
           api()->installUpdate && api()->changelog && api()->autoUpdateCheck && api()->setAutoUpdateCheck;
}

CuUpdateItem updateItemOf(const std::string& modId)   // "" = Cubays itself
{
    CuUpdateItem it{};
    if (updatesAvailable()) api()->updateItem(modId.empty() ? nullptr : modId.c_str(), &it);
    return it;
}

// The update settings, the version choice and the mirrors (appended to the table later than the update check itself).
bool updateSettingsAvailable()
{
    return updatesAvailable() && CU_UI_API_HAS(api(), installVersion) && CU_UI_API_HAS(api(), valueSetInt) && api()->valueAddInt &&
           api()->updateMode && api()->setUpdateMode && api()->updateTarget && api()->setUpdateTarget && api()->updateFrequency &&
           api()->setUpdateFrequency && api()->downloadMirrors && api()->setDownloadMirrors && api()->versionList && api()->versionAt &&
           api()->loadVersions && api()->hideVersions && api()->installVersion;
}

// A mod's own Auto update switch (appended to the table after the update settings).
bool modAutoUpdateAvailable()
{
    return updateSettingsAvailable() && CU_UI_API_HAS(api(), setModAutoUpdate) && api()->modAutoUpdate && api()->setModAutoUpdate;
}

// "14:05" in the local time zone.
std::string clockText(int64_t unixSeconds)
{
    time_t t = (time_t)unixSeconds;
    tm lt{};
    if (unixSeconds <= 0 || localtime_s(&lt, &t) != 0) return {};
    char b[16];
    snprintf(b, sizeof b, "%02d:%02d", lt.tm_hour, lt.tm_min);
    return b;
}

// The answer of the last check (or what is running) under the page's buttons.
std::string updateStatusLine()
{
    CuUpdateStatus s{};
    if (!updatesAvailable() || !api()->updateStatus(&s)) return {};
    if (s.checking) return tr("正在检查更新…", "Checking for updates…");
    if (s.working) return tr("正在下载或安装更新…", "Downloading or installing an update…");
    if (!s.checked) return {};
    std::string at = clockText(s.checkedAt);
    std::string when = at.empty() ? std::string() : tr("（检查于 ", " (checked at ") + at + tr("）", ")");
    if (!s.reached) {
        std::string retry = clockText(s.retryAt);
        if (!retry.empty())
            return tr("已达到 GitHub 的请求上限，请在 ", "GitHub's request limit is reached. Try again after ") + retry + tr(" 之后再试。", ".");
        std::string why = s.error && *s.error ? std::string(tr("：", ": ")) + s.error : std::string();
        return tr("无法连接 GitHub", "Could not reach GitHub") + why + tr("。没有检查更新。", ". No update check was made.");
    }
    std::string r = s.available == 0
        ? std::string(tr("所有内容都是最新的", "Everything is up to date")) + when + tr("。", ".")
        : (zh() ? "有 " + std::to_string(s.available) + " 个可用更新" + when + "。"
                : std::to_string(s.available) + (s.available == 1 ? " update is available" : " updates are available") + when + ".");
    if (s.failed > 0)
        r += zh() ? " 有 " + std::to_string(s.failed) + " 项无法检查。" : " " + std::to_string(s.failed) + (s.failed == 1 ? " item" : " items") + " could not be checked.";
    return r;
}

// What an item's row says about its update: the Install button when one is available, the progress, or what was done. `id` is
// empty for Cubays itself. Nothing for an item that was not checked.
void addUpdate(Surface& S, skinui::Page& p, const std::string& id)
{
    if (!updatesAvailable()) return;
    CuUpdateItem it = updateItemOf(id);
    const std::string v = it.version && *it.version ? it.version : "";
    switch (it.state) {
    case CU_UPDATE_AVAILABLE: {
        p.gap().heading(tr("有可用更新：v", "Update available: v") + v);
        if (it.error && *it.error)
            p.note((it.canInstall ? std::string(tr("上次安装失败：", "The last attempt failed: ")) : std::string(tr("不能安装：", "It cannot be installed here: "))) + it.error);
        if (it.canInstall) {
            const std::string name = "update." + (id.empty() ? std::string("core") : id);
            value(S, name, Kind::UpdateInstall, id);
            p.buttons({ { name, tr("安装更新", "Install Update"), "importIcon",
                          id.empty() ? tr("下载并检查新版 Cubays 安装程序，然后启动它（需要管理员权限，并要关闭 Cubase）",
                                          "Download the new Cubays setup, check it, then start it (needs administrator rights, and Cubase closed)")
                                     : tr("下载、校验并安装这个 Mod 的新版本", "Download, check and install the new version of this mod") } });
        }
        break;
    }
    case CU_UPDATE_WORKING:
        p.gap().heading(tr("正在更新到 v", "Updating to v") + v + tr("…", "…"));
        break;
    case CU_UPDATE_INSTALLED:
        p.gap().heading(tr("已更新到 v", "Updated to v") + v + tr("。", "."));
        if (it.restart) p.note(tr("重启 Cubase 后加载新版本。", "Restart Cubase to load the new version."));
        break;
    case CU_UPDATE_SETUP_STARTED:        // the core: only started, the user may still cancel it
        p.gap().heading(tr("安装程序已启动", "Setup started"));
        p.note(tr("按它的提示完成安装（它会要求先关闭 Cubase），然后重新启动 Cubase。如果你取消了安装，点“检查更新”即可再次安装。",
                  "Finish it as it asks (it needs Cubase closed), then start Cubase again. If you cancelled it, Check for updates offers the update again."));
        break;
    case CU_UPDATE_STAGED:                // the automatic install: downloaded and checked, goes in at the next start
        p.gap().heading(tr("已下载更新：v", "Update downloaded: v") + v);
        p.note(tr("它会在下次启动 Cubase 时安装，不会在运行中替换。", "It installs the next time Cubase starts; nothing is replaced while it runs."));
        break;
    case CU_UPDATE_UP_TO_DATE:
        p.hint(tr("已是最新版本", "Up to date"));
        break;
    default:
        break;
    }
}

// Ranged int value for a choice row (created once per surface), moved to `current`; 0 when the control cannot be made.
int choiceValue(Surface& S, const std::string& name, Kind kind, int count, int current)
{
    int tag = tagOf(S, name);
    if (!tag) {
        tag = S.nextTag++;
        if (api()->valueAddInt(S.ctrl, tag, name.c_str(), 0, count - 1) != 0) {
            UI_LOGW("mods page: value %s not added", name.c_str());
            return 0;
        }
        S.tagOf[name] = tag;
        S.slots[tag] = { kind, "", name };
    }
    setNumber(S, tag, current);
    return tag;
}

// Settings > Mods > Cubays: when and what the automatic check does (mode, target, frequency) and the download mirrors. The target
// shows only for the install mode and the frequency only while the check is on, each as one exposure per element.
void addUpdateSettings(Surface& S, skinui::Page& p)
{
    if (!updateSettingsAvailable()) return;
    const int mode = api()->updateMode();
    value(S, "upd.check", Kind::Shown);
    value(S, "upd.install", Kind::Shown);
    set(S, tagOf(S, "upd.check"), mode != CU_UPDATE_MODE_OFF ? 1 : 0);
    set(S, tagOf(S, "upd.install"), mode == CU_UPDATE_MODE_INSTALL ? 1 : 0);
    if (choiceValue(S, "cubays.updMode", Kind::UpdateMode, 3, mode))
        p.choice("cubays.updMode", tr("自动更新", "Automatic updates"),
                 std::vector<std::string>{ tr("关闭", "Off"), tr("仅通知", "Notify only"), tr("自动安装", "Install") },
                 tr("关闭：不自动检查。仅通知：检查并告诉你有什么新版本。自动安装：新的 Mod 版本在后台下载，下次启动 Cubase 时安装；Cubays 本身只会通知你。",
                    "Off: no automatic check. Notify only: checks and tells you what is new. Install: new mod versions download in the background and go in the next time Cubase starts; Cubays itself is only ever notified."));
    p.beginShow("upd.install").note(tr("自动安装只处理 Mod，并且只在 Cubase 启动时、任何 Mod 加载之前进行。Cubays 本身需要管理员权限和重启，所以只通知。",
                                       "Install covers mods only, and only at Cubase start, before any mod loads. Cubays itself needs administrator rights and a restart, so it is only notified.")).endShow();
    if (choiceValue(S, "cubays.updTarget", Kind::UpdateTarget, 2, api()->updateTarget()))
        p.beginShow("upd.install").choice("cubays.updTarget", tr("自动安装哪些", "Install which updates"),
                                          std::vector<std::string>{ tr("最新版本", "Latest"), tr("仅修复版本", "Fixes only") },
                                          tr("最新版本：任何更新的版本。仅修复版本：只装当前主版本.次版本内的修订版（1.2.0 到 1.2.1）；更新的次版本或主版本只通知。",
                                             "Latest: any newer version. Fixes only: only patch releases inside the installed major.minor (1.2.0 to 1.2.1); a newer minor or major is only notified."))
         .endShow();
    if (choiceValue(S, "cubays.updFrequency", Kind::UpdateFrequency, 3, api()->updateFrequency()))
        p.beginShow("upd.check").choice("cubays.updFrequency", tr("检查频率", "Check"),
                                        std::vector<std::string>{ tr("每次启动", "Every start"), tr("每天", "Daily"), tr("每周", "Weekly") },
                                        tr("Cubase 启动约 20 秒后在后台检查；结果会在右下角短暂显示。",
                                           "Runs in the background about 20 seconds after Cubase starts; the answer shows for a few seconds at the lower right."))
         .endShow();
    // Download mirrors: the text as stored; a change is stored at once (the field is not rebuilt around the user's typing).
    if (CU_UI_API_HAS(api(), valueSetText) && api()->valueSetText) {
        const std::string name = "cubays.mirrors";
        value(S, name, Kind::Mirrors);
        const int tag = tagOf(S, name);
        const char* stored = api()->downloadMirrors();
        if (tag && text(S, tag) != (stored ? stored : "")) {
            S.syncing = true;
            api()->valueSetText(S.ctrl, tag, stored ? stored : "");
            S.syncing = false;
        }
        p.textEntry(name, tr("下载镜像", "Download mirrors"),
                    tr("下载 Mod 或 Cubays 的网址前缀，一行一个（这个输入框是单行，用空格分隔）。", "URL prefixes for downloads, one per line (this field is one line: separate them with spaces)."),
                    "https://mirror.example/")
         .note(tr("填了镜像时，下载地址会变成“镜像前缀 + 原来的 GitHub 地址”，按顺序尝试，最后才直连 GitHub。发布信息和校验文件先直连 GitHub，只有它连不上时才走镜像。"
                  "GitHub 无法访问时，镜像提供的内容就只能信任镜像本身，包括校验文件。默认不使用任何镜像。",
                  "With a mirror set, a download address becomes the prefix plus the original GitHub address; they are tried in order, then GitHub directly. Release data and the checksum file come from GitHub first, and from a mirror only when GitHub cannot be reached. "
                  "A mirror is trusted for what it serves when GitHub itself is unreachable, the checksum file included. No mirror is used by default."));
    }
}

// Under the Cubays settings above (Mods tab, automatic updates, install target, frequency, download mirrors).
void addRestoreCubays(Surface& S, skinui::Page& p)
{
    if (restoreAvailable()) addRestore(S, p, Kind::RestoreCubays, "", api()->cubaysSettingsAtDefault() == 0);
}

// A mod's own "Auto update" switch (on unless the user turned it off, or downgraded the mod by hand): the install mode only updates a
// mod whose switch is on, the others are only named in the notice. Only a mod with a repo has updates to switch.
void addAutoUpdate(Surface& S, skinui::Page& p, const std::string& id)
{
    if (id.empty() || !modAutoUpdateAvailable()) return;
    CuVersionList list{};
    if (!api()->versionList(id.c_str(), &list) || list.state == CU_VERSIONS_UNAVAILABLE) return;
    const std::string name = "autoupd." + id;
    value(S, name, Kind::ModAutoUpdate, id);
    set(S, tagOf(S, name), api()->modAutoUpdate(id.c_str()) ? 1 : 0);
    p.gap().toggle(name, tr("自动更新", "Auto update"),
                   tr("开：Cubays 设为“自动安装”时，这个 Mod 的新版本会在后台下载，下次启动 Cubase 时安装。关：只通知，不自动安装。手动降级会关闭它。",
                      "On: when Cubays is set to install automatically, new versions of this mod download in the background and install the next time Cubase starts. Off: it is only announced. A manual downgrade turns it off."));
}

// "Choose version" under an item (the core's section or a mod's row): the repo's releases, newest first. A version that needs a newer
// Cubays shows as a dim line, the installed one as a dim line, the others as a button (Install, or Downgrade for an older one: the
// core asks before it installs that). The list is fetched when the button is pressed, never before.
void addVersions(Surface& S, skinui::Page& p, const std::string& id)
{
    if (!updateSettingsAvailable()) return;
    const char* mid = id.empty() ? nullptr : id.c_str();
    CuVersionList list{};
    if (!api()->versionList(mid, &list) || list.state == CU_VERSIONS_UNAVAILABLE) return;
    const std::string key = id.empty() ? std::string("core") : id;
    auto pushButton = [&](const std::string& name, Kind kind, const std::string& caption, const std::string& tip, const char* icon = "") {
        value(S, name, kind, id);
        p.buttons({ { name, caption, icon, tip } });
    };
    p.gap();
    switch (list.state) {
    case CU_VERSIONS_LOADING:
        p.hint(tr("正在读取版本列表…", "Loading the versions…"));
        break;
    case CU_VERSIONS_FAILED:
        p.note(std::string(tr("无法读取版本列表：", "Could not load the versions: ")) + (list.error ? list.error : ""));
        pushButton("verload." + key, Kind::VersionsLoad, tr("重试", "Try Again"), tr("再读取一次版本列表", "Load the version list again"), "refreshIcon");
        break;
    case CU_VERSIONS_READY: {
        p.heading(tr("选择版本", "Choose version"));
        if (list.count == 0) p.hint(tr("没有可选的版本。", "No versions to choose from."));
        for (int i = 0; i < list.count; ++i) {
            CuVersionChoice c{};
            if (!api()->versionAt(mid, i, &c) || !c.version) continue;
            const std::string v = c.version;
            if (c.relation == 0) {
                p.hint("v" + v + tr("  ·  当前版本", "  ·  installed"));
            } else if (c.why == CU_VERSION_NEEDS_NEWER_CORE) {
                p.hint("v" + v + tr("  ·  需要 Cubays ", "  ·  needs Cubays ") + (c.minCubays ? c.minCubays : "") + tr(" 或更新版本", " or newer"));
            } else if (c.why != CU_VERSION_OK) {
                p.hint("v" + v + tr("  ·  没有可安装的包", "  ·  no package to install"));
            } else {
                const std::string name = "ver." + key + "." + std::to_string(i);
                const bool older = c.relation < 0;
                pushButton(name, Kind::VersionInstall,
                           (older ? std::string(tr("降级到 v", "Downgrade to v")) : std::string(tr("安装 v", "Install v"))) + v,
                           older ? tr("安装这个较旧的版本（先询问；新版本保存的设置它可能无法识别）", "Install this older version (asks first; settings saved by the newer version may not be understood)")
                                 : tr("下载、校验并安装这个版本", "Download, check and install this version"));
                S.slots[tagOf(S, name)].version = v;
            }
        }
        pushButton("verhide." + key, Kind::VersionsHide, tr("收起版本列表", "Hide versions"), tr("收起这个列表", "Hide this list"));
        break;
    }
    default:
        pushButton("verload." + key, Kind::VersionsLoad, tr("选择版本…", "Choose version…"),
                   id.empty() ? tr("列出 Cubays 已发布的版本，可以改装另一个版本（包括较旧的）", "List the released versions of Cubays and install another one, an older one included")
                              : tr("列出这个 Mod 已发布的版本，可以改装另一个版本（包括较旧的）", "List the released versions of this mod and install another one, an older one included"),
                   "importIcon");
        break;
    }
}

// The latest installed versions a changelog shows before "Show all versions" (the versions of an available update are always
// shown). Every line of it is a view of the page, and Cubase measures the text of each: a history of 60 versions (the core's) is
// about 190 lines, three are 15 to 30. Three is what the last updates changed, which is what one looks for.
constexpr int kChangelogVersions = 3;

// "Changelog" under an item: a switch that shows what changed in each version, newest first; the versions of an available update
// are on top and marked as not installed. The core hands over the lines (uiapi.h changelog); each is its own exposure, as the
// page's other shown-by-value lines. The lines are on the page only while the switch is on (switching it rebuilds the page:
// refresh), so a page costs nothing for the changelogs nobody opened. Only the latest kChangelogVersions installed
// versions are on it until the user asks for all of them (Show all versions: a page rebuild), so it does not grow with the history.
void addChangelog(Surface& S, skinui::Page& p, const std::string& id)
{
    if (!updatesAvailable()) return;
    const std::string key = id.empty() ? std::string("core") : id;
    const std::string name = "cl." + key;
    const int tag = value(S, name, Kind::Changelog, id);
    p.gap().toggle(name, tr("更新日志", "Changelog"), tr("显示每个版本的改动", "Show what changed in each version"));
    if (!tag || host()->valueGetBool(S.ctrl, tag) == 0) return;
    const char* raw = api()->changelog(id.empty() ? nullptr : id.c_str());
    const std::string text = raw ? raw : "";
    if (text.empty()) {
        p.beginShow(name).hint(tr("这个版本没有附带更新日志。", "No changelog came with this version.")).endShow();
        return;
    }
    struct Section {
        char kind = 0;                                    // V installed version, N not installed
        std::string title;
        std::vector<std::pair<char, std::string>> rows;   // G group, I entry, T text
    };
    std::vector<Section> sections;
    int installed = 0;
    for (size_t pos = 0; pos < text.size();) {
        size_t e = text.find('\n', pos);
        if (e == std::string::npos) e = text.size();
        if (e > pos) {
            const char kind = text[pos];
            std::string line = text.substr(pos + 1, e - pos - 1);
            if (kind == 'V' || kind == 'N') {
                sections.push_back({ kind, std::move(line), {} });
                if (kind == 'V') ++installed;
            } else if (!sections.empty()) {
                sections.back().rows.emplace_back(kind, std::move(line));
            }
        }
        pos = e + 1;
    }
    const bool all = S.changelogAll.count(id) != 0;
    // The button is above the versions, where the reader's eyes already are.
    if (installed > kChangelogVersions) {
        const std::string more = "clmore." + key;
        value(S, more, Kind::ChangelogMore, id);
        const int hidden = installed - kChangelogVersions;
        const std::string title = all ? std::string(tr("只显示最近的版本", "Show only the latest versions"))
                                      : (zh() ? "显示全部版本（还有 " + std::to_string(hidden) + " 个）"
                                              : "Show all versions (" + std::to_string(hidden) + " more)");
        p.beginShow(name).buttons({ { more, title, "", tr("展开或收起较早的版本", "Show or hide the earlier versions") } }).endShow();
        p.beginShow(name).gap(0.25f).endShow();
    }
    int shownInstalled = 0;
    bool first = true;
    for (const Section& s : sections) {
        if (s.kind == 'V' && !all && shownInstalled >= kChangelogVersions) continue;
        if (s.kind == 'V') ++shownInstalled;
        if (!first) p.beginShow(name).gap(0.25f).endShow();
        first = false;
        p.beginShow(name).heading(s.kind == 'N' ? s.title + tr("  ·  未安装", "  ·  not installed") : s.title).endShow();
        for (const auto& [kind, line] : s.rows) {
            if (kind == 'G') p.beginShow(name).label(line).endShow();
            else if (kind == 'I') p.beginShow(name).note("· " + line).endShow();
            else p.beginShow(name).note(line).endShow();
        }
    }
}

void runCommand(const std::string& id)
{
    if (id == "install") api()->installFromDialog();
    else if (id == "folder") api()->openModsFolder();
    else if (id == "log") api()->openLog();
    else if (id == "updates" && updatesAvailable()) api()->checkForUpdates();
}

void onValue(void* user, CuController, int tag)
{
    Surface& S = *static_cast<Surface*>(user);
    if (S.syncing) return;
    auto it = S.slots.find(tag);
    if (it == S.slots.end()) return;
    Slot s = it->second;
    if (s.kind == Kind::Search) {
        if (diagLog()) UI_LOGI("mods page: %s changed", s.name.c_str());     // not what was typed
        applySearch(S, listMods());
        return;
    }
    if (s.kind == Kind::Setting) {
        applySetting(S, tag);
        return;
    }
    if (s.kind == Kind::Mirrors) {                        // text: stored as typed (the core cuts it and reads the addresses out of it)
        if (updateSettingsAvailable()) api()->setDownloadMirrors(text(S, tag).c_str());
        updateRestoreCubays();
        return;
    }
    if (s.kind == Kind::Scroll) return;                   // the page's scroll view moving its position value
    int v = host()->valueGetBool(S.ctrl, tag);
    if (diagLog()) UI_LOGI("mods page: %s -> %d", s.name.c_str(), v);   // user input reached the controller
    switch (s.kind) {
    case Kind::ModEnabled:
        api()->setModEnabled(s.id.c_str(), v);           // queued by the loader; sync follows
        break;
    case Kind::ModZone:
        if (CU_UI_API_HAS(api(), setModZone) && api()->setModZone) {
            auto zc = S.zoneChoices.find(tag);
            uint32_t z = zc != S.zoneChoices.end() ? zone::locationZone(zc->second, api()->valueGetInt(S.ctrl, tag))
                                                   : (v ? CU_ZONE_RIGHT : CU_ZONE_LOWER);
            if (z) api()->setModZone(s.id.c_str(), z);
        }
        break;
    case Kind::ModReload:
    case Kind::Command:
        if (!v) return;                                  // the release half of a push
        // A switched-off mod has nothing to reload (the button stays so the row's
        // layout does not depend on the power state).
        if (s.kind == Kind::ModReload && host()->valueGetBool(S.ctrl, tagOf(S, "mod." + s.id)))
            api()->reloadMod(s.id.c_str());
        // The rest after this callback: a push switch is reset outside its own change.
        ui::post([&S, tag, s] {
            if (s.kind == Kind::Command) runCommand(s.id);
            set(S, tag, 0);
        });
        break;
    case Kind::ClearThis:
    case Kind::ClearAll:
        if (!v) return;                                  // the release half of a push
        ui::post([&S, tag, s] {                          // outside this callback: the question box is modal
            set(S, tag, 0);
            askClear(S, s.id, s.kind == Kind::ClearAll);
        });
        break;
    case Kind::RestoreMod:
    case Kind::RestoreCubays:
        if (!v) return;                                  // the release half of a push
        ui::post([&S, tag, s] {                          // outside this callback: the question box is modal
            set(S, tag, 0);
            askRestore(s.kind == Kind::RestoreCubays, s.id);
        });
        break;
    case Kind::Uninstall:
        if (!v) return;                                  // the release half of a push
        ui::post([&S, tag, s] {                          // outside this callback: the boxes are modal, the mod unloads
            set(S, tag, 0);
            askUninstall(s.id);
        });
        break;
    case Kind::ModsTab:
        if (CU_UI_API_HAS(api(), setModsTabZone) && api()->setModsTabZone)
            api()->setModsTabZone(api()->valueGetInt(S.ctrl, tag) == 0 ? CU_ZONE_LOWER : 0);   // queued by the loader
        break;
    case Kind::UpdateInstall:
        if (!v) return;                                  // the release half of a push
        ui::post([&S, tag, s] {                          // the core downloads, installs: outside this callback
            set(S, tag, 0);
            api()->installUpdate(s.id.empty() ? nullptr : s.id.c_str());
        });
        break;
    case Kind::UpdateMode:
        if (updateSettingsAvailable()) api()->setUpdateMode(api()->valueGetInt(S.ctrl, tag));          // queued by the loader
        break;
    case Kind::UpdateTarget:
        if (updateSettingsAvailable()) api()->setUpdateTarget(api()->valueGetInt(S.ctrl, tag));
        break;
    case Kind::UpdateFrequency:
        if (updateSettingsAvailable()) api()->setUpdateFrequency(api()->valueGetInt(S.ctrl, tag));
        break;
    case Kind::ModAutoUpdate:
        if (modAutoUpdateAvailable()) api()->setModAutoUpdate(s.id.c_str(), v);         // queued by the loader
        break;
    case Kind::VersionsLoad:
        if (!v) return;                                  // the release half of a push
        ui::post([&S, tag, s] {                          // the core fetches the list on its worker: outside this callback
            set(S, tag, 0);
            if (updateSettingsAvailable()) api()->loadVersions(s.id.empty() ? nullptr : s.id.c_str());
        });
        break;
    case Kind::VersionsHide:
        if (!v) return;
        ui::post([&S, tag, s] {
            set(S, tag, 0);
            if (updateSettingsAvailable()) api()->hideVersions(s.id.empty() ? nullptr : s.id.c_str());
        });
        break;
    case Kind::VersionInstall:
        if (!v) return;
        ui::post([&S, tag, s] {                          // the core downloads and installs, and asks first for an older version
            set(S, tag, 0);
            if (updateSettingsAvailable() && !s.version.empty()) api()->installVersion(s.id.empty() ? nullptr : s.id.c_str(), s.version.c_str());
        });
        break;
    case Kind::Mirrors:
        break;
    case Kind::Search:
    case Kind::Display:
    case Kind::Shown:
        break;
    case Kind::Changelog: {
        // The lines come with the switch and go with it (the long history too): the page is rebuilt, outside this callback.
        if (!v) S.changelogAll.erase(s.id);
        const std::string what = std::string("changelog of ") + (s.id.empty() ? "core" : s.id) + (v ? " on" : " off");
        ui::post([&S, what] { refresh(S, what.c_str()); });
        break;
    }
    case Kind::Intro:
        if (!v) return;                                  // the release half of a push
        ui::post([&S, tag, s] {                          // the system opens a browser: outside this callback
            set(S, tag, 0);
            openIntro(s.id);
        });
        break;
    case Kind::ChangelogMore:
        if (!v) return;                                  // the release half of a push
        ui::post([&S, tag, s] {                          // the page is rebuilt outside this callback
            set(S, tag, 0);
            const bool all = S.changelogAll.erase(s.id) == 0;
            if (all) S.changelogAll.insert(s.id);
            refresh(S, (std::string(all ? "show all versions of " : "show the latest versions of ") + (s.id.empty() ? "core" : s.id)).c_str());
        });
        break;
    case Kind::Open:
    case Kind::Demo:
    case Kind::Setting:
    case Kind::Scroll:
        break;
    }
}

// Not tied to m.loaded: the power switch must not change the page's layout, or every
// switch would mark the open page as out of date (see sync()).
bool canReload(const Mod& m) { return m.compatible && m.hasDll && m.hotReload && !m.usesHooks; }

std::string statusLine(const Mod& m)
{
    if (m.uninstallPending)
        return tr("已卸载：它会一直运行到 Cubase 重启，之后删除它的文件。",
                  "Uninstalled: it keeps running until Cubase restarts, then its files are deleted.");
    if (!m.compatible) return tr("这个 Mod 不是为当前 Cubase 版本制作的。", "Not made for this Cubase version.");
    if (!m.crashed.empty())    // the crash sentinel found it running when Cubase ended (the loader's guard prompt)
        return tr("Cubase 意外结束时它正在运行（", "It was running when Cubase ended unexpectedly (") + m.crashed +
               tr("），所以它保持关闭。打开它的开关即可再运行。", "), so it stays off. Switch it on to run it again.");
    if (m.enabled && safeMode())
        return tr("安全模式：本次没有启动。", "Safe mode: not started this session.");
    std::string restart;       // same state as the "Restart needed" notice
    if (m.restartNeeded)
        restart = tr("它的文件在磁盘上有改动，但它不能热重载：重启 Cubase 后才会生效。",
                     "Its files changed on disk and it cannot hot-reload: restart Cubase to apply the change.");
    if (m.faulted == 2) {      // R4: stopped after a Cubase fault in its nested loop - Cubase's fault, unstable mode on
        std::string s = tr("它打开对话框期间 Cubase 内部出错（不是这个 Mod 的问题），因为它的回调被提前中断，本次已停止调用它；Cubase 已进入不稳定状态：保存会另存为项目的新版本。请保存，然后重启 Cubase。详情：",
                           "A fault happened inside Cubase while it had a dialog open (Cubase's own fault, not this mod's). It was stopped for this session because its callback was cut short; Cubase was put into its unstable mode: saving makes a new version of the project. Save, then restart Cubase. Details: ");
        s += modtext::localizeModError(m.error, zh());
        if (!restart.empty()) s += " " + restart;
        return s;
    }
    if (m.faulted == 3) {      // N10: nested Cubase fault on a build without unstable-mode signatures (passed on)
        std::string s = tr("它打开对话框期间 Cubase 内部出错（不是这个 Mod 的问题），因为它的回调被提前中断，本次已停止调用它；当前 Cubase 版本无法启用不稳定状态，该错误已继续向上传递。详情：",
                           "A fault happened inside Cubase while it had a dialog open (Cubase's own fault, not this mod's). It was stopped for this session because its callback was cut short; Cubase's unstable mode is not available in this build, so the fault was passed on. Details: ");
        s += modtext::localizeModError(m.error, zh());
        if (!restart.empty()) s += " " + restart;
        return s;
    }
    if (m.faulted == 4) {      // N4: stopped after a Cubays core fault cut its callback short - Cubays' fault, not the mod's
        std::string s = tr("该 Mod 回调运行期间 Cubays 核心内部出错（不是这个 Mod 的问题），因为它的回调被提前中断，本次已停止调用它。详情：",
                           "A fault happened inside Cubays core while this mod's callback was running (Cubays' fault, not this mod's). It was stopped for this session because its callback was cut short. Details: ");
        s += modtext::localizeModError(m.error, zh());
        if (!restart.empty()) s += " " + restart;
        return s;
    }
    if (m.faulted) {           // first: the reason must not be hidden by the restart notice
        // Hooks or patches stay in Cubase after its fault, so the loader put Cubase into its unstable mode.
        std::string s = m.usesHooks
            ? tr("它运行时崩溃，已被停止。它挂钩或修补了 Cubase 的代码，所以 Cubase 已进入不稳定状态：保存会另存为项目的新版本。请保存，然后重启 Cubase。原因：",
                 "It crashed and was stopped. It hooks or patches Cubase code, so Cubase was put into its unstable mode: saving makes a new version of the project. Save, then restart Cubase. Reason: ")
            : canReload(m)
            ? tr("它运行时崩溃，已被停止，Cubase 照常运行。重新加载它或重启 Cubase 后才会再运行。原因：",
                 "It crashed and was stopped; Cubase kept running. Reload it or restart Cubase to run it again. Reason: ")
            : tr("它运行时崩溃，已被停止，Cubase 照常运行。它不能热重载，重启 Cubase 后才会再运行。原因：",
                 "It crashed and was stopped; Cubase kept running. It cannot hot-reload: restart Cubase to run it again. Reason: ");
        s += modtext::localizeModError(m.error, zh());
        if (!restart.empty()) s += " " + restart;
        return s;
    }
    if (!restart.empty()) return restart;
    if (!m.error.empty()) return modtext::localizeModError(m.error, zh());
    if (!m.hasDll) return {};
    // Why there is no reload button.
    if (m.usesHooks)
        return tr("它挂钩或修补了 Cubase 的代码，运行中卸载不安全，所以不能热重载；修改后重启 Cubase 生效。",
                  "It hooks or patches Cubase code, which cannot be unloaded safely while running: changes apply after a Cubase restart.");
    if (!m.hotReload)
        return tr("作者关闭了热重载；修改后重启 Cubase 生效。", "Its author turned hot reload off: changes apply after a Cubase restart.");
    return {};
}

skinui::Page build(Surface& S, const std::vector<Mod>& mods)
{
    using skinui::Button;
    skinui::Page p;

    // Cubays' own settings: where its Mods tab shows (core 0.20.0), the automatic update check, its update and its changelog
    // (core 1.0.0). Settings > Mods is always there.
    bool cubaysOpen = false;
    auto openCubays = [&] {
        if (!cubaysOpen) p.section("Cubays");
        cubaysOpen = true;
    };
    if (CU_UI_API_HAS(api(), setModsTabZone) && api()->setModsTabZone && CU_UI_API_HAS(api(), valueSetInt)) {
        const std::string name = "cubays.modsTab";
        int tag = tagOf(S, name);
        if (!tag) {
            tag = S.nextTag++;
            if (api()->valueAddInt(S.ctrl, tag, name.c_str(), 0, 1) != 0) {
                UI_LOGW("mods page: value %s not added", name.c_str());
                tag = 0;
            } else {
                S.tagOf[name] = tag;
                S.slots[tag] = { Kind::ModsTab, "", name };
            }
        }
        if (tag) {
            setNumber(S, tag, api()->modsTabZone() ? 0 : 1);
            openCubays();
            p.choice(name, tr("Mods 标签", "Mods tab"),
                     std::vector<std::string>{ tr("下方区域", "Lower Zone"), tr("隐藏", "Hidden") },
                     tr("Cubays 自己的 Mods 标签显示的位置。设置 > Mods 始终可用。",
                        "Where Cubays' own Mods tab shows. Settings > Mods is always there."));
        }
    }
    if (updatesAvailable()) {
        openCubays();
        addUpdateSettings(S, p);
        addRestoreCubays(S, p);
        addUpdate(S, p, "");
        addVersions(S, p, "");
        addChangelog(S, p, "");
    } else if (cubaysOpen) {
        addRestoreCubays(S, p);
    }

    // Overview + actions
    std::string coreVer = coreVersionText();
    std::string info = (coreVer.empty() ? std::string() : "Cubays " + coreVer + "  ·  ") +
                       "Cubase " + (host()->hostVersion ? host()->hostVersion : "?") + "  ·  " +
                       (api()->internalsReady() ? tr("核心接口正常", "core internals OK") : tr("部分核心接口缺失", "core internals missing"));
    p.section(tr("概览", "Overview"))
     .label(info)
     .note(tr("热重载已开启：重新编译或替换 Mod 的文件，它会自动重新加载。",
              "Hot reload is on: rebuild or replace a mod's files and it reloads by itself."))
     .gap();
    if (coreRestartPending())   // same state as the "Restart needed" notice
        p.heading(tr("Cubays 已更新：重启 Cubase 后使用新版本。", "Cubays was updated: restart Cubase to use the new version."))
         .gap();
    if (int safe = safeMode()) {   // no mod runs this session
        const char* why = safe == 1 ? tr("启动时按住了 Shift+C", "Shift+C was held at start")
                        : safe == 2 ? tr("用“Cubase (Cubays safe mode)”快捷方式或 CUBAYS_SAFE=1 启动", "started with the \"Cubase (Cubays safe mode)\" shortcut or CUBAYS_SAFE=1")
                        : safe == 3 ? tr("Cubase 上次没有正常关闭，启动时选择了不带 Mod 启动", "Cubase did not close normally last time and \"Start without mods\" was chosen")
                                    : tr("Cubase 连续两次没有正常关闭", "Cubase did not close normally twice in a row");
        p.heading(tr("Cubays 安全模式：本次不运行任何 Mod。", "Cubays safe mode: no mod runs this session."))
         .note(tr("原因：", "Why: ") + std::string(why) + tr("。正常重启 Cubase 后它们会再运行。", ". Restart Cubase normally to run them again."))
         .gap();
    }
    std::string offAfterCrash;     // the loader's "crashed" list
    for (auto& m : mods)
        if (!m.crashed.empty()) offAfterCrash += (offAfterCrash.empty() ? "" : tr("、", ", ")) + (m.name.empty() ? m.id : m.name);
    if (!offAfterCrash.empty())
        p.heading(tr("Cubase 意外结束后保持关闭的 Mod：", "Off after Cubase ended unexpectedly: ") + offAfterCrash)
         .note(tr("Cubase 结束时它们正在运行。在下面打开它们的开关即可再运行。", "They were running when Cubase ended. Switch them on below to run them again."))
         .gap();
    std::string coreFault = CU_UI_API_HAS(api(), coreFault) ? api()->coreFault() : "";
    if (!coreFault.empty())     // the core took a fault in its own frame and runs on without it
        p.heading(tr("Cubays 自身出错，跳过了出错的那一步继续运行，部分功能可能失效；重启 Cubase 可恢复。",
                     "Cubays hit a fault in its own code and runs on without that step; some features may not work. Restart Cubase to recover."))
         .note(tr("原因：", "Reason: ") + coreFault)
         .gap();
    p.buttons({ { "cmd.install", tr("安装 .zip…", "Install .zip…"), "importIcon", tr("从 .zip 安装 Mod", "Install a mod from a .zip file") },
                { "cmd.folder", tr("Mods 文件夹", "Mods Folder"), "openFolderIcon", tr("在资源管理器中打开", "Open in Explorer") },
                { "cmd.log", tr("日志", "Log"), "documentIcon", tr("打开日志文件", "Open the log file") },
                { "cmd.updates", tr("检查更新", "Check for updates"), "refreshIcon",
                  tr("到 GitHub 检查 Cubays 和各个 Mod 有没有新版本", "Look on GitHub for a newer version of Cubays and of each mod") } });
    value(S, "cmd.install", Kind::Command, "install");
    value(S, "cmd.folder", Kind::Command, "folder");
    value(S, "cmd.log", Kind::Command, "log");
    value(S, "cmd.updates", Kind::Command, "updates");
    if (std::string st = updateStatusLine(); !st.empty()) p.gap().note(st);

    // Installed: search field, live filtered count, then one collapsed row per mod so the list stays
    // short however many are installed.
    std::string installed = mods.empty()
        ? tr("已安装的 Mod (0)", "Installed Mods (0)")
        : tr("已安装的 Mod", "Installed Mods");
    p.section(installed);
    // Cubase keeps the page it built until Settings closes (switching categories
    // reuses it), so rows and texts can go out of date; switches stay live.
    value(S, "mods.stale", Kind::Shown);
    p.beginShow("mods.stale")
     .heading(tr("Mod 列表有变化，关掉设置再打开即可看到。", "The mod list changed: reopen Settings to see it."))
     .endShow();
    if (mods.empty()) {
        p.note(tr("还没有安装 Mod。点“安装 .zip…”，或把 Mod 文件夹放进“Mods 文件夹”。",
                  "No mods installed. Use \"Install .zip…\" or put a mod folder into the Mods Folder."));
    } else {
        value(S, "mods.search", Kind::Search);
        value(S, "mods.none", Kind::Shown);
        const char* searchHint = tr("按名称、作者、ID 或说明搜索", "Search by name, author, id or description");
        p.search("mods.search", searchHint, searchHint);
        if (CU_UI_API_HAS(api(), valueSetText) && api()->valueSetText) {
            value(S, "mods.count", Kind::Display);
            p.textDisplay("mods.count", tr("显示", "Showing"));
        }
        p.beginShow("mods.none").hint(tr("没有符合的 Mod", "No matching mods")).endShow();
    }
    // A mod with an update available shows "v1.0.0 → v1.1.0" in its header: the version cell is wider for every row then, so the
    // columns stay aligned.
    bool anyUpdate = false;
    for (auto& m : mods)
        if (updateItemOf(m.id).state == CU_UPDATE_AVAILABLE) anyUpdate = true;
    for (auto& m : mods) {
        // Header: name, author | version, reload (or an empty slot), power. The slot and the
        // fixed version cell keep every column aligned down the list.
        skinui::Page::Header h;
        h.title = m.name.empty() ? m.id : m.name;
        h.subtitle = m.author;
        h.trailing = m.version.empty() ? "" : "v" + m.version;
        const CuUpdateItem upd = updateItemOf(m.id);
        if (upd.state == CU_UPDATE_AVAILABLE && upd.version && *upd.version) h.trailing += std::string(" → v") + upd.version;
        if (anyUpdate) h.trailingUnits = 8;
        if (canReload(m)) {
            h.tools.push_back({ "reload." + m.id, "", "reloadIcon", tr("重新加载", "Reload") });
            value(S, "reload." + m.id, Kind::ModReload, m.id);
        } else {
            h.tools.push_back({});
        }
        Button power{ "mod." + m.id, "", "onOffIcon", tr("启用 / 停用这个 Mod", "Enable / disable this mod") };
        power.onOff = true;
        h.tools.push_back(power);
        set(S, value(S, "mod." + m.id, Kind::ModEnabled, m.id), m.enabled ? 1 : 0);
        value(S, "show." + m.id, Kind::Shown, m.id);
        value(S, "open." + m.id, Kind::Open, m.id);    // kept while this build runs: reopening Settings keeps rows open
        h.openValue = "open." + m.id;

        p.expandRow(h, false, "show." + m.id);
        if (!m.description.empty()) p.note(m.description);
        addUpdate(S, p, m.id);
        addAutoUpdate(S, p, m.id);
        if (zone::zoneCount(m.supportedZones) > 1 && CU_UI_API_HAS(api(), setModZone) && api()->setModZone &&
            CU_UI_API_HAS(api(), valueSetInt)) {
            // One value per set of zones (a ranged value keeps its range): the choices are the zones the mod
            // declared, in zone order.
            uint32_t sup = m.supportedZones & zone::kAllZones;
            std::string name = "zone." + m.id + "." + std::to_string(sup);
            int ztag = tagOf(S, name);
            if (!ztag) {
                ztag = S.nextTag++;
                if (api()->valueAddInt(S.ctrl, ztag, name.c_str(), 0, zone::zoneCount(sup) - 1) != 0) {
                    UI_LOGW("mods page: value %s not added", name.c_str());
                    ztag = 0;
                } else {
                    S.tagOf[name] = ztag;
                    S.slots[ztag] = { Kind::ModZone, m.id, name };
                    S.zoneChoices[ztag] = sup;
                }
            }
            if (ztag) {
                setNumber(S, ztag, std::max(0, zone::locationIndex(sup, m.activeZone)));
                std::vector<std::string> opts;
                for (uint32_t z : zone::kZoneOrder) {
                    if (!(sup & z)) continue;
                    opts.push_back(z == CU_ZONE_LOWER ? tr("下方区域", "Lower Zone")
                                 : z == CU_ZONE_RIGHT ? tr("右侧区域", "Right Zone")
                                 : z == CU_ZONE_LEFT  ? tr("左侧区域", "Left Zone")
                                                      : tr("通道列", "Channel"));
                }
                p.choice(name, tr("位置", "Location"), opts,
                         tr("选择此 Mod 在 Cubase 中显示的区域", "Choose which Cubase zone hosts this mod"));
            }
        }
        p.hint("ID: " + m.id);
        std::string st = statusLine(m);
        if (!st.empty()) p.note(st);
        addModSettings(S, p, m);
        addProjectData(S, p, m);
        addIntro(S, p, m);
        addChangelog(S, p, m.id);
        addVersions(S, p, m.id);
        addUninstall(S, p, m);
    }
    applySearch(S, mods);

    // Widget catalogue for development: only built in developer mode (style.json "developer": true or CUBAYS_DEV=1).
    if (devMode()) {
        for (const char* d : { "demo.toggle", "demo.bold", "demo.check" })
            value(S, d, Kind::Demo);
        // The button group is made of push switches: reset after each press like the real
        // commands (runCommand ignores the "demo" id).
        for (const char* d : { "demo.a", "demo.b", "demo.c" })
            value(S, d, Kind::Command, "demo");
        p.expandSection(tr("控件样板（开发用）", "Widget Samples (development)"))
         .note(tr("这里把 Mod 界面能用的 Cubase 原生控件各放一个，用来检查外观和点击是否正常。它们不连接任何设置，点了不会改动任何东西。",
                  "One of each native Cubase widget a mod page can use, to check how it looks and that it responds. Nothing here is connected to a setting."))
         .divider()
         .heading(tr("粗体标题 text-title-bold", "Bold title (text-title-bold)"))
         .label(tr("单行文字 text-title", "One-line text (text-title)"))
         .hint(tr("占位提示 text-label", "Placeholder hint (text-label)"))
         .note(tr("多行说明 text-label-block：长文本会自动换行，适合解释一个选项的作用或给出提示。",
                  "Wrapping note (text-label-block): long text wraps, for explaining an option or giving a hint."))
         .divider()
         .toggle("demo.toggle", tr("开关 toggle-switch", "Switch (toggle-switch)"))
         .toggleBold("demo.bold", tr("粗体开关 toggle-switch-bold", "Bold switch (toggle-switch-bold)"))
         .checkBox("demo.check", tr("复选框 check-box", "Check box (check-box)"))
         .gap()
         .buttons({ { "demo.a", tr("按钮组", "Group"), "", "" },
                    { "demo.b", tr("中间", "Middle"), "", "" },
                    { "demo.c", tr("带图标", "With icon"), "plusIcon", "" } });
    }
    return p;
}

// Settings was opened for one mod (Settings::openAt): expand its row and narrow the list to it (the search field shows
// its id, so the user sees why and can clear it). The page may not exist yet (first open in this load): the id waits
// until createView has built the values. Settings > Mods only.
void applyFocus(Surface& S)
{
    if (S.focus.empty() || !S.ctrl) return;
    std::string id = S.focus;
    S.focus.clear();            // used once: a later manual open of Settings shows the whole list
    int search = tagOf(S, "mods.search"), open = tagOf(S, "open." + id);
    if (!search || !open) { UI_LOGW("mods page: %s is not on the page - not shown", id.c_str()); return; }
    if (CU_UI_API_HAS(api(), valueSetText) && api()->valueSetText) {
        S.syncing = true;
        api()->valueSetText(S.ctrl, search, id.c_str());
        S.syncing = false;
    }
    set(S, open, 1);
    applySearch(S, listMods());
    UI_LOGI("mods page: showing %s (from the Mods tab)", id.c_str());
}

void onFocus(void*, const char* modId)
{
    g_settings.focus = modId ? modId : "";
    applyFocus(g_settings);
}

const char* surfaceName(const Surface& S) { return S.id == CU_UI_SURFACE_ZONE ? "zone tab" : "settings"; }

CuView createView(void* user)
{
    Surface& S = *static_cast<Surface*>(user);
    Stopwatch sw;
    if (!S.ctrl) {
        CuControllerClass cls{};
        cls.user = &S;
        cls.onValue = &onValue;
        S.ctrl = host()->controllerCreate(host(), &cls);
        if (!S.ctrl) { UI_LOGE("mods page (%s): no controller", surfaceName(S)); return nullptr; }
    }
    skinui::Page page = build(S, listMods());
    const std::string scroll = scrollValue(S);
    std::string probe = page.xml("page", scroll);
    const double buildMs = sw.ms();
    auto known = g_templates.find(probe);
    bool added = false;
    if (known == g_templates.end()) {
        std::string name = g_prefix + std::to_string(++g_gen);
        if (host()->skinAddXml(page.xml(name, scroll).c_str()) != 0) {
            UI_LOGE("mods page: template %s did not merge", name.c_str());
            return nullptr;
        }
        known = g_templates.emplace(probe, name).first;
        added = true;
    }
    const double templateMs = sw.ms();
    S.lastXml = probe;
    S.lastName = known->second;
    // A page that replaces the shown one starts where that is scrolled to: the position is read now, before the new page's scroll view
    // takes the value over and cuts it to its range. A page opened anew starts at its top, as it always did, and the value says so
    // (it would be cut to the new range, not cleared, and the new view would move to the cut value).
    const bool inPlace = S.keepPlace;
    const bool lead = inPlace && !S.keepTaken;          // the first page of a swap speaks for all of them (a page per window)
    int place = 0;
    if (lead) { S.keepTaken = true; place = scrollPlace(S); }
    else if (!inPlace) setNumber(S, tagOf(S, "mods.scroll"), 0);
    std::vector<int> rows = closeOpenRows(S);
    CuView v = host()->skinCreateView(S.lastName.c_str(), S.ctrl);
    if (!v) {
        UI_LOGE("mods page (%s): template %s did not build", surfaceName(S), S.lastName.c_str());
        for (int tag : rows) set(S, tag, 1);
        return nullptr;
    }
    UI_LOGI("mods page (%s): native view %p from %s - %.1f ms (page %.1f, template %.1f%s, view %.1f; %zu bytes of xml)", surfaceName(S),
            (void*)v, S.lastName.c_str(), sw.ms(), buildMs, templateMs - buildMs, added ? " added" : " reused", sw.ms() - templateMs, probe.size());
    set(S, tagOf(S, "mods.stale"), 0);
    applyFocus(S);
    for (int tag : closeOpenRows(S)) rows.push_back(tag);          // the row applyFocus opened
    if (!rows.empty() || lead)
        ui::post([&S, rows, lead, place, why = S.keepWhy, since = S.keepSince] {   // the loader puts the page in place after this task
            // Open the rows, then let Cubase carry out what that queued (their bodies, the scroll view's new range) now rather
            // than at its next idle, so the page is final before anything is drawn and the scroll position can go back to it.
            for (int tag : rows) set(S, tag, 1);
            if (!rows.empty()) flushViews();
            if (!lead) return;
            scrollTo(S, place);
            UI_LOGI("mods page (%s): %s - page rebuilt in %.1f ms, scrolled back to %d (was %d)", surfaceName(S), why.c_str(), since.ms(),
                    scrollPlace(S), place);
        });
    return v;
}

// The page may be out of date (`why`: the mod list changed, a check came back, the user switched a changelog or Show all versions):
// build() moves the page's switches along and re-applies the search. If the page it would build now differs from the one on screen,
// the loader swaps a fresh one in (createView runs again) and the reader stays where the page was scrolled to, the open rows open;
// only when it cannot does the "reopen Settings" line show. True when a fresh page is on its way (swapped in after the current task).
bool refresh(Surface& S, const char* why)
{
    if (!S.ctrl) return false;
    Stopwatch sw;
    std::string now = build(S, listMods()).xml("page", scrollValue(S));
    if (diagLog()) UI_LOGI("mods page (%s): sync built the page in %.1f ms (%zu bytes of xml)", surfaceName(S), sw.ms(), now.size());
    bool stale = !S.lastXml.empty() && now != S.lastXml;
    bool swapped = false;
    if (stale && S.id == CU_UI_SURFACE_ZONE)
        swapped = CU_UI_API_HAS(api(), refreshPageFor) && api()->refreshPageFor(CU_UI_SURFACE_ZONE);
    else if (stale)
        swapped = CU_UI_API_HAS(api(), refreshSettingsPage) && api()->refreshSettingsPage();
    if (swapped) {
        UI_LOGI("mods page (%s): out of date (%s) - rebuilt in place", surfaceName(S), why);
        stale = false;
        // The page that replaces this one starts where this one is scrolled to (createView). The task queued behind the swap ends
        // that, unless another refresh asked for a swap in between: that one's task ends it. A swap that is already on its way is
        // the same swap (the loader makes one), so asking again keeps it.
        S.keepPlace = true;
        S.keepTaken = false;
        S.keepWhy = why;
        S.keepSince = sw;
        const int arm = ++S.keepArm;
        ui::post([&S, arm] { if (S.keepArm == arm) S.keepPlace = false; });
    }
    if (stale != (host()->valueGetBool(S.ctrl, tagOf(S, "mods.stale")) != 0))
        UI_LOGI("mods page (%s): %s", surfaceName(S), stale ? ("out of date (" + std::string(why) + ") - reopen it").c_str() : "up to date");
    set(S, tagOf(S, "mods.stale"), stale ? 1 : 0);
    return swapped;
}

// The mod list or an update's state changed elsewhere (watcher, install, a check's answer, our own switches).
void sync(void* user)
{
    refresh(*static_cast<Surface*>(user), "mod list changed");
    updateRestoreCubays();                  // a change of Cubays' own settings, or of a mod's by the mod itself (the build above covers a rebuilt page)
    for (auto& m : listMods()) updateRestoreMod(m.id);
}

} // namespace

void start()
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    char tok[32];
    snprintf(tok, sizeof tok, "%llx", (unsigned long long)t.QuadPart);
    g_prefix = std::string(host()->modId) + ".ModsPage." + tok + ".";
    g_surfaces[CU_UI_SURFACE_SETTINGS].id = CU_UI_SURFACE_SETTINGS;
    g_surfaces[CU_UI_SURFACE_ZONE].id = CU_UI_SURFACE_ZONE;
    api()->setSettingsPage(host(), &createView, &sync, &g_settings);
    if (CU_UI_API_HAS(api(), setSettingsFocus) && api()->setSettingsFocus) api()->setSettingsFocus(host(), &onFocus, nullptr);
    // The Mods zone tab (core 0.20.0): the same page with its own controller. An older core shows its canvas there.
    if (CU_UI_API_HAS(api(), setPageProviderFor) && api()->setPageProviderFor)
        api()->setPageProviderFor(host(), CU_UI_SURFACE_ZONE, &createView, &sync, &g_surfaces[CU_UI_SURFACE_ZONE]);
    g_eventToken = host()->subscribe(host(), &onEvent, nullptr);
}

void stop()
{
    if (g_eventToken) host()->unsubscribe(g_eventToken);
    g_eventToken = 0;
    if (CU_UI_API_HAS(api(), setPageProviderFor) && api()->setPageProviderFor)
        api()->setPageProviderFor(host(), CU_UI_SURFACE_ZONE, nullptr, nullptr, nullptr);
    api()->setSettingsPage(host(), nullptr, nullptr, nullptr);
}

} // namespace cucu::modspage
