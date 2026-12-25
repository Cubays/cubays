#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>
#include "canvas.h"
#include "coreprefs.h"
#include "cubase.h"
#include "hooks.h"
#include "i18n.h"
#include "log.h"
#include "manager.h"
#include "manager_zip.h"
#include "mods.h"
#include "modsettings.h"
#include "notice.h"
#include "pagehost.h"
#include "product.h"
#include "runtime.h"
#include "safestart.h"
#include "settings.h"
#include "style.h"
#include "update_logic.h"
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
    if (m.faultStop == FaultStop::NestedUnstable || m.faultStop == FaultStop::NestedNoUnstable) {
        col = style::color(CU_COL_WARNING);
        return "stopped, error inside Cubase: " + m.error;
    }
    if (m.faultStop == FaultStop::CoreFault) {
        col = style::color(CU_COL_WARNING);
        return "stopped, Cubays core error: " + m.error;
    }
    if (!m.error.empty()) { col = style::color(CU_COL_WARNING); return m.error; }
    if (!m.crashed.empty()) { col = style::color(CU_COL_WARNING); return "off after Cubase ended unexpectedly (" + m.crashed + ")"; }
    if (!m.enabled) { col = style::color(CU_COL_TEXT_DIM); return "disabled"; }
    if (safestart::safeMode() != safestart::Safe::No) { col = style::color(CU_COL_TEXT_DIM); return "not started (safe mode)"; }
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

// The status line under the list: empty when there is nothing to say, and then it takes no room.
std::string footerText()
{
    if (!g_message.empty()) return g_message;
    if (safestart::safeMode() != safestart::Safe::No) return "Cubays safe mode: no mod runs this session. Restart Cubase normally.";
    return restartNeeded() ? "Restart Cubase to apply the changes." : "";
}
float footerHeight() { return footerText().empty() ? 0 : kFooter; }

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
    std::string info = "Cubays " + std::string(coreVersion()) + "  ·  Cubase " + hooks::host().version +
                       (cb::ready() ? "  ·  core internals OK" : "  ·  core internals missing: " + cb::missing());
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
    CuRect list{ 0, kHeader, w, v.h - kHeader - footerHeight() };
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
        std::string title = m.nameFor(i18n::uiLanguage()) + "  " + m.version;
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
                "No mods installed.",
                CU_FONT_LABEL, style::color(CU_COL_TEXT_DIM), CU_ALIGN_LEFT);
    k->popClip();

    // footer
    const std::string foot = footerText();
    if (foot.empty()) return;
    bool restart = restartNeeded() || safestart::safeMode() != safestart::Safe::No;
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
    if (p.y < kHeader || p.y > v.h - footerHeight()) return -1;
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

std::atomic<bool> g_busy{ false };   // an install dialog, an uninstall or a staging step is running (one at a time, never nested; the
                                     // staging runs on the update worker)

bool chineseUi() { return strcmp(i18n::uiLanguage(), "zh") == 0; }

// "Install .zip": a mod is executable code, so Cubase's own question comes before anything is written, naming what the zip's
// mod.json says (installs by the update check and mod folders copied in by hand never come here). Cancel is the first button
// (Enter cancels); only the confirm button goes ahead, Esc, the X and a box that cannot be shown all cancel. Without Cubase's
// box (symbols not trusted) a plain OK/Cancel box asks instead, Cancel preselected.
bool confirmTrust(const TrustInfo& info)
{
    TrustPrompt q = formatTrustPrompt(info, chineseUi());
    int a = cb::alertChoose(widen(q.text).c_str(), widen(q.cancelButton).c_str(), widen(q.confirmButton).c_str());
    bool yes;
    if (a == -1) {
        yes = trustFallbackAccepted(MessageBoxW(processOwnerWindow(), widen(q.text).c_str(), L"Cubays", trustFallbackBoxStyle()));
    } else {
        yes = a == 2;
    }
    CU_LOGI("install %s: trust question - %s", info.id.c_str(), yes ? "confirmed" : "cancelled (nothing written)");
    return yes;
}

// The zip's mod id is already installed: Cubase's own question naming both versions, before any file is touched.
// A downgrade puts Cancel first (Enter cancels); only the confirm button goes ahead, Esc, the X and a box that
// cannot be shown all cancel. Without Cubase's box (symbols not trusted) a plain OK/Cancel box asks instead.
bool confirmOverwrite(const OverwriteInfo& info)
{
    OverwritePrompt q = formatOverwritePrompt(info, chineseUi());
    const std::string& first = q.cancelFirst ? q.cancelButton : q.confirmButton;
    const std::string& second = q.cancelFirst ? q.confirmButton : q.cancelButton;
    int a = cb::alertChoose(widen(q.text).c_str(), widen(first).c_str(), widen(second).c_str());
    bool yes;
    if (a == -1) {
        yes = overwriteFallbackAccepted(
            MessageBoxW(processOwnerWindow(), widen(q.text).c_str(), L"Cubays", overwriteFallbackBoxStyle(q)));
    } else {
        yes = a == (q.cancelFirst ? 2 : 1);
    }
    CU_LOGI("install %s: already installed (%s, incoming %s) - %s", info.id.c_str(),
            info.installedVersion.empty() ? "version unknown" : info.installedVersion.c_str(),
            info.incomingVersion.empty() ? "no version" : info.incomingVersion.c_str(),
            yes ? "replace confirmed" : "cancelled (installed mod left untouched)");
    return yes;
}

// The core cannot run a zip whose mod.json "minCubays" is above it: the text for the install's error, empty when it can.
std::string coreTooOld(const std::string& need)
{
    if (update::coreSatisfies(need, coreVersion())) return {};
    return "needs Cubays " + need + " or newer (this is " + coreVersion() + ")";
}

// What follows a zip install that went through: whether the mod needs a restart (the old one is loaded and cannot reload), and
// whether it stays switched off. The mod is switched on unless the user had switched it off.
void afterInstall(const InstallZipResult& res, const std::string& source, bool& existingNeedsRestart, bool& keptDisabled)
{
    if (const ModInfo* m = findMod(res.id))
        existingNeedsRestart = m->module && (!m->hotReload || m->usesHooks || m->usesPatches);
    // Replacing a mod the user switched off keeps it off, whether or not the loader registered it (mods.json
    // "disabled" decides). A mod that is off after a crash is not a choice: installing an update over it is an
    // explicit action, so it is switched on again and the crash note cleared.
    // An uninstalled mod (hooks keep it running until the restart) is on "disabled" too, but installing it again is not a
    // choice to keep it off: the install cancels the uninstall, setModEnabled below takes it off both lists.
    const bool wasUninstalled = modUninstallPending(res.id);
    if (wasUninstalled) CU_LOGI("install %s: it was uninstalled and waiting for the restart - the uninstall is cancelled, it stays", res.id.c_str());
    keptDisabled = installKeepsDisabled(res.replaced, modUserDisabled(res.id), wasUninstalled);
    if (res.staged) CU_LOGI("install %s: staged, applied at next start", res.id.c_str());
    CU_LOGI("install %s: ok%s", source.c_str(), keptDisabled ? " (stays disabled)" : "");
    if (!keptDisabled) setModEnabled(res.id, true);   // a new install means "on"; the watcher loads it
}

void doInstall()
{
    if (g_busy.exchange(true)) {
        CU_LOGI("install: an install, an uninstall or an update step is already running - ignoring the click");
        return;
    }
    struct Guard { ~Guard() { g_busy = false; } } guard;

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
    bool trustDeclined = false;
    opts.confirmTrust = [&](const TrustInfo& info) {
        bool yes = confirmTrust(info);
        trustDeclined = !yes;
        return yes;
    };
    opts.confirmOverwrite = &confirmOverwrite;
    opts.checkMinCubays = &coreTooOld;
    InstallZipResult res = installZipTo(file, modsDir(), opts);
    if (res.cancelled) {
        g_message = trustDeclined ? "Install of " + res.id + " cancelled - nothing was installed."
                                  : "Install of " + res.id + " cancelled - the installed mod is unchanged.";
        invalidateAll();
        return;
    }
    bool existingNeedsRestart = false, keptDisabled = false;
    if (res.error.empty()) {
        afterInstall(res, narrow(file), existingNeedsRestart, keptDisabled);
    } else {
        if (res.error.find("rollback failed") != std::string::npos)
            CU_LOGE("install %s: %s", narrow(file).c_str(), res.error.c_str());
        else
            CU_LOGI("install %s: %s", narrow(file).c_str(), res.error.c_str());
    }

    InstallFeedback fb = formatInstallFeedback(res, existingNeedsRestart, chineseUi(), keptDisabled);
    g_message = fb.canvasMessage;
    invalidateAll();
    settings::syncPage();

    int choice = cb::alertChoose(widen(fb.dialogText).c_str(),
                                 widen(fb.primaryButton).c_str(),
                                 widen(fb.secondaryButton).c_str());
    if (choice == 2) {
        if (fb.openLogOnSecondary) {
            logFlush();
            ShellExecuteW(nullptr, L"open", logPath().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        } else {
            ShellExecuteW(nullptr, L"open", modsDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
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
        float maxScroll = std::max(0.f, userModCount() * kRow - (v.h - kHeader - footerHeight()));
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
        if (bt.id == BTN_LOG) { logFlush(); ShellExecuteW(nullptr, L"open", logPath().c_str(), nullptr, nullptr, SW_SHOWNORMAL); }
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
    opts.checkMinCubays = &coreTooOld;
    InstallZipResult res = installZipTo(zipPath, modsDir(), opts);
    if (res.error.empty()) {
        if (res.staged) CU_LOGI("install %s: staged, applied at next start", res.id.c_str());
        if (outId) *outId = res.id;
        // Installed over an uninstall that waits for the restart: the mod stays (else the start would delete its folder and the new files).
        if (modUninstallPending(res.id)) {
            CU_LOGI("install %s: it was uninstalled and waiting for the restart - the uninstall is cancelled, it stays", res.id.c_str());
            setModEnabled(res.id, true);
        }
    }
    CU_LOGI("install %s: %s", narrow(zipPath).c_str(), res.error.empty() ? "ok" : res.error.c_str());
    return res.error;
}

UpdateResult installUpdateZip(const std::wstring& zipPath, const std::string& expectId)
{
    UpdateResult out;
    BusyScope scope;
    if (!scope.held()) {
        out.error = "an install or uninstall is running";
        return out;
    }
    InstallZipOptions opts;
    opts.isModLoaded = &modLoaded;
    opts.expectId = expectId;
    opts.checkMinCubays = &coreTooOld;       // no confirmOverwrite: the user asked for this update with the Install button
    InstallZipResult res = installZipTo(zipPath, modsDir(), opts);
    if (!res.error.empty()) {
        out.error = res.error;
        if (res.error.find("rollback failed") != std::string::npos) CU_LOGE("update %s: %s", expectId.c_str(), res.error.c_str());
        else CU_LOGI("update %s: %s", expectId.c_str(), res.error.c_str());
        return out;
    }
    bool existingNeedsRestart = false;
    afterInstall(res, "update " + res.id, existingNeedsRestart, out.keptDisabled);
    out.id = res.id;
    out.name = res.name;
    out.nameZh = res.nameZh;
    out.version = res.version;
    out.previousVersion = res.previousVersion;
    out.restart = res.staged || existingNeedsRestart;
    refresh();
    return out;
}

UpdateResult stageUpdateZip(const std::wstring& zipPath, const std::string& expectId, const std::atomic<bool>* cancel)
{
    UpdateResult out;
    BusyScope scope;
    if (!scope.held()) {
        out.error = "an install or uninstall is running";
        return out;
    }
    InstallZipOptions opts;                  // no isModLoaded: staging never touches the live folder, and this may run off the UI thread
    opts.expectId = expectId;
    opts.checkMinCubays = &coreTooOld;
    opts.stageOnly = true;
    opts.cancel = cancel;
    InstallZipResult res = installZipTo(zipPath, modsDir(), opts);
    if (res.cancelled) {
        CU_LOGI("update %s: staging cancelled - nothing staged, the installed mod is untouched", expectId.c_str());
        out.cancelled = true;
        return out;
    }
    if (!res.error.empty()) {
        CU_LOGI("update %s: not staged: %s", expectId.c_str(), res.error.c_str());
        out.error = res.error;
        return out;
    }
    out.id = res.id;
    out.name = res.name;
    out.nameZh = res.nameZh;
    out.version = res.version;
    out.previousVersion = res.previousVersion;
    out.restart = true;
    CU_LOGI("update %s: %s staged, applied at the next start", res.id.c_str(), res.version.c_str());
    return out;
}

bool dropStaged(const std::string& modId) { return dropStagedUpdate(modsDir(), modId); }

void applyStagedInstalls()
{
    applyStagedInstallsIn(modsDir(), [](const std::string& id, bool ok, const std::string& detail) {
        if (ok) CU_LOGI("staged update %s: applied", id.c_str());
        else if (!detail.empty()) CU_LOGE("staged update %s: FAILED - %s", id.c_str(), detail.c_str());
        else CU_LOGI("staged update %s: FAILED (kept staged)", id.c_str());
    });
}

constexpr const char* kTabId = "CubaysModsID";

// Lower Zone only in this version: the Right Zone place is planned with its own layout (a stored "right" means Lower).
uint32_t tabZone()
{
    uint32_t z = coreprefs::modsTabZone();
    return z ? CU_ZONE_LOWER : 0;
}

void registerTab()
{
    uint32_t z = tabZone();
    if (!z) { CU_LOGI("Mods tab hidden (Settings > Mods > Cubays)"); return; }
    CuZoneTabDesc d{};
    d.id = kTabId;
    d.title = L"Mods";
    d.priority = 1100;
    d.canvas = &g_cls;             // without the UI module, or style.json "nativeSettingsPage": false
    // Its own Cubase tab showing the same native page as Settings > Mods (its own controller, so its own search).
    zone::registerFactoryIn(z, d, [] { return style::nativeSettingsPage() ? settings::pageViewFor(pagehost::kZone) : nullptr; },
                            "cubays");
}

uint32_t modsTabZone() { return tabZone(); }

bool setModsTabZone(uint32_t z)
{
    if (z != 0 && z != CU_ZONE_LOWER) return false;
    if (!coreprefs::setModsTabZone(z)) return false;
    applyModsTabZone();
    return true;
}

void applyModsTabZone()
{
    zone::unregisterTab(kTabId);
    registerTab();
}

bool busy() { return g_busy; }

BusyScope::BusyScope() : held_(!g_busy.exchange(true)) {}
BusyScope::~BusyScope() { if (held_) g_busy = false; }

} // namespace cucu::manager
