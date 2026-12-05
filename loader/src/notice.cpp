// "Restart Cubase" notice (see notice.h). Cubase has no non-modal message control: its AlertBox is modal and its
// own "Restart" push switch (warningIcon in sequencer.warning) lives in Settings only. So the notice is Cubase's
// palette popup (PopupPaletteFrame: title tab, double rule, close cross - the frame of Set up Tabs) carrying that
// switch's warning glyph, shown without activation. Text follows Cubase's UI language.
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>
#include "canvas.h"
#include "i18n.h"
#include "log.h"
#include "manager.h"
#include "notice.h"
#include "runtime.h"
#include "style.h"
#include "tabhost.h"

namespace cucu::notice {

namespace {

struct Item { std::string key, name; Change how; bool announced = false; };

constexpr ULONGLONG kSettleMs = 1000;            // reports this close together become one notice
constexpr float kMinW = 300, kMaxW = 560;
constexpr float kPadX = 14, kIconW = 26, kRow = 20, kFootGap = 8, kFootH = 18, kPadY = 12;
constexpr float kMarginRight = 20, kMarginBottom = 44;   // from the window's lower right edge: clear of its status line
constexpr size_t kMaxRows = 5;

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
std::string g_shownText;                         // what the popup was sized for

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
    std::string n = nameOf(it);
    if (it.how == Change::Crashed) return n + T(" crashed", " 崩溃了");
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
    for (auto& it : g_items)
        if (it.announced && it.how == Change::Crashed) {   // what the crash means for the project, once
            r.push_back(T("Cubase is now unstable: saving makes a new version of the project.",
                          "Cubase 已进入不稳定状态：保存会另存为项目的新版本。"));
            break;
        }
    return r;
}

std::string footer()
{
    const Item* one = nullptr;
    size_t n = 0;
    bool crashed = false;
    for (auto& it : g_items) if (it.announced) { one = &it; ++n; crashed |= it.how == Change::Crashed; }
    if (crashed) return T("Save, then restart Cubase.", "请保存，然后重启 Cubase。");   // first: the user's work is at stake
    if (n != 1) return T("Restart Cubase to apply the changes.", "重启 Cubase 后生效。");
    if (one->how == Change::Removed) return T("Restart Cubase to unload it.", "重启 Cubase 后卸载。");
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
float contentHeight(size_t rows) { return tabhost::kPaletteHead + kPadY + rows * kRow + kFootGap + kFootH + kPadY; }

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
    k->strokeRect(b, style::color(CU_COL_POPUP_BORDER), tabhost::kPaletteRad, 1);
}

void closeNow()
{
    if (!g_canvas) return;
    Canvas* k = g_canvas;
    k->closePopup();                             // its close handler clears g_canvas and releases
    g_canvas = nullptr;
}

void dismiss()
{
    g_dismissed = true;
    closeNow();
}

void mouse(void*, CuCanvas c, const CuMouseEvent* e)
{
    auto* k = reinterpret_cast<Canvas*>(c);
    bool in = e->pos.x >= g_closeR.x && e->pos.y >= g_closeR.y && e->pos.x < g_closeR.x + g_closeR.w && e->pos.y < g_closeR.y + g_closeR.h;
    if (e->kind == CU_MOUSE_MOVE || e->kind == CU_MOUSE_LEAVE) {
        bool hot = e->kind != CU_MOUSE_LEAVE && in;
        if (hot != g_hotClose) { g_hotClose = hot; k->invalidate(); }
        k->setCursor(0);
    } else if ((e->kind == CU_MOUSE_DOWN || e->kind == CU_MOUSE_DOUBLE) && e->buttons == CU_BUTTON_LEFT) {
        g_armed = in;
    } else if (e->kind == CU_MOUSE_UP && e->buttons == CU_BUTTON_LEFT) {
        bool hit = g_armed && in;
        g_armed = false;
        if (hit) postToUi([] { dismiss(); });    // not from inside the popup's own callback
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
    w = std::clamp(kPadX + kIconW + 8 + tw + kPadX + 4, kMinW, kMaxW);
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
    float w, h;
    sizeFor(k, w, h);
    POINT corner{ 0, 0 };
    RECT wr{};
    GetWindowRect(owner, &wr);
    corner = { wr.right - 1, wr.bottom - 1 };
    RECT r = placeRect(owner, Canvas::monitorScaleForPoint(corner), w, h);
    g_hotClose = g_armed = false;
    if (!k->attachPopup(owner, r, [k] { if (g_canvas == k) g_canvas = nullptr; k->release(); }, true)) { k->release(); return; }
    g_canvas = k;
    g_owner = GetAncestor(owner, GA_ROOT);
    g_shownText = fingerprint();
    CU_LOGI("notice: shown (%s)", g_shownText.c_str());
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
    if (resize) { g_shownText = fingerprint(); CU_LOGI("notice: updated (%s)", g_shownText.c_str()); }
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
    if (g_div % 30 == 0) checkCore();

    bool fresh = false, any = false;
    for (auto& it : g_items) { fresh |= !it.announced; any |= it.announced; }
    if (fresh && GetTickCount64() - g_lastReport >= kSettleMs) {
        for (auto& it : g_items) it.announced = true;
        g_dismissed = false;                                     // a new change is worth showing again
        any = true;
    }
    if (!any || g_dismissed) { closeNow(); return; }
    if (g_canvas) {
        if (fingerprint() != g_shownText) follow(true);
        else if (g_div % 8 == 0) { if (usable(g_owner)) follow(false); else closeNow(); }   // window moved, or gone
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
    if (!g_tickerId) g_tickerId = addTicker(&tick);
}

void stop()
{
    if (g_tickerId) { removeTicker(g_tickerId); g_tickerId = 0; }
    closeNow();
}

void report(const std::string& key, const std::string& name, Change how)
{
    for (auto& it : g_items) if (it.key == key) return;
    g_items.push_back({ key, name, how, false });
    g_lastReport = GetTickCount64();
    if (how == Change::Crashed) CU_LOGI("notice: %s, Cubase unstable: save and restart", key.c_str());
    else CU_LOGI("notice: %s %s on disk, restart Cubase to apply", key.c_str(), how == Change::Removed ? "removed" : "changed");
}

void withdraw(const std::string& key)
{
    auto it = std::find_if(g_items.begin(), g_items.end(), [&](const Item& i) { return i.key == key; });
    if (it == g_items.end()) return;
    g_items.erase(it);
    CU_LOGI("notice: %s is the running one again", key.c_str());
}

bool coreOrUiPending()
{
    for (auto& it : g_items) if (it.key == "core" || it.key == "ui") return true;
    return false;
}

} // namespace cucu::notice
