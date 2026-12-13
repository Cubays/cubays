#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <map>
#include <string>
#include <vector>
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

// A copy of the loader's entry: its strings are only valid until the list changes.
struct Mod {
    std::string id, name, version, author, description, error;
    bool enabled = false, compatible = true, loaded = false, hasDll = false, hotReload = true, usesHooks = false;
    uint32_t supportedZones = 0, activeZone = 0;
    bool restartNeeded = false;     // its files changed on disk and it cannot reload: applies after a Cubase restart
    bool faulted = false;           // a callback crashed: the loader stopped it, error says where
};

// The installed core (or this module) differs from the running one.
bool coreRestartPending()
{
    return CU_UI_API_HAS(api(), restartPending) && api()->restartPending(nullptr) != 0;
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
        m.faulted = CU_UI_API_HAS(api(), modFaulted) && api()->modFaulted(e.id) != 0;
        r.push_back(std::move(m));
    }
    return r;
}

enum class Kind { Command, ModEnabled, ModReload, ModZone, Search, Shown, Open, Demo, Setting, ClearThis, ClearAll };
struct Slot { Kind kind; std::string id; std::string name; };

// What a mod's declared setting needs when its control changes (Kind::Setting slots).
struct SettingSlot {
    std::string modId, key;
    int type = CU_SETTING_BOOL, min = 0, max = 0;
    std::vector<std::string> options;       // choice: stored text per index
};

// One controller per load of this module: every page view binds to it. It is never
// released: open views may still hold it, and the loader makes it inert when this
// build unloads.
CuController g_ctrl = nullptr;
std::map<std::string, int> g_tagOf;         // value name -> tag
std::map<int, Slot> g_slots;                // tag -> meaning
std::map<int, SettingSlot> g_settingSlots;  // tag -> mod setting it edits
std::map<int, uint32_t> g_zoneChoices;      // Location tag -> the zones it lists (zone::locationZone)
std::map<std::string, std::string> g_settingNames;   // setting spec -> value name (keys and ids never reach a binding path)
int g_nextTag = 1;
bool g_syncing = false;                     // our own value writes, not user input
std::string g_lastXml;
std::string g_lastName;
std::string g_prefix;                       // template names: unique for this load (skin names never repeat)
int g_gen = 0;

void set(int tag, int v);

int value(const std::string& name, Kind kind, const std::string& id = {})
{
    auto it = g_tagOf.find(name);
    if (it != g_tagOf.end()) return it->second;
    int tag = g_nextTag++;
    int r = kind == Kind::Search ? host()->valueAddText(g_ctrl, tag, name.c_str())
                                 : host()->valueAdd(g_ctrl, tag, name.c_str());
    if (r != 0) {
        UI_LOGW("mods page: value %s not added", name.c_str());
        return 0;
    }
    g_tagOf[name] = tag;
    g_slots[tag] = { kind, id, name };
    return tag;
}

int tagOf(const std::string& name)
{
    auto it = g_tagOf.find(name);
    return it != g_tagOf.end() ? it->second : 0;
}

std::string text(int tag)
{
    char buf[4096];
    if (!tag || host()->valueGetText(g_ctrl, tag, buf, sizeof buf) < 0) return {};
    return buf;
}

std::string lowerAscii(std::string s)
{
    for (char& c : s) if ((unsigned char)c < 0x80) c = (char)tolower((unsigned char)c);
    return s;
}

// Every word of the query must appear in the mod's name, author, id or description.
bool matches(const Mod& m, const std::string& query)
{
    std::string hay = lowerAscii(m.name + "\n" + m.author + "\n" + m.id + "\n" + m.description);
    std::string q = lowerAscii(query);
    for (size_t i = 0; i < q.size();) {
        size_t e = q.find(' ', i);
        if (e == std::string::npos) e = q.size();
        if (e > i && hay.find(q.substr(i, e - i)) == std::string::npos) return false;
        i = e + 1;
    }
    return true;
}

// Shows the rows that match the search text (exposures bound to "show.<id>").
void applySearch(const std::vector<Mod>& mods)
{
    std::string q = text(tagOf("mods.search"));
    bool any = false;
    for (auto& m : mods) {
        bool hit = matches(m, q);
        any |= hit;
        set(tagOf("show." + m.id), hit ? 1 : 0);
    }
    set(tagOf("mods.none"), any || mods.empty() ? 0 : 1);
}

void set(int tag, int v)
{
    if (!tag || host()->valueGetBool(g_ctrl, tag) == v) return;
    g_syncing = true;
    host()->valueSetBool(g_ctrl, tag, v);
    g_syncing = false;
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

void setNumber(int tag, int v)
{
    if (!tag || api()->valueGetInt(g_ctrl, tag) == v) return;
    g_syncing = true;
    api()->valueSetInt(g_ctrl, tag, v);
    g_syncing = false;
}

// A mod's settings inside its expanded row, in declaration order.
void addModSettings(skinui::Page& p, const Mod& m)
{
    if (!CU_UI_API_HAS(api(), valueSetInt)) return;
    int n = api()->modSettingCount(m.id.c_str());
    if (n <= 0) return;
    p.gap().heading(tr("设置", "Settings"));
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
        auto nit = g_settingNames.find(spec);
        if (nit == g_settingNames.end())
            nit = g_settingNames.emplace(spec, "setting." + std::to_string(g_settingNames.size() + 1)).first;
        const std::string& name = nit->second;
        int tag = tagOf(name);
        if (!tag) {
            tag = g_nextTag++;
            int r = s.type == CU_SETTING_BOOL ? host()->valueAdd(g_ctrl, tag, name.c_str())
                  : s.type == CU_SETTING_TEXT ? host()->valueAddText(g_ctrl, tag, name.c_str())
                                              : api()->valueAddInt(g_ctrl, tag, name.c_str(), ss.min, ss.max);
            if (r != 0) {
                UI_LOGW("mods page: value %s not added (%s.%s)", name.c_str(), m.id.c_str(), s.key);
                continue;
            }
            g_tagOf[name] = tag;
            g_slots[tag] = { Kind::Setting, m.id, name };
            g_settingSlots[tag] = ss;
        }
        // Shown value: what the mod's file says, else the declared default.
        char buf[4096];
        int v = 0;
        if (s.type == CU_SETTING_TEXT) {
            // The core answers with what the mod reads: the stored text, else the default (missing, empty or bad).
            if (api()->modSettingGet(m.id.c_str(), s.key, buf, sizeof buf) < 0) buf[0] = 0;
            if (text(tag) != buf) {
                g_syncing = true;
                api()->valueSetText(g_ctrl, tag, buf);
                g_syncing = false;
            }
            p.textEntry(name, label, hint, s.defaultValue ? s.defaultValue : "");
            continue;
        }
        if (api()->modSettingGet(m.id.c_str(), s.key, buf, sizeof buf) < 0 || !settingValueOf(ss, buf, v))
            settingValueOf(ss, s.defaultValue ? s.defaultValue : "", v);
        if (s.type == CU_SETTING_BOOL) set(tag, v);
        else setNumber(tag, v);

        if (s.type == CU_SETTING_BOOL) {
            p.toggle(name, label, hint);
        } else if (s.type == CU_SETTING_INT) {
            p.valueBox(name, label, hint.empty() ? std::to_string(s.min) + " .. " + std::to_string(s.max) : hint,
                       pick(s.unitsZh, s.unitsEn));
        } else {
            p.label(label).radioGroup(name, captions, hint);
        }
    }
}

void applySetting(int tag)
{
    auto it = g_settingSlots.find(tag);
    if (it == g_settingSlots.end()) return;
    const SettingSlot& ss = it->second;
    std::string text;
    if (ss.type == CU_SETTING_BOOL) {
        text = host()->valueGetBool(g_ctrl, tag) ? "true" : "false";
    } else if (ss.type == CU_SETTING_TEXT) {
        text = modspage::text(tag);      // stored as typed; the core cleans it ("" = the default)
    } else {
        int v = api()->valueGetInt(g_ctrl, tag);
        if (ss.type == CU_SETTING_CHOICE) {
            if (v < 0 || v >= (int)ss.options.size()) return;
            text = ss.options[v];
        } else {
            text = std::to_string(v < ss.min ? ss.min : v > ss.max ? ss.max : v);
        }
    }
    api()->modSettingSet(ss.modId.c_str(), ss.key.c_str(), text.c_str());
    UI_LOGI("mods page: setting %s.%s = %s", ss.modId.c_str(), ss.key.c_str(), text.c_str());   // stored for the mod's next settingGet
}

// ---- per-project data: the clear buttons (core 0.9.0) ----
bool hasProjectData() { return CU_UI_API_HAS(api(), cubaseAsk) && api()->modProjectData && api()->cubaseAsk; }

// The blocks are in the page for every mod and shown by value, so what the mod has stored never changes the layout.
// Returns the bits; `project` gets the active project's name.
int showProjectData(const std::string& id, std::string* project = nullptr)
{
    char name[2048] = "";     // a file name is at most 255 UTF-16 units: at most 1020 bytes of UTF-8
    int bits = hasProjectData() ? api()->modProjectData(id.c_str(), name, (int)sizeof name) : 0;
    if (project) *project = name;
    if (!tagOf("pd.this." + id)) return bits;
    set(tagOf("pd.this." + id), (bits & 1) ? 1 : 0);
    set(tagOf("pd.other." + id), bits == 2 ? 1 : 0);
    return bits;
}

// Another project became active while Settings is open: the blocks follow it.
int g_eventToken = 0;
void onEvent(void*, CuEvent ev)
{
    if (ev != CU_EVENT_PROJECT_CHANGED || !g_ctrl || !hasProjectData()) return;
    for (auto& m : listMods()) showProjectData(m.id);
}

std::string modName(const std::string& id)
{
    for (auto& m : listMods())
        if (m.id == id) return m.name.empty() ? m.id : m.name;
    return id;
}

// Cubase's own question first, Cancel as its first button (Enter cancels, as in Cubase's own Back up questions); only a
// click on "Clear" (the second button) clears: Esc and the title bar's X close the box without a button (0). The state is read again first: the page may show another project than the active one. Runs after the
// push's callback (the box is modal).
void askClear(const std::string& id, bool all)
{
    std::string project;
    int bits = showProjectData(id, &project);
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
        const char* why = nullptr;
        if (r == -1) why = tr("Cubase 正在保存项目，没有清除任何数据。请等保存完成后再试。",
                              "Cubase is saving the project, so nothing was cleared. Try again when the save is done.");
        else if (r == -2) why = tr("有些数据没能删除（文件被占用或只读）。详情见 Cubays 日志。",
                                   "Some of the data could not be deleted (a file is in use or read-only). The Cubays log has the details.");
        else if (r == -3) why = tr("当前项目已经换了，没有清除任何数据。",
                                   "Another project is active now, so nothing was cleared.");
        if (why) {
            UI_LOGW("mods page: clear of %s did not complete (%d)", id.c_str(), r);
            std::string text = tr("“", "\"") + name + tr("”的数据：", "\" data: ") + why;
            if (api()->cubaseAsk(text.c_str(), tr("确定", "OK"), tr("打开日志", "Open Log")) == 2) api()->openLog();
        }
    }
    showProjectData(id);
}

void addProjectData(skinui::Page& p, const Mod& m)
{
    if (!hasProjectData()) return;
    std::string th = "pd.this." + m.id, ot = "pd.other." + m.id;
    value(th, Kind::Shown, m.id);
    value(ot, Kind::Shown, m.id);
    value("pdclear.this." + m.id, Kind::ClearThis, m.id);
    value("pdclear.all." + m.id, Kind::ClearAll, m.id);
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
    showProjectData(m.id);
}

void runCommand(const std::string& id)
{
    if (id == "install") api()->installFromDialog();
    else if (id == "folder") api()->openModsFolder();
    else if (id == "log") api()->openLog();
}

void onValue(void*, CuController, int tag)
{
    if (g_syncing) return;
    auto it = g_slots.find(tag);
    if (it == g_slots.end()) return;
    Slot s = it->second;
    if (s.kind == Kind::Search) {
        UI_LOGI("mods page: %s -> \"%s\"", s.name.c_str(), text(tag).c_str());
        applySearch(listMods());
        return;
    }
    if (s.kind == Kind::Setting) {
        applySetting(tag);
        return;
    }
    int v = host()->valueGetBool(g_ctrl, tag);
    UI_LOGI("mods page: %s -> %d", s.name.c_str(), v);   // user input reached the controller
    switch (s.kind) {
    case Kind::ModEnabled:
        api()->setModEnabled(s.id.c_str(), v);           // queued by the loader; sync follows
        break;
    case Kind::ModZone:
        if (CU_UI_API_HAS(api(), setModZone) && api()->setModZone) {
            auto zc = g_zoneChoices.find(tag);
            uint32_t z = zc != g_zoneChoices.end() ? zone::locationZone(zc->second, api()->valueGetInt(g_ctrl, tag))
                                                   : (v ? CU_ZONE_RIGHT : CU_ZONE_LOWER);
            if (z) api()->setModZone(s.id.c_str(), z);
        }
        break;
    case Kind::ModReload:
    case Kind::Command:
        if (!v) return;                                  // the release half of a push
        // A switched-off mod has nothing to reload (the button stays so the row's
        // layout does not depend on the power state).
        if (s.kind == Kind::ModReload && host()->valueGetBool(g_ctrl, tagOf("mod." + s.id)))
            api()->reloadMod(s.id.c_str());
        // The rest after this callback: a push switch is reset outside its own change.
        ui::post([tag, s] {
            if (s.kind == Kind::Command) runCommand(s.id);
            set(tag, 0);
        });
        break;
    case Kind::ClearThis:
    case Kind::ClearAll:
        if (!v) return;                                  // the release half of a push
        ui::post([tag, s] {                              // outside this callback: the question box is modal
            set(tag, 0);
            askClear(s.id, s.kind == Kind::ClearAll);
        });
        break;
    case Kind::Search:
    case Kind::Shown:
    case Kind::Open:
    case Kind::Demo:
    case Kind::Setting:
        break;
    }
}

// Not tied to m.loaded: the power switch must not change the page's layout, or every
// switch would mark the open page as out of date (see sync()).
bool canReload(const Mod& m) { return m.compatible && m.hasDll && m.hotReload && !m.usesHooks; }

std::string statusLine(const Mod& m)
{
    if (!m.compatible) return tr("这个 Mod 不是为当前 Cubase 版本制作的。", "Not made for this Cubase version.");
    std::string restart;       // same state as the "Restart needed" notice
    if (m.restartNeeded)
        restart = tr("它的文件在磁盘上有改动，但它不能热重载：重启 Cubase 后才会生效。",
                     "Its files changed on disk and it cannot hot-reload: restart Cubase to apply the change.");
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
        s += m.error;
        if (!restart.empty()) s += " " + restart;
        return s;
    }
    if (!restart.empty()) return restart;
    if (!m.error.empty()) return m.error;
    if (!m.hasDll) return {};
    // Why there is no reload button.
    if (m.usesHooks)
        return tr("它挂钩或修补了 Cubase 的代码，运行中卸载不安全，所以不能热重载；修改后重启 Cubase 生效。",
                  "It hooks or patches Cubase code, which cannot be unloaded safely while running: changes apply after a Cubase restart.");
    if (!m.hotReload)
        return tr("作者关闭了热重载；修改后重启 Cubase 生效。", "Its author turned hot reload off: changes apply after a Cubase restart.");
    return {};
}

skinui::Page build(const std::vector<Mod>& mods)
{
    using skinui::Button;
    skinui::Page p;

    // Overview + actions
    std::string info = std::string("Cubase ") + (host()->hostVersion ? host()->hostVersion : "?") + "  ·  " +
                       (api()->internalsReady() ? tr("核心接口正常", "core internals OK") : tr("部分核心接口缺失", "core internals missing"));
    p.section(tr("概览", "Overview"))
     .label(info)
     .note(tr("热重载已开启：重新编译或替换 Mod 的文件，它会自动重新加载。",
              "Hot reload is on: rebuild or replace a mod's files and it reloads by itself."))
     .gap();
    if (coreRestartPending())   // same state as the "Restart needed" notice
        p.heading(tr("Cubays 已更新：重启 Cubase 后使用新版本。", "Cubays was updated: restart Cubase to use the new version."))
         .gap();
    std::string coreFault = CU_UI_API_HAS(api(), coreFault) ? api()->coreFault() : "";
    if (!coreFault.empty())     // the core took a fault in its own frame and runs on without it
        p.heading(tr("Cubays 自身出错，跳过了出错的那一步继续运行，部分功能可能失效；重启 Cubase 可恢复。",
                     "Cubays hit a fault in its own code and runs on without that step; some features may not work. Restart Cubase to recover."))
         .note(tr("原因：", "Reason: ") + coreFault)
         .gap();
    p.buttons({ { "cmd.install", tr("安装 .zip…", "Install .zip…"), "importIcon", tr("从 .zip 安装 Mod", "Install a mod from a .zip file") },
                { "cmd.folder", tr("Mods 文件夹", "Mods Folder"), "openFolderIcon", tr("在资源管理器中打开", "Open in Explorer") },
                { "cmd.log", tr("日志", "Log"), "documentIcon", tr("打开日志文件", "Open the log file") } });
    value("cmd.install", Kind::Command, "install");
    value("cmd.folder", Kind::Command, "folder");
    value("cmd.log", Kind::Command, "log");

    // Installed: search field, then one collapsed row per mod so the list stays
    // short however many are installed.
    std::string installed = tr("已安装的 Mod", "Installed Mods") + std::string(" (") + std::to_string(mods.size()) + ")";
    p.section(installed);
    // Cubase keeps the page it built until Settings closes (switching categories
    // reuses it), so rows and texts can go out of date; switches stay live.
    value("mods.stale", Kind::Shown);
    p.beginShow("mods.stale")
     .heading(tr("Mod 列表有变化，关掉设置再打开即可看到。", "The mod list changed: reopen Settings to see it."))
     .endShow();
    if (mods.empty()) {
        p.note(tr("还没有安装 Mod。点“安装 .zip…”，或把 Mod 文件夹放进“Mods 文件夹”。",
                  "No mods installed. Use \"Install .zip…\" or put a mod folder into the Mods Folder."));
    } else {
        value("mods.search", Kind::Search);
        value("mods.none", Kind::Shown);
        p.search("mods.search", tr("按名称、作者、ID 或说明搜索", "Search by name, author, id or description"))
         .beginShow("mods.none").hint(tr("没有符合的 Mod", "No matching mods")).endShow();
    }
    for (auto& m : mods) {
        // Header: name, author | version, reload (or an empty slot), power. The slot and the
        // fixed version cell keep every column aligned down the list.
        skinui::Page::Header h;
        h.title = m.name.empty() ? m.id : m.name;
        h.subtitle = m.author;
        h.trailing = m.version.empty() ? "" : "v" + m.version;
        if (canReload(m)) {
            h.tools.push_back({ "reload." + m.id, "", "reloadIcon", tr("重新加载", "Reload") });
            value("reload." + m.id, Kind::ModReload, m.id);
        } else {
            h.tools.push_back({});
        }
        Button power{ "mod." + m.id, "", "onOffIcon", tr("启用 / 停用这个 Mod", "Enable / disable this mod") };
        power.onOff = true;
        h.tools.push_back(power);
        set(value("mod." + m.id, Kind::ModEnabled, m.id), m.enabled ? 1 : 0);
        value("show." + m.id, Kind::Shown, m.id);
        value("open." + m.id, Kind::Open, m.id);    // kept while this build runs: reopening Settings keeps rows open
        h.openValue = "open." + m.id;

        p.expandRow(h, false, "show." + m.id);
        if (!m.description.empty()) p.note(m.description);
        if (zone::zoneCount(m.supportedZones) > 1 && CU_UI_API_HAS(api(), setModZone) && api()->setModZone &&
            CU_UI_API_HAS(api(), valueSetInt)) {
            // One value per set of zones (a ranged value keeps its range): the choices are the zones the mod
            // declared, in zone order.
            uint32_t sup = m.supportedZones & zone::kAllZones;
            std::string name = "zone." + m.id + "." + std::to_string(sup);
            int ztag = tagOf(name);
            if (!ztag) {
                ztag = g_nextTag++;
                if (api()->valueAddInt(g_ctrl, ztag, name.c_str(), 0, zone::zoneCount(sup) - 1) != 0) {
                    UI_LOGW("mods page: value %s not added", name.c_str());
                    ztag = 0;
                } else {
                    g_tagOf[name] = ztag;
                    g_slots[ztag] = { Kind::ModZone, m.id, name };
                    g_zoneChoices[ztag] = sup;
                }
            }
            if (ztag) {
                setNumber(ztag, std::max(0, zone::locationIndex(sup, m.activeZone)));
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
        addModSettings(p, m);
        addProjectData(p, m);
    }
    applySearch(mods);

    // Widget catalogue for development: every building block a mod page can use, once,
    // bound to throw-away values. Collapsed and labelled, since it manages nothing.
    // TODO: behind a developer switch once the kit is settled.
    for (const char* d : { "demo.toggle", "demo.bold", "demo.check" })
        value(d, Kind::Demo);
    // The button group is made of push switches: reset after each press like the real
    // commands (runCommand ignores the "demo" id).
    for (const char* d : { "demo.a", "demo.b", "demo.c" })
        value(d, Kind::Command, "demo");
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
    return p;
}

// The gear in Lower Zone > Cubays > Mods opened Settings for one mod: expand its row and narrow the list to it (the
// search field shows its id, so the user sees why and can clear it). The page may not exist yet (first open in this
// load): the id waits until createView has built the values.
std::string g_focus;

void applyFocus()
{
    if (g_focus.empty() || !g_ctrl) return;
    std::string id = g_focus;
    g_focus.clear();            // used once: a later manual open of Settings shows the whole list
    int search = tagOf("mods.search"), open = tagOf("open." + id);
    if (!search || !open) { UI_LOGW("mods page: %s is not on the page - not shown", id.c_str()); return; }
    if (CU_UI_API_HAS(api(), valueSetText) && api()->valueSetText) {
        g_syncing = true;
        api()->valueSetText(g_ctrl, search, id.c_str());
        g_syncing = false;
    }
    set(open, 1);
    applySearch(listMods());
    UI_LOGI("mods page: showing %s (from the Mods tab)", id.c_str());
}

void onFocus(void*, const char* modId)
{
    g_focus = modId ? modId : "";
    applyFocus();
}

CuView createView(void*)
{
    if (!g_ctrl) {
        CuControllerClass cls{};
        cls.onValue = &onValue;
        g_ctrl = host()->controllerCreate(host(), &cls);
        if (!g_ctrl) { UI_LOGE("mods page: no controller"); return nullptr; }
    }
    skinui::Page page = build(listMods());
    std::string probe = page.xml("page");
    if (probe != g_lastXml) {
        std::string name = g_prefix + std::to_string(++g_gen);
        if (host()->skinAddXml(page.xml(name).c_str()) != 0) {
            UI_LOGE("mods page: template %s did not merge", name.c_str());
            return nullptr;
        }
        g_lastXml = probe;
        g_lastName = name;
    }
    CuView v = host()->skinCreateView(g_lastName.c_str(), g_ctrl);
    if (!v) {
        UI_LOGE("mods page: template %s did not build", g_lastName.c_str());
        return nullptr;
    }
    UI_LOGI("mods page: native view %p from %s", (void*)v, g_lastName.c_str());
    set(tagOf("mods.stale"), 0);
    applyFocus();
    return v;
}

// The mod list changed elsewhere (watcher, install, our own switches). build() moves
// the page's switches along and re-applies the search. If the page it would build now
// differs from the one on screen, the loader swaps a fresh one in (createView runs
// again); only when it cannot does the "reopen Settings" line show.
void sync(void*)
{
    if (!g_ctrl) return;
    std::string now = build(listMods()).xml("page");
    bool stale = !g_lastXml.empty() && now != g_lastXml;
    if (stale && CU_UI_API_HAS(api(), refreshSettingsPage) && api()->refreshSettingsPage()) {
        UI_LOGI("mods page: out of date (mod list changed) - rebuilt in place");
        stale = false;
    }
    if (stale != (host()->valueGetBool(g_ctrl, tagOf("mods.stale")) != 0))
        UI_LOGI("mods page: %s", stale ? "out of date (mod list changed) - reopen Settings" : "up to date");
    set(tagOf("mods.stale"), stale ? 1 : 0);
}

} // namespace

void start()
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    char tok[32];
    snprintf(tok, sizeof tok, "%llx", (unsigned long long)t.QuadPart);
    g_prefix = std::string(host()->modId) + ".ModsPage." + tok + ".";
    api()->setSettingsPage(host(), &createView, &sync, nullptr);
    if (CU_UI_API_HAS(api(), setSettingsFocus) && api()->setSettingsFocus) api()->setSettingsFocus(host(), &onFocus, nullptr);
    g_eventToken = host()->subscribe(host(), &onEvent, nullptr);
}

void stop()
{
    if (g_eventToken) host()->unsubscribe(g_eventToken);
    g_eventToken = 0;
    api()->setSettingsPage(host(), nullptr, nullptr, nullptr);
}

} // namespace cucu::modspage
