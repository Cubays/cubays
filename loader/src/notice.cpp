// "Restart Cubase" notice (see notice.h). Cubase has no non-modal message control: its AlertBox is modal and its
// own "Restart" push switch (warningIcon in sequencer.warning) lives in Settings only. So the notice is Cubase's
// palette popup (PopupPaletteFrame: title tab, double rule, close cross - the frame of Set up Tabs) carrying that
// switch's warning glyph, shown without activation. Text follows Cubase's UI language. A Restart button runs Cubase's
// own File > Restart Application command (its save prompt and relaunch), labelled with Cubase's text for it. After an
// error (a mod crash or a core fault) the button first asks whether to save a copy of the project (restartNow).
// flash(): a second, short-lived popup in the same corner for a one-off message (the update check's answer): it closes by itself.
// attention(): a third popup for what the user should read and act on: it never closes by itself, only its cross closes it.
#include <windows.h>
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <functional>
#include <string>
#include <vector>
#include "canvas.h"
#include "cubase.h"
#include "i18n.h"
#include "inactive_logic.h"
#include "keycmd.h"
#include "log.h"
#include "manager.h"
#include "notice.h"
#include "runtime.h"
#include "style.h"
#include "tabhost.h"

namespace cucu::notice {

namespace {

struct Item { std::string key, name; Change how; bool announced = false; int count = 1; };

constexpr ULONGLONG kSettleMs = 1000;            // reports this close together become one notice
constexpr float kMinW = 300, kMaxW = 560;
constexpr float kPadX = 14, kIconW = 26, kRow = 20, kFootGap = 8, kFootH = 18, kPadY = 12;
constexpr float kBtnGap = 10, kBtnH = 26, kBtnPad = 14, kBtnMinW = 84;
constexpr const char* kRestartCat = "File";      // Cubase's command, as in Key Commands.xml
constexpr const char* kRestartCmd = "Restart Application";
constexpr const char* kSaveCopyCmd = "Save New Version";   // Cubase's own: <name>-01.cpr next to the project, the original file untouched
constexpr const char* kSaveAsCmd = "Save As";              // a project never saved has no file to version: Cubase's Save As dialog
constexpr float kMarginRight = 20, kMarginBottom = 44;   // from the window's lower right edge: clear of its status line
constexpr size_t kMaxRows = 5;
constexpr ULONGLONG kLatchMs = 10000;            // long enough to quit; short enough to press again after Cancel at the save question.
                                                 // Kept through a close / re-show of the popup (Cubase closes the project window while it quits)

std::vector<Item> g_items;
ULONGLONG g_lastReport = 0;
int g_div = 0;
int g_tickerId = 0;

Canvas* g_canvas = nullptr;                      // the popup on screen
HWND g_owner = nullptr;                          // its owner window
bool g_dismissed = false;                        // closed with the cross: stays closed until another change is announced
bool g_relayout = false;                         // text changed while shown
bool g_hotClose = false, g_armed = false;
CuRect g_closeR{};
std::string g_btnLabel;                          // Cubase's text of the restart command; empty: no such command, no button
CuRect g_btnR{};
bool g_hotBtn = false, g_armedBtn = false;
bool g_restarting = false;                       // the command is running (it may sit in Cubase's save question)
ULONGLONG g_latchUntil = 0;                      // after a start the button stays off for kLatchMs: a double click or a second press
                                                 // must not run the command again while Cubase is saving / quitting
std::string g_shownText;                         // what the popup was sized for
std::string g_loggedShape;                       // the same without digits: a count that only ticks up is not logged again
bool g_unstableNote = false;                     // Cubays itself put Cubase into its unstable mode (askSaveCopy): the notice says so
bool g_copyOffered = false;                      // the Restart button will ask about a copy (copyOffered); sampled by the ticker
bool g_stopped = false;                          // stop() ran: later faults are not kept for a start
std::string g_earlyWhere;                        // faults before start() (runtime start steps): shown once the notice runs
int g_earlyTimes = 0;

// The flash popup (flash()): one at a time; a newer message replaces it.
struct Toast {
    std::string title; std::vector<std::string> lines; bool failure = false; unsigned ms = 5000; ULONGLONG queuedAt = 0;
    bool progress = false;                       // progressStart(): a bar and a Cancel button, no time limit
    float fraction = -1;
    bool cancellable = true;
    std::string cancelLabel;
};
Toast g_toast;
Toast g_held;                                    // a flash() that came while a progress popup was up: shown after it
bool g_heldPending = false;
bool g_progActive = false;                       // g_toast is a progress popup (until progressEnd)
std::function<void()> g_progCancel;
CuRect g_toastBtnR{};
bool g_toastHotBtn = false, g_toastArmedBtn = false;
bool g_toastPending = false;                     // g_toast waits for a window to show in
Canvas* g_toastCanvas = nullptr;                 // the popup on screen
HWND g_toastOwner = nullptr;
ULONGLONG g_toastShownAt = 0;
bool g_toastHotClose = false, g_toastArmed = false;
CuRect g_toastCloseR{};
constexpr ULONGLONG kToastWaitMs = 60000;        // a message that found no window for this long is dropped: it would be stale
constexpr float kToastGap = 8;                   // between the flash popup and the "Restart needed" popup under it
constexpr float kBarGap = 8, kBarH = 6;          // the progress bar under the lines

// "Cubays is inactive on this Cubase build" (startInactive): an attention popup (attention()), put up kInactiveDelayMs after the
// start; it stays until its cross is pressed (Cubase's start-up windows come and go and take a popup they own with them, so it is
// shown again in the next window; a popup closed with its cross stays closed).
constexpr ULONGLONG kInactiveDelayMs = 8000;     // first showing, after the start
ULONGLONG g_inactiveAt = 0;                      // when to show it; 0 = not waiting
std::string g_inactiveRunning, g_inactiveSupported;

// The attention popup (attention()): items that stay until the cross closes the popup; several in one popup.
struct Attn { std::string key, title; std::vector<std::string> lines; std::string footer; };
constexpr size_t kMaxAttn = 4;                   // items shown at once; the rest is "and N more"
constexpr float kItemGap = 6;
std::vector<Attn> g_attn;
ULONGLONG g_attnLast = 0;                        // last item added: items this close together open as one popup
Canvas* g_attnCanvas = nullptr;
HWND g_attnOwner = nullptr;
bool g_attnHotClose = false, g_attnArmed = false;
CuRect g_attnCloseR{};
std::string g_attnShown;                         // what the popup was sized for

bool zh() { return !strcmp(i18n::uiLanguage(), "zh"); }
const char* T(const char* en, const char* zhs) { return zh() ? zhs : en; }

// ------------------------------------------------------------------ text
std::string nameOf(const Item& it)
{
    if (it.key == "core") return T("Cubays core", "Cubays 核心");
    if (it.key == "ui") return T("Cubays settings page", "Cubays 设置页面");
    return "Mod " + it.name;
}

std::string lineOf(const Item& it)
{
    if (it.how == Change::Fault) {          // the frame's name is for the log: it means nothing to a user
        std::string s = T("Cubays core error", "Cubays 核心出错");
        if (it.count > 1) s += zh() ? "（共 " + std::to_string(it.count) + " 次）" : " (" + std::to_string(it.count) + " times)";
        return s;
    }
    std::string n = nameOf(it);
    if (it.how == Change::Crashed) return n + T(" crashed", " 崩溃了");
    if (it.how == Change::CubaseFault)
        return T("A fault happened inside Cubase while ", "") + n + T(" had a dialog open", " 打开对话框期间，Cubase 内部出错");
    if (it.how == Change::Uninstalled) return n + T(" was uninstalled", " 已卸载");
    if (it.how == Change::TurnsOff) return n + T(" turns off after Cubase restarts", " 将在 Cubase 重启后关闭");
    return it.how == Change::Removed ? n + T(" was removed", " 已移除") : n + T(" was updated", " 已更新");
}

std::vector<std::string> announced()
{
    std::vector<std::string> r;
    size_t n = 0;
    for (auto& it : g_items) if (it.announced) ++n;
    size_t shown = 0;
    for (auto& it : g_items) {
        if (!it.announced) continue;
        if (n > kMaxRows && shown == kMaxRows - 1) {
            r.push_back(zh() ? "另有 " + std::to_string(n - shown) + " 项" : "and " + std::to_string(n - shown) + " more");
            break;
        }
        r.push_back(lineOf(it));
        ++shown;
    }
    bool unstable = g_unstableNote;                    // what an error means for the project, once
    for (auto& it : g_items) unstable |= it.announced && (it.how == Change::Crashed || it.how == Change::CubaseFault);
    if (unstable)
        r.push_back(T("Cubase is now unstable: saving makes a new version of the project.",
                      "Cubase 已进入不稳定状态：保存会另存为项目的新版本。"));
    return r;
}

std::string footer()
{
    const Item* one = nullptr;
    size_t n = 0;
    bool crashed = false;
    for (auto& it : g_items) if (it.announced) { one = &it; ++n; crashed |= it.how == Change::Crashed || it.how == Change::CubaseFault; }
    bool fault = std::any_of(g_items.begin(), g_items.end(), [](const Item& i) { return i.announced && i.how == Change::Fault; });
    if (crashed || fault) {                                       // first: the user's work is at stake
        if (!g_btnLabel.empty() && g_copyOffered) return T("Restart Cubase: you can save a copy of the project first.", "重启 Cubase：重启前可先保存项目副本。");
        return crashed ? T("Save, then restart Cubase.", "请保存，然后重启 Cubase。") : T("Restart Cubase to clear the error.", "重启 Cubase 以清除该错误。");
    }
    if (n != 1) return T("Restart Cubase to apply the changes.", "重启 Cubase 后生效。");
    if (one->how == Change::Removed) return T("Restart Cubase to unload it.", "重启 Cubase 后卸载。");
    if (one->how == Change::Uninstalled) return T("Restart Cubase to finish uninstalling it.", "重启 Cubase 后完成卸载。");
    if (one->how == Change::TurnsOff) return T("Restart Cubase to turn it off.", "重启 Cubase 后关闭它。");
    if (one->key.rfind("mod:", 0) == 0) return T("Restart Cubase to load the new version.", "重启 Cubase 后加载新版本。");
    return T("Restart Cubase to use the new version.", "重启 Cubase 后使用新版本。");
}

std::string fingerprint()
{
    std::string s = footer();
    for (auto& l : announced()) s += "\n" + l;
    return s;
}

// ------------------------------------------------------------------ popup
bool latched() { return g_latchUntil && GetTickCount64() < g_latchUntil; }

float contentHeight(size_t rows)
{
    return tabhost::kPaletteHead + kPadY + rows * kRow + kFootGap + kFootH + (g_btnLabel.empty() ? 0 : kBtnGap + kBtnH) + kPadY;
}

void paint(void*, CuCanvas c)
{
    auto* k = reinterpret_cast<Canvas*>(c);
    CuRect b = k->bounds();
    g_closeR = { b.w - 32, 6, 26, 24 };
    k->fillRect(b, style::color(CU_COL_BACKGROUND), tabhost::kPaletteRad);
    tabhost::paintPaletteHeader(k, T("Restart needed", "需要重启"), g_closeR, g_hotClose);

    float y = tabhost::kPaletteHead + kPadY;
    k->icon({ kPadX, y - 1, kIconW, kRow + 2 }, style::iconGlyph("warningIcon"), style::color(CU_COL_WARNING), 22);
    float x = kPadX + kIconW + 8;
    for (auto& l : announced()) {
        k->text({ x, y, b.w - x - kPadX, kRow }, l.c_str(), CU_FONT_LABEL, style::color(CU_COL_TEXT), CU_ALIGN_LEFT);
        y += kRow;
    }
    k->text({ x, y + kFootGap, b.w - x - kPadX, kFootH }, footer().c_str(), CU_FONT_SMALL, style::color(CU_COL_TEXT_DIM), CU_ALIGN_LEFT);
    if (!g_btnLabel.empty()) {
        float bw = std::max(kBtnMinW, k->measure(g_btnLabel.c_str(), CU_FONT_LABEL) + 2 * kBtnPad);
        g_btnR = { b.w - kPadX - bw, y + kFootGap + kFootH + kBtnGap, bw, kBtnH };
        tabhost::paintPaletteButton(k, g_btnR, g_btnLabel.c_str(), !g_restarting && !latched(), g_hotBtn, g_armedBtn && g_hotBtn);
    } else g_btnR = {};
    k->strokeRect(b, style::color(CU_COL_POPUP_BORDER), tabhost::kPaletteRad, 1);
}

void closeNow(const char* why = nullptr)
{
    if (!g_canvas) return;
    if (why) CU_LOGI("notice: closed (%s)", why);
    Canvas* k = g_canvas;
    k->closePopup();                             // its close handler clears g_canvas and releases
    g_canvas = nullptr;
}

void dismiss()
{
    g_dismissed = true;
    closeNow("closed with its cross");
}

bool inRect(CuRect r, CuPoint p) { return r.w > 0 && p.x >= r.x && p.y >= r.y && p.x < r.x + r.w && p.y < r.y + r.h; }

bool errorItems()
{
    return std::any_of(g_items.begin(), g_items.end(),
                       [](const Item& i) { return i.how == Change::Crashed || i.how == Change::Fault || i.how == Change::CubaseFault; });
}

// Whether the Restart button will ask about a copy now (askSaveCopy's first three exits are the ones that do not): a project
// Cubays can see is open and Cubase's question box is there. The footer says only what will happen.
bool copyOffered() { return cb::projectFileAvailable() && cb::activeRoot() && cb::alertAvailable(); }

// Cubase's own word for a button: in a Chinese UI its translator's text for the English key, ours when it has none; the
// English key itself in an English UI.
std::wstring cubaseWord(const wchar_t* en, const char* zhFallback)
{
    if (!zh()) return en;
    std::wstring t = i18n::cubaseTranslate(en);
    return t.empty() || t == en ? widen(zhFallback) : t;
}

bool samePath(const std::wstring& a, const std::wstring& b)
{
    return a.size() == b.size() && CompareStringOrdinal(a.c_str(), (int)a.size(), b.c_str(), (int)b.size(), TRUE) == CSTR_EQUAL;
}

enum class Copy { Saved, Failed, Cancelled };

// Saves the open project as a new file through Cubase's own command, so Cubase names and places it and the original
// project file is never written: Save New Version makes <name>-01.cpr next to it and the open project moves there; a project
// never saved has no file to version, so Cubase's Save As dialog asks where it goes. The command runs Cubase's dialog inside
// this call (it returns once the dialog is answered), so the result is judged after that, by the file alone: Saved = the open
// project now is a file that exists (and another one than before); no such file after a Save As dialog = the user cancelled it
// (Cancelled: not described as a failure); no file after Save New Version, or a Save As Cubase refused at once = Failed.
// `copy` = the file. (A Save As cancelled in Cubase's dialog returns -1, the same as a refused command.)
Copy saveCopy(std::wstring& copy)
{
    std::wstring before;
    bool hadFile = cb::activeProjectFile(before) && GetFileAttributesW(before.c_str()) != INVALID_FILE_ATTRIBUTES;   // a never-saved project has a planned path, no file
    const char* cmd = hadFile ? kSaveCopyCmd : kSaveAsCmd;
    CU_LOGI("notice: saving a copy of the project (%s%s)", cmd, hadFile ? "" : ", it has no file yet");
    ULONGLONG t0 = GetTickCount64();
    bool ran = keycmd::runCommand(kRestartCat, cmd);
    bool dialogShown = ran || GetTickCount64() - t0 >= 400;          // a refused command comes back at once, a dialog took the user's time
    std::wstring now;
    if (cb::activeProjectFile(now) && !now.empty() && !(hadFile && samePath(now, before)) &&
        GetFileAttributesW(now.c_str()) != INVALID_FILE_ATTRIBUTES) {   // a never-written project: Save As may write the planned path itself
        copy = now;
        return Copy::Saved;
    }
    return !hadFile && dialogShown ? Copy::Cancelled : Copy::Failed;
}

enum class Proceed { Restart, Stay };

// Puts Cubase into its unstable mode (the flag only) so that Cubase's own save question after Restart Application (a modified
// project, another open project) saves a new version, never over the project file. Kept when the restart then does not
// happen (Cancel at Cubase's question): after an error that is wanted, a possibly damaged state must not go over the
// project file, and the notice says so (g_unstableNote). Cubase gives no safe way to tell a cancelled restart from a slow
// answer (the command returns before its question is answered), so it is not taken back. False: not possible on this build.
bool protectProject()
{
    if (!cb::unstableAvailable()) {
        CU_LOGW("notice: Cubase's unstable mode is not available on this build - its own save question after the restart may write over the project file");
        return false;
    }
    if (!cb::cubaseUnstable()) {
        cb::setCubaseUnstable();
        g_unstableNote = true;
        CU_LOGI("notice: Cubase put into its unstable mode for the restart: its save question saves a new version");
    }
    return true;
}

// After an error: asks whether to save a copy of the open project before the restart (Cubase's own question box: Save a
// Copy / Don't Save / Cancel). Cancel, Esc, or a copy that could not be made and was not given up keeps Cubase running with
// the notice up, and changes nothing. Otherwise the project is protected (protectProject) before the restart goes on. What
// cannot be done on this build is not promised: the text says so, or the plain restart runs with a log line.
Proceed askSaveCopy()
{
    if (!cb::projectFileAvailable()) {                  // the open project cannot be read here: no copy to make, only protect
        CU_LOGW("notice: the open project cannot be read on this build - no copy question");
        protectProject();
        return Proceed::Restart;
    }
    if (!cb::activeRoot()) {                            // no project open (or none Cubays can see): nothing to copy, keep the flag as for the rest
        protectProject();
        return Proceed::Restart;
    }
    bool canProtect = cb::unstableAvailable();
    if (!cb::alertAvailable()) {
        CU_LOGW("notice: Cubase's question box is unavailable - restarting without the copy question");
        protectProject();
        return Proceed::Restart;
    }
    std::wstring text = widen(canProtect
        ? T("Cubays found an error. Save a copy of the project before restarting?\n\n"
            "The copy is saved next to the project as a new version; the project file itself is not changed.",
            "检测到错误。重启前要保存项目的副本吗？\n\n"
            "副本会作为新版本保存在项目旁边；项目文件本身不会被改动。")
        : T("Cubays found an error. Save a copy of the project before restarting?\n\n"
            "The copy is saved next to the project as a new version. If Cubase then asks to save the project itself, "
            "choose Don't Save to keep the file as it is.",
            "检测到错误。重启前要保存项目的副本吗？\n\n"
            "副本会作为新版本保存在项目旁边。此后若询问是否保存项目本身，请选择“不保存”以保持原文件不变。"));
    int a = cb::alertChoose(text.c_str(), widen(T("Save a Copy", "保存副本")).c_str(), cubaseWord(L"Don't Save", "不保存").c_str(),
                            cubaseWord(L"Cancel", "取消").c_str());
    CU_LOGI("notice: copy question answered %d (1 save a copy, 2 don't save, 3 cancel, 0 closed, -1 not shown)", a);
    if (a != 1 && a != 2) return Proceed::Stay;         // Cancel, Esc / X, or the box could not be shown: never restart on that
    if (a == 1) {
        std::wstring copy;
        Copy r = saveCopy(copy);
        if (r == Copy::Saved) CU_LOGI("notice: copy saved as %s", narrow(copy).c_str());
        else if (r == Copy::Cancelled) {
            CU_LOGI("notice: Save As was cancelled - no copy made, restart cancelled");
            return Proceed::Stay;
        } else {
            CU_LOGW("notice: the copy was not made");
            std::wstring fail = widen(T("The copy of the project could not be saved. Restart anyway?",
                                        "无法保存项目的副本。仍要重启吗？"));
            if (cb::alertChoose(fail.c_str(), widen(g_btnLabel).c_str(), cubaseWord(L"Cancel", "取消").c_str()) != 1) return Proceed::Stay;
        }
    }
    protectProject();
    return Proceed::Restart;
}

// Cubase's File > Restart Application. It asks to save a modified project first (a modal question, answered inside
// this call) and relaunches Cubase when it goes ahead; on Cancel the call returns and the notice stays. After an error
// (errorItems) the copy question comes first (askSaveCopy); without one nothing changes from 0.12.0.
void restartNow()
{
    if (g_restarting || latched() || g_btnLabel.empty()) return;     // a double click posts this twice
    g_restarting = true;
    if (g_canvas) g_canvas->invalidate();
    if (errorItems() && askSaveCopy() == Proceed::Stay) {
        g_restarting = false;
        CU_LOGI("notice: restart cancelled at the copy question");
        if (g_canvas) g_canvas->invalidate();
        return;
    }
    CU_LOGI("notice: Restart pressed - running %s / %s", kRestartCat, kRestartCmd);
    bool ok = keycmd::runCommand(kRestartCat, kRestartCmd);
    g_restarting = false;
    if (ok) g_latchUntil = GetTickCount64() + kLatchMs;
    else CU_LOGW("notice: the restart command could not be started");
    if (g_canvas) g_canvas->invalidate();
}

void mouse(void*, CuCanvas c, const CuMouseEvent* e)
{
    auto* k = reinterpret_cast<Canvas*>(c);
    bool in = inRect(g_closeR, e->pos);
    bool inBtn = inRect(g_btnR, e->pos);
    if (e->kind == CU_MOUSE_MOVE || e->kind == CU_MOUSE_LEAVE) {
        bool hot = e->kind != CU_MOUSE_LEAVE && in;
        bool hotB = e->kind != CU_MOUSE_LEAVE && inBtn;
        if (hot != g_hotClose || hotB != g_hotBtn) { g_hotClose = hot; g_hotBtn = hotB; k->invalidate(); }
        k->setCursor(0);
    } else if ((e->kind == CU_MOUSE_DOWN || e->kind == CU_MOUSE_DOUBLE) && e->buttons == CU_BUTTON_LEFT) {
        if (e->kind == CU_MOUSE_DOWN) {                    // a double click arms the cross only, never the button
            g_hotBtn = inBtn;
            g_armedBtn = inBtn;
        }
        g_armed = in;
        k->invalidate();
    } else if (e->kind == CU_MOUSE_UP && e->buttons == CU_BUTTON_LEFT) {
        bool hit = g_armed && in, hitBtn = g_armedBtn && inBtn;
        g_armed = g_armedBtn = false;
        k->invalidate();
        if (hit) postToUi([] { dismiss(); });    // not from inside the popup's own callback
        else if (hitBtn) postToUi([] { restartNow(); });
    }
}

// The window the popup belongs to: Cubase's own foreground window when it has one, else the largest
// visible top-level window of this process.
bool usable(HWND h)
{
    if (!h || !IsWindow(h) || !IsWindowVisible(h) || IsIconic(h)) return false;
    if (GetWindow(h, GW_OWNER)) return false;
    if (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return false;
    RECT r; GetWindowRect(h, &r);
    return r.right - r.left > 200 && r.bottom - r.top > 150;
}

struct Pick { HWND best = nullptr; long area = 0; };

BOOL CALLBACK enumPick(HWND h, LPARAM lp)
{
    auto* p = reinterpret_cast<Pick*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId() || !usable(h)) return TRUE;
    RECT r; GetWindowRect(h, &r);
    long a = (r.right - r.left) * (r.bottom - r.top);
    if (a > p->area) { p->area = a; p->best = h; }
    return TRUE;
}

HWND pickOwner()
{
    if (g_owner && usable(g_owner)) return g_owner;      // stays with its window while that lives
    if (HWND fg = GetForegroundWindow()) {
        HWND root = GetAncestor(fg, GA_ROOT);
        DWORD pid = 0;
        GetWindowThreadProcessId(root, &pid);
        if (pid == GetCurrentProcessId() && usable(root)) return root;
    }
    Pick p;
    EnumWindows(&enumPick, reinterpret_cast<LPARAM>(&p));
    return p.best;
}

// Size in DIPs for what `k` should show now.
void sizeFor(Canvas* k, float& w, float& h)
{
    float tw = k->measure(footer().c_str(), CU_FONT_SMALL);
    auto lines = announced();
    for (auto& l : lines) tw = std::max(tw, k->measure(l.c_str(), CU_FONT_LABEL));
    float bw = g_btnLabel.empty() ? 0 : std::max(kBtnMinW, k->measure(g_btnLabel.c_str(), CU_FONT_LABEL) + 2 * kBtnPad) + 2 * kPadX;
    w = std::clamp(std::max(kPadX + kIconW + 8 + tw + kPadX + 4, bw), kMinW, kMaxW);
    h = contentHeight(lines.size());
}

RECT placeRect(HWND owner, float sc, float w, float h)
{
    RECT wr{};
    GetWindowRect(owner, &wr);
    int pw = (int)std::lround(w * sc), ph = (int)std::lround(h * sc);
    int x = wr.right - pw - (int)std::lround(kMarginRight * sc);
    int y = wr.bottom - ph - (int)std::lround(kMarginBottom * sc);
    MONITORINFO mi{ sizeof mi };
    if (GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &mi)) {
        x = std::clamp<int>(x, mi.rcWork.left, std::max<int>(mi.rcWork.left, mi.rcWork.right - pw));
        y = std::clamp<int>(y, mi.rcWork.top, std::max<int>(mi.rcWork.top, mi.rcWork.bottom - ph));
    }
    return { x, y, x + pw, y + ph };
}

void show(HWND owner)
{
    auto b = std::make_shared<CanvasBinding>();
    b->owner = "cubays";
    b->cls.paint = paint;
    b->cls.mouse = mouse;
    auto* k = new Canvas(b);
    g_btnLabel = keycmd::commandLabel(kRestartCat, kRestartCmd);
    g_copyOffered = copyOffered();
    if (g_btnLabel.empty()) CU_LOGI("notice: no Restart button (%s / %s unavailable or without text, see the key commands lines)", kRestartCat, kRestartCmd);
    float w, h;
    sizeFor(k, w, h);
    POINT corner{ 0, 0 };
    RECT wr{};
    GetWindowRect(owner, &wr);
    corner = { wr.right - 1, wr.bottom - 1 };
    RECT r = placeRect(owner, Canvas::monitorScaleForPoint(corner), w, h);
    g_hotClose = g_armed = g_hotBtn = g_armedBtn = false;
    if (!k->attachPopup(owner, r, [k] { if (g_canvas == k) g_canvas = nullptr; k->release(); }, true)) { k->release(); return; }
    g_canvas = k;
    g_owner = GetAncestor(owner, GA_ROOT);
    g_shownText = fingerprint();
    g_loggedShape.clear();
    for (char c : g_shownText) if (c < '0' || c > '9') g_loggedShape += c;
    CU_LOGI("notice: shown (%s), restart button %s", g_shownText.c_str(), g_btnLabel.empty() ? "none" : g_btnLabel.c_str());
}

// Resize / move an open popup after its text or its window changed.
void follow(bool resize)
{
    if (!g_canvas || !g_canvas->hwnd() || !g_owner) return;
    float sc = g_canvas->scale() > 0.1f ? g_canvas->scale() : 1.f;
    float w, h;
    sizeFor(g_canvas, w, h);
    RECT r = placeRect(g_owner, sc, w, h);
    RECT cur{};
    GetWindowRect(g_canvas->hwnd(), &cur);
    if (cur.left == r.left && cur.top == r.top && cur.right == r.right && cur.bottom == r.bottom && !resize) return;
    SetWindowPos(g_canvas->hwnd(), nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    g_canvas->invalidate();
    if (resize) {
        g_shownText = fingerprint();
        std::string shape;
        for (char c : g_shownText) if (c < '0' || c > '9') shape += c;
        if (shape != g_loggedShape) { g_loggedShape = shape; CU_LOGI("notice: updated (%s)", g_shownText.c_str()); }   // not for a count ticking up
    }
}

// ------------------------------------------------------------------ flash popup
// Same frame as the restart notice (palette header, close cross), no button, shown without activation; it closes after
// its time, or with the cross. It sits in the corner, above the restart notice when that is up.
void paintToast(void*, CuCanvas c)
{
    auto* k = reinterpret_cast<Canvas*>(c);
    CuRect b = k->bounds();
    g_toastCloseR = { b.w - 32, 6, 26, 24 };
    k->fillRect(b, style::color(CU_COL_BACKGROUND), tabhost::kPaletteRad);
    tabhost::paintPaletteHeader(k, g_toast.title.c_str(), g_toastCloseR, g_toastHotClose);
    float y = tabhost::kPaletteHead + kPadY;
    k->icon({ kPadX, y - 1, kIconW, kRow + 2 }, style::iconGlyph(g_toast.failure ? "warningIcon" : "pluginIcon"),
            g_toast.failure ? style::color(CU_COL_WARNING) : style::color(CU_COL_ACCENT), 22);
    float x = kPadX + kIconW + 8;
    for (size_t i = 0; i < g_toast.lines.size(); ++i) {
        k->text({ x, y, b.w - x - kPadX, kRow }, g_toast.lines[i].c_str(), CU_FONT_LABEL,
                i == 0 ? style::color(CU_COL_TEXT) : style::color(CU_COL_TEXT_DIM), CU_ALIGN_LEFT);
        y += kRow;
    }
    g_toastBtnR = {};
    if (g_toast.progress) {                      // the bar, then Cancel
        y += kBarGap;
        CuRect track{ x, y, b.w - x - kPadX, kBarH };
        k->fillRect(track, style::color(CU_COL_FIELD_DEEP), kBarH / 2);
        if (g_toast.fraction > 0) {
            CuRect fill = track;
            fill.w = std::max(kBarH, track.w * std::min(1.f, g_toast.fraction));
            k->fillRect(fill, style::color(CU_COL_ACCENT), kBarH / 2);
        }
        float bw = std::max(kBtnMinW, k->measure(g_toast.cancelLabel.c_str(), CU_FONT_LABEL) + 2 * kBtnPad);
        g_toastBtnR = { b.w - kPadX - bw, y + kBarH + kBtnGap, bw, kBtnH };
        tabhost::paintPaletteButton(k, g_toastBtnR, g_toast.cancelLabel.c_str(), g_toast.cancellable, g_toastHotBtn,
                                    g_toastArmedBtn && g_toastHotBtn);
    }
    k->strokeRect(b, style::color(CU_COL_POPUP_BORDER), tabhost::kPaletteRad, 1);
}

void closeToast(const char* why = nullptr)
{
    if (!g_toastCanvas) return;
    if (why) CU_LOGI("notice: flash closed (%s)", why);
    Canvas* k = g_toastCanvas;
    k->closePopup();                             // its close handler clears g_toastCanvas and releases
    g_toastCanvas = nullptr;
}

// Cancel was pressed on the progress popup: once (the button goes dim), then the owner's handler runs.
void pressCancel()
{
    if (!g_progActive || !g_toast.cancellable) return;
    g_toast.cancellable = false;
    if (g_toastCanvas) g_toastCanvas->invalidate();
    CU_LOGI("notice: progress popup: Cancel pressed");
    if (g_progCancel) g_progCancel();
}

void mouseToast(void*, CuCanvas c, const CuMouseEvent* e)
{
    auto* k = reinterpret_cast<Canvas*>(c);
    bool in = inRect(g_toastCloseR, e->pos);
    bool inBtn = g_toast.progress && g_toast.cancellable && inRect(g_toastBtnR, e->pos);
    if (e->kind == CU_MOUSE_MOVE || e->kind == CU_MOUSE_LEAVE) {
        bool hot = e->kind != CU_MOUSE_LEAVE && in;
        bool hotB = e->kind != CU_MOUSE_LEAVE && inBtn;
        if (hot != g_toastHotClose || hotB != g_toastHotBtn) { g_toastHotClose = hot; g_toastHotBtn = hotB; k->invalidate(); }
        k->setCursor(0);
    } else if (e->kind == CU_MOUSE_DOWN && e->buttons == CU_BUTTON_LEFT) {
        g_toastArmed = in;
        g_toastHotBtn = g_toastArmedBtn = inBtn;
        k->invalidate();
    } else if (e->kind == CU_MOUSE_UP && e->buttons == CU_BUTTON_LEFT) {
        bool hit = g_toastArmed && in, hitBtn = g_toastArmedBtn && inBtn;
        g_toastArmed = g_toastArmedBtn = false;
        k->invalidate();
        if (hit) postToUi([] { closeToast("closed with its cross"); });   // not from inside the popup's own callback
        else if (hitBtn) postToUi([] { pressCancel(); });
    }
}

void sizeForToast(Canvas* k, float& w, float& h)
{
    float tw = k->measure(g_toast.title.c_str(), CU_FONT_LABEL) + 60;
    for (size_t i = 0; i < g_toast.lines.size(); ++i) {
        if (g_toast.progress && i > 0) break;    // the detail line changes all the time: the popup keeps its width
        tw = std::max(tw, k->measure(g_toast.lines[i].c_str(), CU_FONT_LABEL));
    }
    w = std::clamp(kPadX + kIconW + 8 + tw + kPadX + 4, kMinW, kMaxW);
    h = tabhost::kPaletteHead + kPadY + std::max<size_t>(g_toast.lines.size(), 1) * kRow + kPadY;
    if (g_toast.progress) h += kBarGap + kBarH + kBtnGap + kBtnH;
}

RECT placeToast(HWND owner, float sc, float w, float h)
{
    RECT r = placeRect(owner, sc, w, h);
    // The restart notice keeps the corner, the attention popup sits above it: the flash goes above both.
    int top = INT_MAX;
    for (Canvas* c : { g_canvas, g_attnCanvas })
        if (c && c->hwnd()) { RECT rn{}; GetWindowRect(c->hwnd(), &rn); top = std::min<int>(top, rn.top); }
    if (top != INT_MAX) {
        int ph = r.bottom - r.top, gap = (int)std::lround(kToastGap * sc);
        int bottom = top - gap;
        MONITORINFO mi{ sizeof mi };
        int minTop = GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &mi) ? mi.rcWork.top : 0;
        r.top = std::max<int>(minTop, bottom - ph);
        r.bottom = r.top + ph;
    }
    return r;
}

void showToast(HWND owner)
{
    auto b = std::make_shared<CanvasBinding>();
    b->owner = "cubays";
    b->cls.paint = paintToast;
    b->cls.mouse = mouseToast;
    auto* k = new Canvas(b);
    float w, h;
    sizeForToast(k, w, h);
    RECT wr{};
    GetWindowRect(owner, &wr);
    POINT corner{ wr.right - 1, wr.bottom - 1 };
    RECT r = placeToast(owner, Canvas::monitorScaleForPoint(corner), w, h);
    g_toastHotClose = g_toastArmed = g_toastHotBtn = g_toastArmedBtn = false;
    if (!k->attachPopup(owner, r, [k] { if (g_toastCanvas == k) g_toastCanvas = nullptr; k->release(); }, true)) { k->release(); return; }
    g_toastCanvas = k;
    g_toastOwner = GetAncestor(owner, GA_ROOT);
    g_toastShownAt = GetTickCount64();
    g_toastPending = false;
    CU_LOGI("notice: flash shown (%s: %s)", g_toast.title.c_str(), g_toast.lines.empty() ? "" : g_toast.lines[0].c_str());
}

void tickToast()
{
    if (g_toastCanvas) {
        if (!g_toast.progress && GetTickCount64() - g_toastShownAt >= g_toast.ms) { closeToast("time is up"); return; }
        if (!usable(g_toastOwner)) { closeToast("its window is gone or minimized"); return; }
        if (g_div % 8 == 0 && g_toastCanvas->hwnd()) {   // window moved, or the restart notice came or went
            float sc = g_toastCanvas->scale() > 0.1f ? g_toastCanvas->scale() : 1.f;
            float w, h;
            sizeForToast(g_toastCanvas, w, h);
            RECT r = placeToast(g_toastOwner, sc, w, h), cur{};
            GetWindowRect(g_toastCanvas->hwnd(), &cur);
            if (cur.left != r.left || cur.top != r.top || cur.right != r.right || cur.bottom != r.bottom) {
                SetWindowPos(g_toastCanvas->hwnd(), nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
                g_toastCanvas->invalidate();
            }
        }
        return;
    }
    if (!g_toastPending) return;
    if (!g_toast.progress && GetTickCount64() - g_toast.queuedAt >= kToastWaitMs) { g_toastPending = false; CU_LOGI("notice: flash dropped - no window to show it in"); return; }
    if (HWND owner = pickOwner()) showToast(owner);
}

// ------------------------------------------------------------------ attention popup
// Same frame again: header, warning icon, the items' lines (the first of an item in the text colour, the rest dim), a dim footer.
// No button: only the cross closes it, and then every item in it is done with. It sits in the corner, above the restart notice
// when that is up; the flash popup goes above it.
std::string attnTitle()
{
    for (auto& a : g_attn) if (a.title != g_attn.front().title) return T("Needs your attention", "需要留意");
    return g_attn.empty() ? std::string() : g_attn.front().title;     // all the same: that one
}

struct Row { std::string text; bool dim; float gapBefore; };

std::vector<Row> attnRows()
{
    std::vector<Row> r;
    for (size_t i = 0; i < g_attn.size(); ++i) {
        if (g_attn.size() > kMaxAttn && i == kMaxAttn - 1) {
            r.push_back({ zh() ? "另有 " + std::to_string(g_attn.size() - i) + " 项" : "and " + std::to_string(g_attn.size() - i) + " more", false, kItemGap });
            break;
        }
        for (size_t j = 0; j < g_attn[i].lines.size(); ++j) r.push_back({ g_attn[i].lines[j], j > 0, j == 0 && i > 0 ? kItemGap : 0 });
    }
    return r;
}

std::string attnFooter()
{
    return g_attn.empty() ? std::string() : g_attn.front().footer;
}

std::string attnFingerprint()
{
    std::string s = attnTitle() + "\n" + attnFooter();
    for (auto& r : attnRows()) s += "\n" + r.text;
    return s;
}

void paintAttn(void*, CuCanvas c)
{
    auto* k = reinterpret_cast<Canvas*>(c);
    CuRect b = k->bounds();
    g_attnCloseR = { b.w - 32, 6, 26, 24 };
    k->fillRect(b, style::color(CU_COL_BACKGROUND), tabhost::kPaletteRad);
    tabhost::paintPaletteHeader(k, attnTitle().c_str(), g_attnCloseR, g_attnHotClose);
    float y = tabhost::kPaletteHead + kPadY;
    k->icon({ kPadX, y - 1, kIconW, kRow + 2 }, style::iconGlyph("warningIcon"), style::color(CU_COL_WARNING), 22);
    float x = kPadX + kIconW + 8;
    for (auto& r : attnRows()) {
        y += r.gapBefore;
        k->text({ x, y, b.w - x - kPadX, kRow }, r.text.c_str(), CU_FONT_LABEL, r.dim ? style::color(CU_COL_TEXT_DIM) : style::color(CU_COL_TEXT), CU_ALIGN_LEFT);
        y += kRow;
    }
    k->text({ x, y + kFootGap, b.w - x - kPadX, kFootH }, attnFooter().c_str(), CU_FONT_SMALL, style::color(CU_COL_TEXT_DIM), CU_ALIGN_LEFT);
    k->strokeRect(b, style::color(CU_COL_POPUP_BORDER), tabhost::kPaletteRad, 1);
}

void closeAttn(const char* why = nullptr)
{
    if (!g_attnCanvas) return;
    if (why) CU_LOGI("notice: attention popup closed (%s)", why);
    Canvas* k = g_attnCanvas;
    k->closePopup();                             // its close handler clears g_attnCanvas and releases
    g_attnCanvas = nullptr;
}

void dismissAttn()
{
    CU_LOGI("notice: attention popup closed with its cross (%zu item(s) done)", g_attn.size());
    g_attn.clear();
    closeAttn();
}

void mouseAttn(void*, CuCanvas c, const CuMouseEvent* e)
{
    auto* k = reinterpret_cast<Canvas*>(c);
    bool in = inRect(g_attnCloseR, e->pos);
    if (e->kind == CU_MOUSE_MOVE || e->kind == CU_MOUSE_LEAVE) {
        bool hot = e->kind != CU_MOUSE_LEAVE && in;
        if (hot != g_attnHotClose) { g_attnHotClose = hot; k->invalidate(); }
        k->setCursor(0);
    } else if (e->kind == CU_MOUSE_DOWN && e->buttons == CU_BUTTON_LEFT) {
        g_attnArmed = in;
        k->invalidate();
    } else if (e->kind == CU_MOUSE_UP && e->buttons == CU_BUTTON_LEFT) {
        bool hit = g_attnArmed && in;
        g_attnArmed = false;
        k->invalidate();
        if (hit) postToUi([] { dismissAttn(); });   // not from inside the popup's own callback
    }
}

void sizeForAttn(Canvas* k, float& w, float& h)
{
    float tw = std::max(k->measure(attnTitle().c_str(), CU_FONT_LABEL) + 60, k->measure(attnFooter().c_str(), CU_FONT_SMALL));
    auto rows = attnRows();
    float gaps = 0;
    for (auto& r : rows) {
        tw = std::max(tw, k->measure(r.text.c_str(), CU_FONT_LABEL));
        gaps += r.gapBefore;
    }
    w = std::clamp(kPadX + kIconW + 8 + tw + kPadX + 4, kMinW, kMaxW);
    h = tabhost::kPaletteHead + kPadY + std::max<size_t>(rows.size(), 1) * kRow + gaps + kFootGap + kFootH + kPadY;
}

RECT placeAttn(HWND owner, float sc, float w, float h)
{
    RECT r = placeRect(owner, sc, w, h);
    if (g_canvas && g_canvas->hwnd()) {             // the restart notice keeps the corner
        RECT rn{};
        GetWindowRect(g_canvas->hwnd(), &rn);
        int ph = r.bottom - r.top, gap = (int)std::lround(kToastGap * sc);
        MONITORINFO mi{ sizeof mi };
        int minTop = GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &mi) ? mi.rcWork.top : 0;
        r.top = std::max<int>(minTop, rn.top - gap - ph);
        r.bottom = r.top + ph;
    }
    return r;
}

void showAttn(HWND owner)
{
    auto b = std::make_shared<CanvasBinding>();
    b->owner = "cubays";
    b->cls.paint = paintAttn;
    b->cls.mouse = mouseAttn;
    auto* k = new Canvas(b);
    float w, h;
    sizeForAttn(k, w, h);
    RECT wr{};
    GetWindowRect(owner, &wr);
    POINT corner{ wr.right - 1, wr.bottom - 1 };
    RECT r = placeAttn(owner, Canvas::monitorScaleForPoint(corner), w, h);
    g_attnHotClose = g_attnArmed = false;
    if (!k->attachPopup(owner, r, [k] { if (g_attnCanvas == k) g_attnCanvas = nullptr; k->release(); }, true)) { k->release(); return; }
    g_attnCanvas = k;
    g_attnOwner = GetAncestor(owner, GA_ROOT);
    g_attnShown = attnFingerprint();
    CU_LOGI("notice: attention popup shown (%s)", attnTitle().c_str());
}

// Resize / move an open popup after its text or its window changed.
void followAttn(bool resize)
{
    if (!g_attnCanvas || !g_attnCanvas->hwnd() || !g_attnOwner) return;
    float sc = g_attnCanvas->scale() > 0.1f ? g_attnCanvas->scale() : 1.f;
    float w, h;
    sizeForAttn(g_attnCanvas, w, h);
    RECT r = placeAttn(g_attnOwner, sc, w, h), cur{};
    GetWindowRect(g_attnCanvas->hwnd(), &cur);
    if (cur.left == r.left && cur.top == r.top && cur.right == r.right && cur.bottom == r.bottom && !resize) return;
    SetWindowPos(g_attnCanvas->hwnd(), nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    g_attnCanvas->invalidate();
    if (resize) { g_attnShown = attnFingerprint(); CU_LOGI("notice: attention popup updated (%zu item(s))", g_attn.size()); }
}

void tickAttn()
{
    if (g_attn.empty()) { closeAttn("nothing left"); return; }
    if (g_attnCanvas) {
        if (attnFingerprint() != g_attnShown) followAttn(true);
        else if (g_div % 8 == 0) { if (usable(g_attnOwner)) followAttn(false); else closeAttn("its window is gone or minimized"); }   // shown again in the next window
        return;
    }
    if (GetTickCount64() - g_attnLast < kSettleMs) return;      // more may come together
    if (HWND owner = pickOwner()) showAttn(owner);
}

// The one way in (attention() passes the UI language, the inactive notice the Windows one: Cubase's cannot be read there).
void attentionIn(const std::string& key, const std::string& title, const std::vector<std::string>& lines, bool z)
{
    if (g_stopped) return;
    for (auto& a : g_attn) if (a.key == key) return;               // already there, not yet closed
    g_attn.push_back({ key, title, lines,
                       z ? "需要你点右上角的叉关闭，不会自动消失。" : "Stays until you close it with the cross." });
    g_attnLast = GetTickCount64();
    CU_LOGI("notice: attention %s: %s", key.c_str(), lines.empty() ? title.c_str() : lines[0].c_str());
}

// ------------------------------------------------------------------ installed core
struct FileId {
    bool ok = false;
    ULONGLONG size = 0, mtime = 0;
    bool operator==(const FileId& o) const { return ok == o.ok && size == o.size && mtime == o.mtime; }
};

FileId idOf(const std::wstring& p)
{
    FileId f;
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a)) return f;
    f.ok = true;
    f.size = ((ULONGLONG)a.nFileSizeHigh << 32) | a.nFileSizeLow;
    f.mtime = ((ULONGLONG)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
    return f;
}

bool contentHash(const std::wstring& p, ULONGLONG& out)
{
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    ULONGLONG x = 1469598103934665603ull;       // FNV-1a
    std::vector<unsigned char> buf(1 << 16);
    DWORD n = 0;
    bool ok = true;
    for (;;) {
        if (!ReadFile(h, buf.data(), (DWORD)buf.size(), &n, nullptr)) { ok = false; break; }
        if (!n) break;
        for (DWORD i = 0; i < n; ++i) { x ^= buf[i]; x *= 1099511628211ull; }
    }
    CloseHandle(h);
    out = x;
    return ok;
}

std::wstring g_running, g_installed;             // the shadow copy this Cubase runs, and the file install.ps1 replaces
FileId g_last, g_evaluated;                      // installed file: last poll, last judged

// The core is run from a shadow copy of the installed file (stub.cpp), so a newer install never reaches this
// Cubase before a restart. Same content = nothing to restart for (a re-install of the running build).
void checkCore()
{
    if (g_installed.empty()) return;
    FileId now = idOf(g_installed);
    if (!(now == g_last)) { g_last = now; return; }              // still being written: judge once it held for a poll
    if (now == g_evaluated) return;
    g_evaluated = now;
    bool differs = false;
    if (now.ok) {
        ULONGLONG a = 0, b = 0;
        differs = contentHash(g_installed, a) && contentHash(g_running, b) && a != b;
    }
    if (differs) report("core", "", Change::Updated);
    else withdraw("core");
    manager::refresh();
}

void tick()
{
    ++g_div;
    if (g_inactiveAt && GetTickCount64() >= g_inactiveAt) {
        g_inactiveAt = 0;
        // Without a map the Cubase language cannot be read (i18n is not up): the Windows UI language decides, as style.cpp's fonts do.
        bool z = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE;
        inactive::Text t = inactive::text(z, g_inactiveRunning, g_inactiveSupported);
        attentionIn("inactive", t.title, t.lines, z);
    }
    tickAttn();
    tickToast();
    if (g_div % 30 == 0) checkCore();
    if (g_div % 15 == 0 && errorItems()) g_copyOffered = copyOffered();
    if (g_latchUntil && !latched()) { g_latchUntil = 0; if (g_canvas) g_canvas->invalidate(); }   // the button is back on

    bool fresh = false, any = false;
    for (auto& it : g_items) { fresh |= !it.announced; any |= it.announced; }
    if (fresh && GetTickCount64() - g_lastReport >= kSettleMs) {
        for (auto& it : g_items) it.announced = true;
        g_dismissed = false;                                     // a new change is worth showing again
        any = true;
    }
    if (!any || g_dismissed) { closeNow(g_dismissed ? "dismissed" : "nothing left to announce"); return; }
    if (g_canvas) {
        if (fingerprint() != g_shownText) follow(true);
        else if (g_div % 8 == 0) { if (usable(g_owner)) follow(false); else closeNow("its window is gone or minimized"); }   // window moved, or gone
        return;
    }
    if (HWND owner = pickOwner()) show(owner);                   // no window yet / minimized: tried again next tick
}

} // namespace

void start()
{
    wchar_t self[MAX_PATH]{};
    GetModuleFileNameW(selfModule(), self, MAX_PATH);
    g_running = self;
    g_installed = dataDir() + L"\\runtime\\CubaysCore.dll";
    if (!_wcsicmp(g_running.c_str(), g_installed.c_str())) g_installed.clear();   // loaded in place (dev): nothing to compare
    g_stopped = false;
    if (!g_tickerId) g_tickerId = addTicker(&tick);
    if (g_earlyTimes && g_tickerId) {                // a core fault before this point (a runtime start step): shown now
        std::string where = g_earlyWhere;
        int times = g_earlyTimes;
        g_earlyWhere.clear();
        g_earlyTimes = 0;
        reportFault(where, times);
    }
}

void startInactive(const std::string& running, const std::string& supported)
{
    start();
    g_installed.clear();                         // nothing runs on this build: there is no core update to restart for
    g_inactiveRunning = running;
    g_inactiveSupported = supported;
    g_inactiveAt = GetTickCount64() + kInactiveDelayMs;
    CU_LOGI("notice: Cubays is inactive on Cubase %s (supports %s), the notice shows in %llu s", running.c_str(), supported.c_str(),
            kInactiveDelayMs / 1000);
}

void stop()
{
    g_stopped = true;
    g_inactiveAt = 0;
    g_toastPending = false;
    g_progActive = false;
    g_heldPending = false;
    g_progCancel = nullptr;
    closeToast();
    closeAttn();
    g_attn.clear();
    if (g_tickerId) { removeTicker(g_tickerId); g_tickerId = 0; }
    closeNow();
}

void report(const std::string& key, const std::string& name, Change how)
{
    for (auto& it : g_items) if (it.key == key) return;
    g_items.push_back({ key, name, how, false });
    g_latchUntil = 0;                            // a new change: the button is worth pressing again
    g_lastReport = GetTickCount64();
    if (how == Change::Crashed || how == Change::CubaseFault) CU_LOGI("notice: %s, Cubase unstable: save and restart", key.c_str());
    else if (how == Change::Uninstalled) CU_LOGI("notice: %s uninstalled, its files go at the next start", key.c_str());
    else if (how == Change::TurnsOff) CU_LOGI("notice: %s switched off, it stops at the next start", key.c_str());
    else CU_LOGI("notice: %s %s on disk, restart Cubase to apply", key.c_str(), how == Change::Removed ? "removed" : "changed");
}

void attention(const std::string& key, const std::string& title, const std::vector<std::string>& lines)
{
    attentionIn(key, title, lines, zh());
}

void flash(const std::string& title, const std::vector<std::string>& lines, bool failure, unsigned ms)
{
    if (!g_tickerId) { CU_LOGI("notice: flash not shown (the notice is not running): %s", lines.empty() ? title.c_str() : lines[0].c_str()); return; }
    if (g_progActive) {                          // the progress popup keeps its place; this one shows when it ends
        g_held = { title, lines, failure, ms ? ms : 5000, 0 };
        g_heldPending = true;
        return;
    }
    closeToast();                                // a newer message replaces the one on screen
    g_toast = { title, lines, failure, ms ? ms : 5000, GetTickCount64() };
    g_toastPending = true;
}

void progressStart(const std::string& title, const std::string& line, const std::string& detail, float fraction,
                   std::function<void()> onCancel)
{
    if (!g_tickerId) { CU_LOGI("notice: progress not shown (the notice is not running): %s", line.c_str()); return; }
    closeToast();
    g_toast = { title, { line, detail }, false, 0, GetTickCount64() };
    g_toast.progress = true;
    g_toast.fraction = fraction;
    g_toast.cancellable = true;
    g_toast.cancelLabel = narrow(cubaseWord(L"Cancel", "取消"));
    g_progCancel = std::move(onCancel);
    g_progActive = true;
    g_toastPending = true;
    g_heldPending = false;
}

void progressUpdate(const std::string& line, const std::string& detail, float fraction)
{
    if (!g_progActive) return;
    g_toast.lines = { line, detail };
    g_toast.fraction = fraction;
    if (g_toastCanvas) g_toastCanvas->invalidate();
}

void progressEnd()
{
    if (!g_progActive) return;
    g_progActive = false;
    g_progCancel = nullptr;
    g_toastPending = false;
    closeToast("progress ended");
    g_toast.progress = false;
    if (g_heldPending) {                         // what was said meanwhile
        g_held.queuedAt = GetTickCount64();
        g_toast = g_held;
        g_toastPending = true;
        g_heldPending = false;
    }
}

bool progressActive() { return g_progActive; }

void reportFault(const std::string& where, int times)
{
    if (!g_tickerId) {                           // not running yet: kept for start(); stopping: dropped
        if (!g_stopped) { g_earlyWhere = where; g_earlyTimes += std::max(times, 1); }
        return;
    }
    for (auto& it : g_items) {
        if (it.how != Change::Fault) continue;
        it.count += std::max(times, 1);          // the same fault again: only its count; the button stays as it is (the quit window)
        it.name = where;
        return;
    }
    Item f{ "fault", where, Change::Fault, false };
    f.count = std::max(times, 1);
    g_items.push_back(f);
    g_latchUntil = 0;                            // a new error: the button is worth pressing again
    g_lastReport = GetTickCount64();
    CU_LOGI("notice: core fault in %s, restart Cubase to clear it", where.c_str());
}

void withdraw(const std::string& key)
{
    auto it = std::find_if(g_items.begin(), g_items.end(), [&](const Item& i) { return i.key == key; });
    if (it == g_items.end()) return;
    g_items.erase(it);
    CU_LOGI("notice: %s withdrawn (no restart needed for it now)", key.c_str());
}

bool errorPending() { return errorItems(); }

bool coreOrUiPending()
{
    for (auto& it : g_items) if (it.key == "core" || it.key == "ui") return true;
    return false;
}

} // namespace cucu::notice
