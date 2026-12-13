#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>
#include "canvas.h"
#include "cubase.h"
#include "hooks.h"
#include "i18n.h"
#include "log.h"
#include "manager.h"
#include "manager_zip.h"
#include "mods.h"
#include "modsettings.h"
#include "notice.h"
#include "product.h"
#include "runtime.h"
#include "settings.h"
#include "style.h"
#include "zonetab.h"

#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")

namespace cucu::manager {

namespace {

constexpr float kHeader = 38, kRow = 46, kPad = 10, kFooter = 24;
constexpr float kGear = 25;     // Cubase's zone toolbar button (the gear of the Lower / Right Zone toolbars)

struct Button { CuRect r; int id; std::string mod; };   // mod: target of a per-row button
enum { BTN_INSTALL = 1, BTN_FOLDER = 2, BTN_LOG = 3, BTN_RELOAD = 100 /* + row, hover only */,
       BTN_GEAR = 100000 /* + row: the mod's settings */ };

// per canvas (one per open project window)
struct View {
    float w = 0, h = 0, scroll = 0;
    int hoverRow = -1, hoverBtn = 0;
    std::vector<Button> buttons;
    std::vector<std::string> rows;       // mod id per row as last painted
};

// shared
std::string g_message;
std::vector<Canvas*> g_canvases;

int userModCount()
{
    int n = 0;
    for (auto& m : mods()) n += m.builtin ? 0 : 1;
    return n;
}

bool inside(CuRect r, CuPoint p) { return p.x >= r.x && p.y >= r.y && p.x < r.x + r.w && p.y < r.y + r.h; }
Canvas* C(CuCanvas c) { return reinterpret_cast<Canvas*>(c); }
View& V(CuCanvas c) { return *static_cast<View*>(C(c)->data()); }
void invalidateAll() { for (auto* k : g_canvases) k->invalidate(); }

bool restartNeeded()
{
    for (auto& m : mods()) if (!m.builtin && m.restartNeeded) return true;
    return notice::coreOrUiPending();
}

std::string statusOf(const ModInfo& m, CuColor& col)
{
    if (!m.compatible) { col = style::color(CU_COL_WARNING); return "not made for this Cubase version"; }
    if (!m.error.empty()) { col = style::color(CU_COL_WARNING); return m.error; }
    if (!m.enabled) { col = style::color(CU_COL_TEXT_DIM); return "disabled"; }
    col = style::color(CU_COL_ACCENT);
    if (m.dllPath.empty()) return "active (skin)";
    if (!m.module) { col = style::color(CU_COL_TEXT_DIM); return "not loaded"; }
    std::string s = "running";
    if (m.generation > 1) s += "  ·  reloaded " + std::to_string(m.generation - 1) + "x";
    if (!m.hotReload || m.usesHooks || m.usesPatches) s += "  ·  restart to update";
    return s;
}

// The scene foreground: white in the dark theme, black in light mode (Insert Rack's fg(), the host tab's ink()).
CuColor fg()
{
    bool light = ((style::color(CU_COL_TEXT) >> 8) & 255u) < ((style::color(CU_COL_BACKGROUND) >> 8) & 255u);
    return light ? CU_BLACK : CU_WHITE;
}

const char* gearTip() { return strcmp(i18n::uiLanguage(), "zh") == 0 ? "\xE8\xAE\xBE\xE7\xBD\xAE" : "Settings"; }   // 设置

void paint(void*, CuCanvas c)
{
    Canvas* k = C(c);
    View& v = V(c);
    const float w = v.w;
    v.buttons.clear();
    v.rows.clear();

    // header
    k->fillRect({ 0, 0, w, kHeader }, style::color(CU_COL_PANEL_HEADER), 0);
    k->icon({ kPad, 0, 22, kHeader }, style::iconGlyph("pluginIcon"), style::color(CU_COL_ACCENT), 16);
    k->text({ kPad + 26, 0, 200, kHeader }, "Cubays Mods", CU_FONT_TITLE, style::color(CU_COL_TEXT), CU_ALIGN_LEFT);
    std::string info = "Cubase " + hooks::host().version + (cb::ready() ? "  ·  core internals OK" : "  ·  core internals missing: " + cb::missing());
    k->text({ kPad + 170, 0, std::max(0.f, w - 560), kHeader }, info.c_str(), CU_FONT_SMALL,
            cb::ready() ? style::color(CU_COL_TEXT_DIM) : style::color(CU_COL_WARNING), CU_ALIGN_LEFT);

    float bx = w - kPad;
    auto button = [&](const char* label, const char* iconName, int id) {
        float tw = k->measure(label, CU_FONT_LABEL) + 34;
        bx -= tw;
        CuRect r{ bx, 7, tw, kHeader - 14 };
        k->fillRect(r, v.hoverBtn == id ? style::color(CU_COL_ROW_HOVER) : style::color(CU_COL_FIELD), 3);
        k->icon({ r.x + 4, r.y, 20, r.h }, style::iconGlyph(iconName), style::color(CU_COL_TEXT_DIM), 13);
        k->text({ r.x + 24, r.y, r.w - 26, r.h }, label, CU_FONT_LABEL, style::color(CU_COL_TEXT), CU_ALIGN_LEFT);
        v.buttons.push_back({ r, id });
        bx -= 6;
    };
    button("Open log", "openEditorIcon", BTN_LOG);
    button("Mods folder", "arrowTopRightIcon", BTN_FOLDER);
    button("Install .zip", "insertIcon", BTN_INSTALL);

    // list
    CuRect list{ 0, kHeader, w, v.h - kHeader - kFooter };
    k->pushClip(list);
    float y = kHeader - v.scroll;
    int i = 0;
    for (auto& m : mods()) {
        if (m.builtin) continue;
        CuRect row{ 0, y, w, kRow };
        if (i == v.hoverRow) k->fillRect(row, style::color(CU_COL_ROW_HOVER), 0);
        v.rows.push_back(m.id);
        bool on = m.enabled;
        CuRect sw{ kPad, y + 12, 22, 22 };
        k->fillRect(sw, on ? style::color(CU_COL_ACCENT) : style::color(CU_COL_FIELD), 3);
        k->icon(sw, style::iconGlyph("onOffIcon"), on ? 0xFF101214 : style::color(CU_COL_TEXT_DIM), 13);
        CuColor sc; std::string st = statusOf(m, sc);
        float right = w - kPad;
        if (m.module && m.hotReload && !m.usesHooks && !m.usesPatches) {
            CuRect rb{ w - kPad - 26, y + 12, 22, 22 };
            k->fillRect(rb, v.hoverBtn == BTN_RELOAD + i ? style::color(CU_COL_ROW_HOVER) : style::color(CU_COL_FIELD), 3);
            k->text(rb, "\xE2\x86\xBB", CU_FONT_LABEL, style::color(CU_COL_TEXT_DIM), CU_ALIGN_CENTER);   // reload arrow
            v.buttons.push_back({ rb, BTN_RELOAD + i, m.id });
            right = rb.x - 8;
        }
        CuRect stBox{ w * 0.55f, y, right - w * 0.55f, kRow };
        k->text(stBox, st.c_str(), CU_FONT_SMALL, sc, CU_ALIGN_RIGHT);
        // The gear sits left of the status text, so the text and the buttons stay where they are; a mod without
        // settings has none and its row keeps the space empty. The name lines end before it.
        float textEnd = w;
        if (modsettings::declaredCount(m.id) > 0) {
            float tw = std::min(k->measure(st.c_str(), CU_FONT_SMALL), std::max(0.f, stBox.w));
            CuRect gb{ std::floor(right - tw - 8 - kGear), std::floor(y + (kRow - kGear) / 2), kGear, kGear };
            CuColor zone = style::color(CU_COL_BUTTON_ZONE);
            CuColor fill = v.hoverBtn == BTN_GEAR + i ? cuOverlay(zone, fg(), .05f) : zone;
            k->fillRect(gb, fill, 3);
            k->strokeRect(gb, style::color(CU_COL_DIVIDER), 3, 1);
            k->icon(gb, style::iconGlyph("settingsIcon"), cuOverlay(fill, fg(), .80f), 14);
            v.buttons.push_back({ gb, BTN_GEAR + i, m.id });
            textEnd = gb.x - 8;
        }
        std::string title = m.name + "  " + m.version;
        k->text({ kPad + 34, y + 4, std::max(0.f, std::min(w * 0.45f, textEnd - kPad - 34)), 20 }, title.c_str(),
                CU_FONT_LABEL, style::color(CU_COL_TEXT), CU_ALIGN_LEFT);
        const std::string& desc = m.descriptionFor(i18n::uiLanguage());
        std::string sub = m.id + (m.author.empty() ? "" : "  ·  " + m.author) + (desc.empty() ? "" : "  ·  " + desc);
        k->text({ kPad + 34, y + 22, std::max(0.f, std::min(w * 0.6f, textEnd - kPad - 34)), 18 }, sub.c_str(),
                CU_FONT_SMALL, style::color(CU_COL_TEXT_DIM), CU_ALIGN_LEFT);
        k->line({ 0, y + kRow - 0.5f }, { w, y + kRow - 0.5f }, style::color(CU_COL_PANEL_BORDER), 1);
        y += kRow; ++i;
    }
    if (userModCount() == 0)
        k->text({ kPad, kHeader + 10, w - 2 * kPad, 24 },
                "No mods installed. Use \"Install .zip\" or unpack a mod folder into %APPDATA%\\Cubays\\mods.",
                CU_FONT_LABEL, style::color(CU_COL_TEXT_DIM), CU_ALIGN_LEFT);
    k->popClip();

    // footer
    bool restart = restartNeeded();
    std::string foot = !g_message.empty() ? g_message
                     : restart ? "Some changes need a Cubase restart (see status)."
                               : "Hot reload is on: rebuild or replace a mod's files and it reloads by itself.";
    k->fillRect({ 0, v.h - kFooter, w, kFooter }, style::color(CU_COL_PANEL), 0);
    k->text({ kPad, v.h - kFooter, w - 2 * kPad, kFooter }, foot.c_str(), CU_FONT_SMALL,
            restart ? style::color(CU_COL_WARNING) : style::color(CU_COL_TEXT_DIM), CU_ALIGN_LEFT);
}

void created(void*, CuCanvas c) { C(c)->setData(new View()); g_canvases.push_back(C(c)); }
void destroyed(void*, CuCanvas c)
{
    g_canvases.erase(std::remove(g_canvases.begin(), g_canvases.end(), C(c)), g_canvases.end());
    delete static_cast<View*>(C(c)->data());
    C(c)->setData(nullptr);
}
void resized(void*, CuCanvas c, float w, float h) { V(c).w = w; V(c).h = h; }

int rowAt(const View& v, CuPoint p)
{
    if (p.y < kHeader || p.y > v.h - kFooter) return -1;
    int r = (int)((p.y - kHeader + v.scroll) / kRow);
    return (r >= 0 && r < (int)v.rows.size()) ? r : -1;
}

bool modLoaded(const std::string& id)
{
    for (auto& m : mods()) if (m.id == id && m.module) return true;
    return false;
}

HWND processOwnerWindow()
{
    DWORD selfPid = GetCurrentProcessId();
    for (HWND w : { GetActiveWindow(), GetForegroundWindow() }) {
        if (!w || !IsWindow(w)) continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        if (pid == selfPid) return w;
    }
    return nullptr;
}

bool g_installing = false;

void doInstall()
{
    if (g_installing) {
        CU_LOGI("install: dialog already open - ignoring nested click");
        return;
    }
    struct Guard { ~Guard() { g_installing = false; } } guard;
    g_installing = true;

    wchar_t file[4096]{};
    OPENFILENAMEW ofn{ sizeof ofn };
    ofn.hwndOwner = processOwnerWindow();
    ofn.lpstrFilter = L"Cubays mod (*.zip)\0*.zip\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = (DWORD)(sizeof(file) / sizeof(file[0]));
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return;

    InstallZipOptions opts;
    opts.isModLoaded = &modLoaded;
    InstallZipResult res = installZipTo(file, modsDir(), opts);
    bool existingNeedsRestart = false;
    if (res.error.empty()) {
        if (const ModInfo* m = findMod(res.id))
            existingNeedsRestart = m->module && (!m->hotReload || m->usesHooks || m->usesPatches);
        if (res.staged) CU_LOGI("install %s: staged, applied at next start", res.id.c_str());
        CU_LOGI("install %s: ok", narrow(file).c_str());
        setModEnabled(res.id, true);         // an explicit install means "on"; the watcher loads it
    } else {
        if (res.error.find("rollback failed") != std::string::npos)
            CU_LOGE("install %s: %s", narrow(file).c_str(), res.error.c_str());
        else
            CU_LOGI("install %s: %s", narrow(file).c_str(), res.error.c_str());
    }

    bool zh = strcmp(i18n::uiLanguage(), "zh") == 0;
    InstallFeedback fb = formatInstallFeedback(res, existingNeedsRestart, zh);
    g_message = fb.canvasMessage;
    invalidateAll();
    settings::syncPage();

    int choice = cb::alertChoose(widen(fb.dialogText).c_str(),
                                 widen(fb.primaryButton).c_str(),
                                 widen(fb.secondaryButton).c_str());
    if (choice == 2) {
        if (fb.openLogOnSecondary)
            ShellExecuteW(nullptr, L"open", (dataDir() + L"\\cubays.log").c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        else
            ShellExecuteW(nullptr, L"open", modsDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
}

void mouse(void*, CuCanvas c, const CuMouseEvent* e)
{
    Canvas* k = C(c);
    View& v = V(c);
    if (e->kind == CU_MOUSE_MOVE || e->kind == CU_MOUSE_LEAVE) {
        int r = e->kind == CU_MOUSE_LEAVE ? -1 : rowAt(v, e->pos);
        int b = 0;
        for (auto& bt : v.buttons) if (e->kind != CU_MOUSE_LEAVE && inside(bt.r, e->pos)) b = bt.id;
        if (r != v.hoverRow || b != v.hoverBtn) { v.hoverRow = r; v.hoverBtn = b; k->invalidate(); }
        k->setCursor(b ? 1 : 0);
        const Button* gear = nullptr;
        for (auto& bt : v.buttons) if (bt.id == b && b >= BTN_GEAR) gear = &bt;
        k->setTooltip(gear ? gearTip() : nullptr, gear ? &gear->r : nullptr);
        return;
    }
    if (e->kind == CU_MOUSE_WHEEL) {
        float maxScroll = std::max(0.f, userModCount() * kRow - (v.h - kHeader - kFooter));
        v.scroll = std::clamp(v.scroll - e->wheelY * kRow, 0.f, maxScroll);
        k->invalidate();
        return;
    }
    if ((e->kind != CU_MOUSE_DOWN && e->kind != CU_MOUSE_DOUBLE) || e->buttons != CU_BUTTON_LEFT) return;
    // Load/unload work is queued: this handler runs inside a loader canvas frame,
    // and mod code must never be unloaded from under a callback.
    for (auto& bt : v.buttons) {
        if (!inside(bt.r, e->pos)) continue;
        if (bt.id >= BTN_GEAR) {
            std::string id = bt.mod;
            postToUi([id] { settings::openAt(id); });     // a window opens: not from inside this canvas callback
            return;
        }
        if (bt.id >= BTN_RELOAD) {
            std::string id = bt.mod;
            postToUi([id] {
                std::string why;
                g_message = reloadMod(id, &why) ? "Reloaded " + id + "." : "Reload of " + id + " failed: " + why;
                invalidateAll();
            });
            return;
        }
        if (bt.id == BTN_FOLDER) ShellExecuteW(nullptr, L"open", modsDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if (bt.id == BTN_LOG) ShellExecuteW(nullptr, L"open", (dataDir() + L"\\cubays.log").c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if (bt.id == BTN_INSTALL) postToUi([] { doInstall(); invalidateAll(); });
        invalidateAll();
        return;
    }
    int r = rowAt(v, e->pos);
    if (r >= 0 && e->pos.x < kPad + 30) {
        std::string id = v.rows[r];
        postToUi([id] {
            ModInfo* m = findMod(id);
            if (!m) return;
            setModEnabled(id, !m->enabled);           // persists + loads/unloads right now
            g_message.clear();
            invalidateAll();
        });
    }
}

CuCanvasClass g_cls{ nullptr, paint, resized, mouse, nullptr, nullptr, nullptr, destroyed, created, nullptr };

} // namespace

void refresh() { invalidateAll(); settings::syncPage(); }

void installFromDialog() { doInstall(); }

const CuCanvasClass* canvasClass() { return &g_cls; }

std::string installZip(const std::wstring& zipPath, std::string* outId)
{
    InstallZipOptions opts;
    opts.isModLoaded = &modLoaded;
    InstallZipResult res = installZipTo(zipPath, modsDir(), opts);
    if (res.error.empty()) {
        if (res.staged) CU_LOGI("install %s: staged, applied at next start", res.id.c_str());
        if (outId) *outId = res.id;
    }
    CU_LOGI("install %s: %s", narrow(zipPath).c_str(), res.error.empty() ? "ok" : res.error.c_str());
    return res.error;
}

void applyStagedInstalls()
{
    applyStagedInstallsIn(modsDir(), [](const std::string& id, bool ok, const std::string& detail) {
        if (ok) CU_LOGI("staged update %s: applied", id.c_str());
        else if (!detail.empty()) CU_LOGE("staged update %s: FAILED - %s", id.c_str(), detail.c_str());
        else CU_LOGI("staged update %s: FAILED (kept staged)", id.c_str());
    });
}

void registerTab()
{
    CuZoneTabDesc d{};
    d.id = "CubaysModsID";
    d.title = L"Mods";
    d.icon = "pluginIcon";
    d.priority = 1100;
    d.canvas = &g_cls;
    zone::registerTab(d, "cubays");
}

} // namespace cucu::manager
