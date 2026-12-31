// Core service "cubays.exp.popup" v1 (sdk/include/cubays/service_popup.h): passive popup canvases over Cubase's views, and
// the keys they take. What decides: service_popup_logic.h.
//
// A key is taken where Cubase's own message loop picks it up, before anything is made of it: the message becomes an empty one,
// and the canvas gets a message of its own. The hook is there only while a popup is open or a key it took is still down.
#include <windows.h>
#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <cubays/service_popup.h>
#include "canvas.h"
#include "cubase.h"
#include "log.h"
#include "runtime.h"
#include "service_checks.h"
#include "service_logic.h"
#include "service_popup_host.h"
#include "service_popup_logic.h"
#include "service_song_host.h"
#include "symbols.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

namespace cucu::service::popup {
namespace {

struct Box { int32_t l, t, r, b; };
struct {
    int32_t getWindow = 0;
    double* (*toWindow)(void* view, double* point) = nullptr;
    const Box* (*getBounds)(void* view) = nullptr;
    uint8_t (*getVisibleRect)(void* view, Box* out) = nullptr;
} a;

struct Popup {
    uint64_t    no = 0;
    Canvas*     canvas = nullptr;
    std::string mod;
    uint32_t    flags = 0;
    HWND        root = nullptr;                              // the window it stands over
    std::vector<uint32_t> keys;
    Px          at;
    bool        shown = false;
};
std::vector<Popup> g_open;                                   // the oldest first
Keys g_keys;
HHOOK g_hook = nullptr;
uint64_t g_next = 1;
bool g_stopped = false;

Popup* find(uint64_t no)
{
    const auto it = std::find_if(g_open.begin(), g_open.end(), [&](const Popup& p) { return p.no == no; });
    return it == g_open.end() ? nullptr : &*it;
}
Popup* find(CuCanvas c)
{
    const auto it = std::find_if(g_open.begin(), g_open.end(), [&](const Popup& p) { return reinterpret_cast<CuCanvas>(p.canvas) == c; });
    return it == g_open.end() ? nullptr : &*it;
}

// --- keys ---------------------------------------------------------------------------------------------------------------

std::vector<Choice> mayTake(HWND focus)
{
    std::vector<Choice> all;
    const HWND root = GetAncestor(focus, GA_ROOT);
    for (const Popup& p : g_open) if (p.shown && p.root == root) all.push_back({ p.no, p.keys });
    if (all.empty() || !song::keysReachCubase(focus)) return {};
    GUITHREADINFO gi{ sizeof gi };
    if (GetGUIThreadInfo(GetCurrentThreadId(), &gi) && (gi.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE))) return {};
    return popupOpen() == 1 || dialogOpen() == 1 ? std::vector<Choice>{} : all;
}

bool take(const MSG& m)
{
    const uint32_t vk = static_cast<uint32_t>(m.wParam);
    if (m.message == WM_KEYUP || m.message == WM_SYSKEYUP) return g_keys.up(vk);
    const auto down = [](int key) { return GetKeyState(key) < 0; };
    const Press press{ vk, (m.lParam >> 24 & 1) != 0, (m.lParam >> 30 & 1) != 0,
                       m.message == WM_SYSKEYDOWN || down(VK_CONTROL) || down(VK_SHIFT) || down(VK_MENU) || down(VK_LWIN) || down(VK_RWIN) };
    const Keys::Answer answer = g_keys.down(press, [&] { return mayTake(m.hwnd); });
    if (Popup* p = answer.popup ? find(answer.popup) : nullptr) p->canvas->postKey(vk);
    return answer.taken;
}

void pressedOutside(HWND hwnd)
{
    for (const Popup& p : g_open)
        if (p.flags & CU_POPUP_CLOSE_ON_PRESS && p.canvas->hwnd() != hwnd) p.canvas->postClose();
}

void unhookWhenIdle()
{
    if (g_hook && (g_stopped || (g_open.empty() && !g_keys.any()))) UnhookWindowsHookEx(std::exchange(g_hook, nullptr));
}

LRESULT CALLBACK onMessage(int code, WPARAM wp, LPARAM lp)
{
    if (MSG* m = reinterpret_cast<MSG*>(lp); code == HC_ACTION && wp == PM_REMOVE && m) {
        switch (m->message) {
        case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP:
            if (take(*m)) m->message = WM_NULL;
            unhookWhenIdle();
            break;
        case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN: case WM_NCLBUTTONDOWN: case WM_NCRBUTTONDOWN:
        case WM_LBUTTONDBLCLK: case WM_RBUTTONDBLCLK: case WM_MBUTTONDBLCLK:
            pressedOutside(m->hwnd);
            break;
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

// --- places -------------------------------------------------------------------------------------------------------------

template <class T> bool guarded(T f) { return runGuarded([](void* p) { (*static_cast<T*>(p))(); }, &f); }

struct Window {
    HWND   hwnd = nullptr;                                   // the one Cubase draws in, a child of the frame for a project window
    double scale = 0;                                        // pixels for one unit of Cubase's
    double x = 0, y = 0;                                     // where the view begins in it, in Cubase's units
    double w = 0, h = 0;
};

bool windowOf(void* view, Window& out)
{
    void* window = nullptr;
    if (!view || !cb::isTypeOfCached(view, "UView") || !guarded([&] { window = cb::vcall<void*>(view, a.getWindow); }) || !window) return false;
    out.hwnd = static_cast<HWND>(cb::windowHandle(window));
    RECT rc{};
    Box all{};
    double p[2] = {};
    if (!out.hwnd || !GetClientRect(out.hwnd, &rc) || !guarded([&] { all = *a.getBounds(window); a.toWindow(view, p); })) return false;
    out.w = all.r - all.l;
    out.h = all.b - all.t;
    out.x = p[0];
    out.y = p[1];
    out.scale = out.w > 0 ? rc.right / out.w : 0;
    return out.scale > 0.3 && out.scale < 10 && std::isfinite(out.x) && std::isfinite(out.y);
}

int placeFor(const Window& win, const CuRect& rect, Px& out)
{
    POINT origin{ 0, 0 };
    ClientToScreen(win.hwnd, &origin);
    const auto at = [&](double scale) { return placed(origin.x + (win.x + rect.x) * win.scale, origin.y + (win.y + rect.y) * win.scale, rect.w, rect.h, scale); };
    const UINT dpi = GetDpiForWindow(win.hwnd);
    const auto first = at(dpi ? dpi / 96.0 : win.scale);
    if (!first) return CU_POPUP_BAD_ARG;
    out = *first;
    MONITORINFO mi{ sizeof mi };
    const RECT r{ out.l, out.t, out.r, out.b };
    if (!GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi)) return CU_POPUP_OK;
    // It is kept on that monitor and draws at its scale: that is its size, whatever Cubase's units are, and Cubase's window may
    // belong to the monitor beside it.
    if (const auto there = at(Canvas::monitorScaleForPoint({ (mi.rcWork.left + mi.rcWork.right) / 2, (mi.rcWork.top + mi.rcWork.bottom) / 2 }))) out = *there;
    out = keptIn(out, { mi.rcWork.left, mi.rcWork.top, mi.rcWork.right, mi.rcWork.bottom });
    return CU_POPUP_OK;
}

bool empty(const CuRect& r) { return !(r.w > 0 && r.h > 0); }

void show(Popup& p, const Px& at, bool shown)
{
    HWND h = p.canvas->hwnd();
    if (!h || (p.shown == shown && (!shown || p.at == at))) return;
    p.shown = shown;
    if (shown) p.at = at;
    if (shown) SetWindowPos(h, nullptr, at.l, at.t, at.r - at.l, at.b - at.t, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    else ShowWindow(h, SW_HIDE);
}

// --- the table ----------------------------------------------------------------------------------------------------------

void ended(Canvas* c)
{
    const auto it = std::find_if(g_open.begin(), g_open.end(), [&](const Popup& p) { return p.canvas == c; });
    if (it != g_open.end()) {
        g_keys.closed(it->no);
        g_open.erase(it);
    }
    unhookWhenIdle();
    c->release();
}

// From one window of Cubase to another: nothing happens while another program is in front, or a dialog holds the window.
void giveFocus(HWND root)
{
    const HWND active = GetActiveWindow();
    if (active && active != root && IsWindowEnabled(root)) SetActiveWindow(root);
}

int svcOpen(const CuHost* self, const CuPopupDesc* d, CuCanvas* out)
{
    if (out) *out = nullptr;
    std::string mod;
    if (!onUiThread() || !d || !out || d->structSize < sizeof(CuPopupDesc) || !d->canvas || d->keyCount < 0 || d->keyCount > CU_POPUP_KEYS_MAX
        || (d->keyCount && !d->keys) || !liveHostId(self, mod)) return CU_POPUP_BAD_ARG;
    if (g_stopped) return CU_POPUP_FAILED;
    Window win;
    if (!windowOf(d->view, win)) return CU_POPUP_NO_VIEW;
    const bool shown = !empty(d->rect);
    POINT corner{ 0, 0 };                                    // not shown yet: made where the window is, for the scale of its monitor
    ClientToScreen(win.hwnd, &corner);
    Px at{ corner.x, corner.y, corner.x + 1, corner.y + 1 };
    if (shown) if (const int r = placeFor(win, d->rect, at)) return r;
    if (!g_hook) g_hook = SetWindowsHookExW(WH_GETMESSAGE, &onMessage, nullptr, GetCurrentThreadId());
    if (!g_hook) { CU_LOGE("cubays.exp.popup: no message hook (error %lu)", GetLastError()); return CU_POPUP_FAILED; }

    auto b = std::make_shared<CanvasBinding>();
    b->owner = mod;
    b->cls = *d->canvas;
    auto* c = new Canvas(b);                                 // `created` runs here; our reference
    g_open.push_back({ g_next++, c, mod, d->flags, GetAncestor(win.hwnd, GA_ROOT), { d->keys, d->keys + d->keyCount }, at, shown });
    if (!c->attachPopup(win.hwnd, { at.l, at.t, at.r, at.b }, [c] { ended(c); }, true, false)) { ended(c); return CU_POPUP_FAILED; }
    if (!shown) ShowWindow(c->hwnd(), SW_HIDE);
    if (d->flags & CU_POPUP_FOCUS_WINDOW) giveFocus(GetAncestor(win.hwnd, GA_ROOT));
    *out = reinterpret_cast<CuCanvas>(c);
    return CU_POPUP_OK;
}

int svcPlace(const CuHost* self, CuCanvas popup, CuView view, const CuRect* rect)
{
    std::string mod;
    if (!onUiThread() || !rect || !liveHostId(self, mod)) return CU_POPUP_BAD_ARG;
    Popup* p = find(popup);
    if (!p || p->mod != mod) return CU_POPUP_BAD_ARG;
    if (empty(*rect)) { show(*p, {}, false); return CU_POPUP_OK; }
    Window win;
    if (!windowOf(view, win) || GetAncestor(win.hwnd, GA_ROOT) != p->root) return CU_POPUP_NO_VIEW;
    Px at;
    if (const int r = placeFor(win, *rect, at)) return r;
    show(*p, at, true);
    return CU_POPUP_OK;
}

int svcClose(const CuHost* self, CuCanvas popup)
{
    std::string mod;
    if (!onUiThread() || !liveHostId(self, mod)) return CU_POPUP_BAD_ARG;
    Popup* p = find(popup);
    if (!p || p->mod != mod) return CU_POPUP_BAD_ARG;
    p->canvas->closePopup();
    return CU_POPUP_OK;
}

int svcSpace(CuView view, CuRect* shown, CuRect* window)
{
    if (!onUiThread()) return CU_POPUP_BAD_ARG;
    if (shown) *shown = {};
    if (window) *window = {};
    Window win;
    if (!windowOf(view, win)) return CU_POPUP_NO_VIEW;
    Box b{};
    bool any = false;
    if (!guarded([&] { any = a.getVisibleRect(view, &b) != 0; })) return CU_POPUP_NO_VIEW;
    if (shown && any && b.r > b.l && b.b > b.t)
        *shown = { static_cast<float>(b.l), static_cast<float>(b.t), static_cast<float>(b.r - b.l), static_cast<float>(b.b - b.t) };
    if (window) *window = { static_cast<float>(-win.x), static_cast<float>(-win.y), static_cast<float>(win.w), static_cast<float>(win.h) };
    return CU_POPUP_OK;
}

CuPopupApi g_table = { CU_POPUP_API_VERSION, (uint32_t)sizeof(CuPopupApi), 0, 0, svcOpen, svcPlace, svcClose, svcSpace };

const void* init(std::string& why)
{
    a.toWindow = sym::fn<decltype(a.toWindow)>("UView::toWindow");
    a.getBounds = sym::fn<decltype(a.getBounds)>("UView::getBounds");
    a.getVisibleRect = sym::fn<decltype(a.getVisibleRect)>("UView::getVisibleRect");
    if (!a.toWindow || !a.getBounds || !a.getVisibleRect) { why = "missing symbols of UView"; return nullptr; }
    return requireOff("UView.vslot.getWindow", a.getWindow, why) && checkVtable(hooks::vtableOf(".?AVUView@Steinberg@@", 0), a.getWindow, "UView", why) ? &g_table : nullptr;
}

template <class Which> void closeAll(Which which)
{
    std::vector<uint64_t> all;                               // closing one can close another: its class hears of it
    for (const Popup& p : g_open) if (which(p)) all.push_back(p.no);
    for (const uint64_t no : all) if (Popup* p = find(no)) p->canvas->closePopup();
}

void modGone(const std::string& mod, bool) { closeAll([&](const Popup& p) { return p.mod == mod; }); }
void modGoes(const std::string& mod) { modGone(mod, false); }

void stop()
{
    g_stopped = true;
    closeAll([](const Popup&) { return true; });
    unhookWhenIdle();
}

} // namespace

bool isPopup(HWND window)
{
    return window && std::any_of(g_open.begin(), g_open.end(), [&](const Popup& p) { return p.canvas->hwnd() == window; });
}

} // namespace cucu::service::popup

namespace cucu::service {

extern const Desc kPopupService = {
    CU_SVC_POPUP_NAME, CU_POPUP_API_VERSION, true, popup::init, popup::modGone, popup::stop, nullptr, popup::modGoes,
};

} // namespace cucu::service
