// Text input for fields a mod draws on a docked canvas (textinput.h).
#include <windows.h>
#include <imm.h>
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include "canvas.h"
#include "log.h"
#include "mods.h"
#include "runtime.h"
#include "textinput.h"
#include "textinput_logic.h"

#pragma comment(lib, "imm32.lib")

namespace cucu::textinput {

namespace {

// The sink's class: the name Cubase's key pre-dispatch skips, registered for the core's
// module only (an application-local class wins over the system class for that module), with the core's own procedure.
constexpr wchar_t kSinkClass[] = L"Edit";
constexpr wchar_t kParkClass[] = L"CubaysTextInputPark";   // hidden top-level: the sink's parent while no canvas has it
constexpr UINT kMsgEnd = WM_APP + 0x51;                     // to the sink: wParam session, lParam End (observe())
constexpr UINT kMsgEvict = WM_APP + 0x52;                   // to the sink: input is off, move the focus off the sink
constexpr UINT_PTR kCheckTimer = 0xC7A1;                    // on the park window, while input is on or the sink has the focus
constexpr UINT_PTR kTeardownTimer = 0xC7A2;                 // on the park window: stop() ran under the sink's procedure (I8)
constexpr UINT kCheckMs = 50;

struct State {
    Canvas* canvas = nullptr;   // input is on for this canvas (null: off)
    HWND canvasHwnd = nullptr;
    HWND root = nullptr;        // Cubase's window the canvas is in
    std::string owner;          // the canvas's mod
    uint32_t session = 0;       // which begin this is (a posted end names the one it was meant for)
    CuRect caret{ 0, 0, 1, 16 };   // canvas DIPs
    bool endPosted = false;     // observe() posted an end for this session
    bool replaceLogged = false; // EM_REPLACESEL seen this session (logged once, never delivered)
};

State g;                        // the one state (I4); UI thread only
HWND g_sink = nullptr;
HWND g_park = nullptr;
HWND g_lastRoot = nullptr;      // Cubase's window of the last input: the focus goes there when the sink still has it
bool g_sinkClass = false, g_parkClass = false;
bool g_stopped = false;
HWND g_returnTo = nullptr;      // endInput(Mod) is giving the focus back to this canvas window
bool g_timer = false;
int g_depth = 0;                // sinkProc frames on the stack: the sink is never destroyed under one (I8)
bool g_traceHid[256]{};         // debug trace: the key's last press was hidden, so are its repeats and its release
bool g_sinkClear = false;       // the sink's window region is empty: only then may its client rect be wider than the caret
uint32_t g_sessions = 0;

LRESULT CALLBACK sinkProc(HWND h, UINT msg, WPARAM wp, LPARAM lp);
LRESULT CALLBACK parkProc(HWND h, UINT msg, WPARAM wp, LPARAM lp);

std::string className(HWND h)
{
    wchar_t c[64]{};
    if (!h || !GetClassNameW(h, c, 64)) return "-";
    return narrow(c);
}

// Focus and foreground as the process sees them (GetFocus / GetForegroundWindow) and as the window manager has them
// for this thread (GetGUIThreadInfo): evidence for the log, the two differ under a virtual-input test tool.
std::string focusText()
{
    HWND f = GetFocus(), fg = GetForegroundWindow();
    GUITHREADINFO gi{ sizeof gi };
    GetGUIThreadInfo(GetCurrentThreadId(), &gi);
    char buf[320];
    snprintf(buf, sizeof buf, "focus %p (%s), foreground %p (%s), thread focus %p (%s) active %p", (void*)f,
             className(f).c_str(), (void*)fg, className(fg).c_str(), (void*)gi.hwndFocus, className(gi.hwndFocus).c_str(),
             (void*)gi.hwndActive);
    return buf;
}

bool rootUsable(HWND root)
{
    return root && IsWindow(root) && IsWindowEnabled(root) && GetActiveWindow() == root;
}

bool foregroundOurs()
{
    HWND fg = GetForegroundWindow();
    if (!fg) return true;           // between two activations: the focus check decides
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

// Another window of Cubase took the activation (a plug-in editor, a second project window): the focus left with it on
// a real desktop; this catches it where the focus change was not delivered.
bool rootActive(HWND root)
{
    HWND a = GetActiveWindow();
    return !a || a == root;         // between two activations: the focus check decides
}

void syncTimer()
{
    if (!g_park) return;
    bool need = !g_stopped && (g.canvas || (g_sink && GetFocus() == g_sink));
    if (need && !g_timer) g_timer = SetTimer(g_park, kCheckTimer, kCheckMs, nullptr) != 0;
    else if (!need && g_timer) { KillTimer(g_park, kCheckTimer); g_timer = false; }
}

bool ensureWindows()
{
    if (g_sink && IsWindow(g_sink)) return true;
    g_sink = nullptr;
    HINSTANCE inst = selfModule();
    if (!g_parkClass) {
        WNDCLASSEXW wc{ sizeof wc };
        wc.lpfnWndProc = parkProc;
        wc.hInstance = inst;
        wc.lpszClassName = kParkClass;
        g_parkClass = RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    }
    if (!g_sinkClass) {
        WNDCLASSEXW wc{ sizeof wc };
        wc.lpfnWndProc = sinkProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursor(nullptr, IDC_IBEAM);
        wc.lpszClassName = kSinkClass;
        g_sinkClass = RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    }
    if (!g_parkClass || !g_sinkClass) {
        CU_LOGE("text input: window classes not registered (%lu)", GetLastError());
        return false;
    }
    if (!g_park || !IsWindow(g_park))
        g_park = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kParkClass, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                                 inst, nullptr);
    if (!g_park) { CU_LOGE("text input: park window not created (%lu)", GetLastError()); return false; }
    g_sink = CreateWindowExW(0, kSinkClass, L"", WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 0, 0, g_park, nullptr, inst, nullptr);
    if (!g_sink) { CU_LOGE("text input: sink window not created (%lu)", GetLastError()); return false; }
    // The class Cubase reads, and the procedure that runs: ours, never the system Edit control.
    if (className(g_sink) != "Edit" || GetWindowLongPtrW(g_sink, GWLP_WNDPROC) != reinterpret_cast<LONG_PTR>(&sinkProc)) {
        CU_LOGE("text input: sink window is class %s with another procedure - not used", className(g_sink).c_str());
        DestroyWindow(g_sink);
        g_sink = nullptr;
        return false;
    }
    // An empty window region: the sink has a client rect (place()) but no visible pixel, so it never paints, never covers
    // the canvas (WS_CLIPCHILDREN leaves nothing out) and never takes a mouse hit. Without it the sink stays caret-sized.
    HRGN none = CreateRectRgn(0, 0, 0, 0);
    g_sinkClear = none && SetWindowRgn(g_sink, none, FALSE);
    if (!g_sinkClear) {
        CU_LOGW("text input: the sink's empty window region was not set (%lu) - it stays caret-sized, so an IME may not "
                "show its composition", GetLastError());
        if (none) DeleteObject(none);
    }
    CU_LOGI("text input: sink window %p (class Edit, core procedure)", (void*)g_sink);
    return true;
}

// The sink's client rect starts at the caret so the IME puts its composition window there and its candidate list below
// the caret rect; a hidden system caret at the same place serves tools that read the caret (GetGUIThreadInfo). The text
// services (CUAS, msctf) place their composition window at the composition point only while that point lies in the client
// rect of the input context's window (else at their default spot: registry DefaultCompositionWindow, the screen origin by
// default), and lay the composition string out up to that rect's right edge, showing nothing when not one character fits:
// so the rect is a composition wide (compositionPx). Its window region is empty (ensureWindows), so the size shows
// nowhere; without that region it stays the caret's size.
void place()
{
    if (!g.canvas || !g_sink) return;
    float scale = Canvas::safeScale(g.canvas);
    PxRect r = caretPx(g.caret.x, g.caret.y, g.caret.w, g.caret.h, scale);
    int w = r.w;
    long room = -1;
    if (g_sinkClear) {
        POINT at{ r.x, r.y };
        MapWindowPoints(g.canvasHwnd, nullptr, &at, 1);
        MONITORINFO mi{ sizeof mi };
        room = GetMonitorInfoW(MonitorFromPoint(at, MONITOR_DEFAULTTONEAREST), &mi) ? mi.rcWork.right - at.x : LONG_MAX;
        w = compositionPx(r.w, scale, (int)std::min<long>(room, INT_MAX));
    }
    SetWindowPos(g_sink, nullptr, r.x, r.y, w, r.h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW | SWP_SHOWWINDOW);
    if (logMinLevel() <= Level::Debug) {
        RECT cr{};
        GetClientRect(g_sink, &cr);
        POINT at{ 0, 0 };
        ClientToScreen(g_sink, &at);
        CU_LOGD("text input: IME composition point %ld,%ld (screen px), sink client %ldx%ld (caret %dx%d, room to the "
                "work area's right edge %ld, empty region %d), point in client %d, candidates below y %ld",
                at.x, at.y, cr.right, cr.bottom, r.w, r.h, room, g_sinkClear ? 1 : 0, PtInRect(&cr, POINT{ 0, 0 }) ? 1 : 0,
                at.y + r.h);
    }
    if (HIMC himc = ImmGetContext(g_sink)) {
        COMPOSITIONFORM cf{};
        cf.dwStyle = CFS_POINT;
        cf.ptCurrentPos = { 0, 0 };
        ImmSetCompositionWindow(himc, &cf);
        CANDIDATEFORM cand{};
        cand.dwIndex = 0;
        cand.dwStyle = CFS_EXCLUDE;
        cand.ptCurrentPos = { 0, r.h };
        cand.rcArea = { 0, 0, r.w, r.h };
        ImmSetCandidateWindow(himc, &cand);
        LOGFONTW lf{};
        lf.lfHeight = -std::max(10, (int)std::lround(12.f * scale));
        lf.lfCharSet = DEFAULT_CHARSET;
        wcsncpy_s(lf.lfFaceName, L"Segoe UI", _TRUNCATE);
        ImmSetCompositionFontW(himc, &lf);
        ImmReleaseContext(g_sink, himc);
    }
    if (GetFocus() == g_sink) {
        CreateCaret(g_sink, nullptr, 1, r.h);   // never shown: the mod draws its own caret
        SetCaretPos(0, 0);
    }
}

bool composing()
{
    bool on = false;
    if (HIMC himc = g_sink ? ImmGetContext(g_sink) : nullptr) {
        on = ImmGetCompositionStringW(himc, GCS_COMPSTR, nullptr, 0) > 0;
        ImmReleaseContext(g_sink, himc);
    }
    return on;
}

void cancelComposition()
{
    if (HIMC himc = g_sink ? ImmGetContext(g_sink) : nullptr) {
        if (ImmGetCompositionStringW(himc, GCS_COMPSTR, nullptr, 0) > 0) {
            ImmNotifyIME(himc, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
            CU_LOGI("text input: open composition cancelled");
        }
        ImmReleaseContext(g_sink, himc);
    }
}

// The sink leaves a canvas whose window is going (it would be destroyed with it, maybe under its own procedure: I8).
void park()
{
    if (!g_sink || !g_park || GetParent(g_sink) == g_park) return;
    if (GetFocus() == g_sink) {
        // Never hide a focused sink under the canvas: Windows would hand the focus to the going canvas (its WM_SETFOCUS).
        HWND root = GetAncestor(g_sink, GA_ROOT);
        SetFocus(rootUsable(root) ? root : nullptr);
    }
    SetParent(g_sink, g_park);
    SetWindowPos(g_sink, nullptr, 0, 0, 0, 0, SWP_HIDEWINDOW | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
}

// The sink is hidden whenever it does not have the focus (input off, or the focus left it).
void hideSink()
{
    if (g_sink && GetFocus() != g_sink && IsWindowVisible(g_sink))
        SetWindowPos(g_sink, nullptr, 0, 0, 0, 0, SWP_HIDEWINDOW | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
}

void endInput(End why)
{
    if (!g.canvas) return;
    State s = std::move(g);
    g = State{};
    bool sinkFocused = g_sink && GetFocus() == g_sink;
    bool canvasOk = Canvas::isAlive(s.canvas) && !s.canvas->isDying() && s.canvas->hwnd() == s.canvasHwnd &&
                    s.canvasHwnd && IsWindowVisible(s.canvasHwnd);
    EndPlan p = planEnd(why, sinkFocused, rootUsable(s.root), canvasOk);
    cancelComposition();
    if (p.focus == FocusTo::Canvas) {
        g_returnTo = s.canvasHwnd;
        SetFocus(s.canvasHwnd);
        g_returnTo = nullptr;
    } else if (p.focus == FocusTo::Root) {
        SetFocus(s.root);
    }
    hideSink();
    if (p.park) park();
    CU_LOGI("[%s] text input: end (%s) on canvas %p, focus to %s; %s", s.owner.c_str(), endName(why), (void*)s.canvas,
            p.focus == FocusTo::Canvas ? "the canvas" : p.focus == FocusTo::Root ? "Cubase's window" : "unchanged",
            focusText().c_str());
    if (p.notifyMod && Canvas::isAlive(s.canvas)) s.canvas->textInputEnded();
    syncTimer();
}

void evict()
{
    if (g.canvas || !g_sink || GetFocus() != g_sink) return;
    HWND root = GetAncestor(g_sink, GA_ROOT);
    if (root == g_park) root = g_lastRoot;
    if (evictTo(rootUsable(root)) == FocusTo::Root) {
        SetFocus(root);
        CU_LOGI("text input: the sink had the focus with input off - moved to Cubase's window; %s", focusText().c_str());
    }
    hideSink();
}

// Input never began (begin() failed after it set the state): no end, the class hears nothing, the sink goes.
void abandon()
{
    g = State{};
    hideSink();
    evict();
    syncTimer();
}

// The timer check (I5 safety net): what the focus, observer and canvas paths did not see ends input here.
void check()
{
    if (g.canvas) {
        Health h;
        h.canvasAlive = Canvas::isAlive(g.canvas) && !g.canvas->isDying() && g.canvas->hwnd() == g.canvasHwnd;
        if (h.canvasAlive) {
            CanvasBinding* b = g.canvas->binding();
            h.ownerFaulted = !b || b->placeholder || faultedImage(g.owner) != nullptr;
            h.canvasVisible = g.canvas->visible();
        }
        h.rootEnabled = g.root && IsWindow(g.root) && IsWindowEnabled(g.root);
        GUITHREADINFO gi{ sizeof gi };
        h.inMenu = GetGUIThreadInfo(GetCurrentThreadId(), &gi) &&
                   (gi.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE)) != 0;
        h.foregroundOurs = foregroundOurs();
        h.rootActive = rootActive(g.root);
        h.sinkFocused = g_sink && GetFocus() == g_sink;
        End why;
        if (tickEnds(h, why)) endInput(why);
    } else {
        evict();
    }
    syncTimer();
}

// The Unicode text a sink message carries, to the canvas as its own WM_CHARs (the canvas pairs surrogates). Copied first,
// and only into the session it arrived for: the class may end input or move it to another canvas on any character.
void deliverText(const wchar_t* s, size_t n)
{
    std::wstring text(s, n);
    uint32_t sess = g.session;
    for (wchar_t u : text) {
        if (!g.canvas || g.session != sess || !u) break;
        if (u >= 32) g.canvas->textInputKey(WM_CHAR, u, 0);
    }
}

// Does this press type text (textinput_logic typesText; for the debug key trace)? The keyboard state of the message
// (GetKeyboardState), without touching the dead-key state (ToUnicodeEx flag 4, Windows 10 1607+).
bool pressTypes(WPARAM vk, LPARAM lp)
{
    BYTE ks[256];
    if (!GetKeyboardState(ks)) return false;
    wchar_t buf[8];
    int n = ToUnicodeEx((UINT)vk, (UINT)((lp >> 16) & 0x1FF), ks, buf, 8, 4, GetKeyboardLayout(0));
    bool produces = n < 0 || (n > 0 && buf[0] >= 0x20 && buf[0] != 0x7F);   // n < 0: a dead key, the next press types
    return typesText(produces, (ks[VK_CONTROL] & 0x80) != 0, (ks[VK_MENU] & 0x80) != 0);
}

// One key message at the sink, for the debug log: the key (never one that types a character: traceHidesKey; `typed`: the
// press typed into the field), the key the IME took (VK_PROCESSKEY: ImmGetVirtualKey), the modifiers as the message saw
// them (GetKeyState) and as Cubase's key commands read them now (GetAsyncKeyState), an open composition, and what became
// of it.
void traceKey(HWND h, UINT msg, WPARAM wp, LPARAM lp, bool typed, const char* outcome)
{
    auto down = [](int vk, bool async) { return ((async ? GetAsyncKeyState(vk) : GetKeyState(vk)) & 0x8000) != 0; };
    const bool press = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
    const bool ime = wp == VK_PROCESSKEY;
    TraceKey t;
    t.vk = ime ? ImmGetVirtualKey(h) : (UINT)wp;
    t.ctrl = down(VK_CONTROL, false);
    t.alt = down(VK_MENU, false) || (lp & (1 << 29)) != 0;
    t.extended = (lp & (1 << 24)) != 0;
    bool& hid = g_traceHid[t.vk & 0xFF];
    t.typed = traceTyped(typed, hid, press, (lp & (1 << 30)) != 0);
    const bool hide = traceHidesKey(t);
    hid = press && hide;
    char key[32];
    if (hide) snprintf(key, sizeof key, "%s(char)", ime ? "0xE5 ime key " : "");
    else snprintf(key, sizeof key, "%s0x%02X", ime ? "0xE5 ime key " : "", (unsigned)t.vk);
    CU_LOGD("text input: key msg 0x%X vk %s; ctrl %d%d shift %d%d alt %d%d (message / now); composing %d; %s", msg, key,
            t.ctrl, down(VK_CONTROL, true), down(VK_SHIFT, false), down(VK_SHIFT, true), t.alt, down(VK_MENU, true),
            composing() ? 1 : 0, outcome);
}

// Every key at the sink is the field's, as in Cubase's own text fields (His decision, 2026-12-15): the class's key
// callback sees WM_KEYDOWN / WM_KEYUP, the text comes as WM_CHAR, and no key goes on to Cubase - its key commands and
// F-keys wait until input ends (Esc / Enter / a click elsewhere).
LRESULT onKey(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    bool consumed = false;
    if (g.canvas && (msg == WM_KEYDOWN || msg == WM_KEYUP)) consumed = g.canvas->textInputKey(msg, wp, lp);
    if (logMinLevel() <= Level::Debug) {
        bool typed = msg == WM_KEYDOWN && pressTypes(wp, lp);
        traceKey(h, msg, wp, lp, typed,
                 consumed ? "used by the mod" : !g.canvas ? "dropped (input off)" : typed ? "types text"
                 : wp == VK_PROCESSKEY ? "the IME's" : "kept from Cubase");
    }
    if (!g.canvas && GetFocus() == h) PostMessageW(h, kMsgEvict, 0, 0);
    return 0;
}

LRESULT CALLBACK sinkProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    struct Depth { Depth() { ++g_depth; } ~Depth() { --g_depth; } } depth;
    switch (msg) {
    case WM_GETDLGCODE: return DLGC_WANTALLKEYS | DLGC_WANTCHARS;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: ValidateRect(h, nullptr); return 0;
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_SETFOCUS:
        if (!g.canvas) { PostMessageW(h, kMsgEvict, 0, 0); syncTimer(); return 0; }
        place();
        return 0;
    case WM_KILLFOCUS:
        DestroyCaret();
        if (g.canvas && (HWND)wp != h) endInput(End::FocusLost);
        return 0;
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYDOWN:
    case WM_SYSKEYUP:
        return onKey(h, msg, wp, lp);
    case WM_CHAR:
        if (g.canvas) g.canvas->textInputKey(msg, wp, lp);
        return 0;
    case WM_DEADCHAR:
    case WM_SYSCHAR:          // Alt+letter: no menu while the field has input
    case WM_SYSDEADCHAR:
        return 0;
    case WM_UNICHAR: {
        if (wp == UNICODE_NOCHAR) return TRUE;
        if (g.canvas && wp >= 0x20 && wp <= 0x10FFFF) {
            wchar_t u[2];
            size_t n = 1;
            if (wp >= 0x10000) { u[0] = (wchar_t)(0xD800 + ((wp - 0x10000) >> 10)); u[1] = (wchar_t)(0xDC00 + ((wp - 0x10000) & 0x3FF)); n = 2; }
            else u[0] = (wchar_t)wp;
            deliverText(u, n);
        }
        return FALSE;
    }
    case EM_REPLACESEL:
        // A text service that treats the "Edit" class as an edit control could send its text this way; the contract
        // delivers text only as WM_CHAR / WM_IME_CHAR (no buffer to replace a span in). Logged once per session, no text:
        // a real IME hand test shows whether any text service uses it.
        if (g.canvas && !g.replaceLogged) {
            g.replaceLogged = true;
            CU_LOGI("[%s] text input: EM_REPLACESEL from a text service ignored (composing %d)", g.owner.c_str(), composing() ? 1 : 0);
        }
        return 0;
    case WM_IME_SETCONTEXT:
    case WM_IME_STARTCOMPOSITION:
        place();
        return DefWindowProcW(h, msg, wp, lp);
    case WM_IME_NOTIFY:
        if (wp == IMN_OPENCANDIDATE || wp == IMN_CHANGECANDIDATE) place();
        return DefWindowProcW(h, msg, wp, lp);
    case WM_IME_CHAR:
        // DefWindowProcW turns it into WM_CHAR (above); after the end it is dropped like any text.
        return g.canvas ? DefWindowProcW(h, msg, wp, lp) : 0;
    case WM_CONTEXTMENU:
    case WM_SYSCOMMAND:       // never a menu loop under the sink
        return 0;
    case kMsgEnd:
        if (postedEndApplies((uint32_t)wp, g.session, g.canvas != nullptr)) endInput(static_cast<End>(lp));
        return 0;
    case kMsgEvict:
        evict();
        syncTimer();
        return 0;
    case WM_CLOSE:            // only the core destroys the sink (teardown)
        return 0;
    case WM_NCDESTROY:
        if (g_sink == h) {
            g_sink = nullptr;
            if (g.canvas) {
                CU_LOGW("[%s] text input: sink window destroyed with input on - input off", g.owner.c_str());
                g = State{};
            }
        }
        break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// The windows and classes go (stop(); never under the sink's own procedure: I8).
void teardown()
{
    if (g_park && g_timer) KillTimer(g_park, kCheckTimer);
    g_timer = false;
    if (g_sink) DestroyWindow(g_sink);                    // WM_NCDESTROY clears g_sink
    g_sink = nullptr;
    if (g_park) { DestroyWindow(g_park); g_park = nullptr; }
    if (g_sinkClass) g_sinkClass = !UnregisterClassW(kSinkClass, selfModule());
    if (g_parkClass) g_parkClass = !UnregisterClassW(kParkClass, selfModule());
}

LRESULT CALLBACK parkProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_TIMER && wp == kCheckTimer) { check(); return 0; }
    if (msg == WM_TIMER && wp == kTeardownTimer) {
        if (g_depth == 0) { KillTimer(h, kTeardownTimer); teardown(); }
        return 0;
    }
    if (msg == WM_NCDESTROY && g_park == h) { g_park = nullptr; g_timer = false; }
    return DefWindowProcW(h, msg, wp, lp);
}

// Why input cannot begin on `c` now (null: it can); its window and Cubase's window when it can.
const char* refusal(Canvas* c, HWND& ch, HWND& root)
{
    ch = c->hwnd();
    root = nullptr;
    CanvasBinding* b = c->binding();
    if (!ch || !IsWindow(ch) || !b) return "the canvas has no window";
    root = GetAncestor(ch, GA_ROOT);
    if (c->isWindowCanvas() || c->isPopup()) return "a window canvas or popup (Cubase never takes its keys)";
    if (b->placeholder || faultedImage(b->owner)) return "its mod is not running";
    if (!c->visible()) return "the canvas is hidden";
    if (!rootUsable(root)) return "Cubase's window is not the active, enabled window";
    return nullptr;
}

// A reference on the canvas while mod code runs under begin() (the previous class's focus(c, 0), the canvas's own
// WM_KILLFOCUS): it may close the view, but `c` stays valid memory until begin() returns.
struct Hold {
    Canvas* c;
    explicit Hold(Canvas* p) : c(p && !p->isDying() ? p : nullptr) { if (c) c->addRef(); }
    ~Hold() { if (c) c->release(); }
    Hold(const Hold&) = delete;
    Hold& operator=(const Hold&) = delete;
};

int begin(Canvas* c, const CuRect* caret)
{
    if (!c || !Canvas::isAlive(c) || c->isDying()) return 0;
    if (g.canvas == c) {                                  // the caret moved
        if (caret) g.caret = *caret;
        place();
        return 1;
    }
    HWND ch = nullptr, root = nullptr;
    if (const char* no = refusal(c, ch, root)) {
        CU_LOGD("[%s] text input: not begun on canvas %p: %s", c->binding() ? c->binding()->owner.c_str() : "?", (void*)c, no);
        return 0;                                         // nothing changed (the contract's 0)
    }
    if (!ensureWindows()) return 0;                       // before ending another canvas's input: a failure changes nothing
    Hold hold(c);
    if (g.canvas) {
        endInput(End::Replaced);                          // its class hears focus(.., 0): mod code
        if (g.canvas) return g.canvas == c ? 1 : 0;       // that class began input again (here or on another canvas)
        if (g_stopped || !g_sink || !IsWindow(g_sink) || !Canvas::isAlive(c) || c->isDying() || refusal(c, ch, root)) {
            CU_LOGD("text input: canvas %p changed while the previous input ended - not begun", (void*)c);
            evict();                                      // the sink kept the focus for us (Replaced): it goes back
            syncTimer();
            return 0;
        }
    }
    if (GetParent(g_sink) != ch) SetParent(g_sink, ch);
    g = State{};
    g.canvas = c;
    g.canvasHwnd = ch;
    g.root = root;
    g.owner = c->binding()->owner;
    g.session = ++g_sessions;
    if (caret) g.caret = *caret;
    g_lastRoot = root;
    place();
    const uint32_t sess = g.session;
    SetFocus(g_sink);                                     // the canvas's WM_KILLFOCUS to it is no focus loss (isSinkOf)
    if (g.session != sess) return g.canvas == c ? 1 : 0;  // a callback under SetFocus began or ended input meanwhile
    if (!g_sink || GetFocus() != g_sink) {
        CU_LOGW("[%s] text input: the sink did not take the focus - not begun", g.owner.c_str());
        abandon();                                        // never began: the class hears nothing
        return 0;
    }
    syncTimer();
    CU_LOGI("[%s] text input: begin on canvas %p; %s", g.owner.c_str(), (void*)c, focusText().c_str());
    return 1;
}

} // namespace

int api(CuCanvas c, int on, const CuRect* caretDip)
{
    if (!onUiThread() || g_stopped) return 0;
    Canvas* cv = reinterpret_cast<Canvas*>(c);
    if (!on) {
        if (cv && g.canvas == cv) endInput(End::Mod);
        return 0;
    }
    return begin(cv, caretDip);
}

void observe(const MSG& m)
{
    if (!g.canvas || g.endPosted) return;
    switch (m.message) {
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK:
    case WM_NCLBUTTONDOWN: case WM_NCLBUTTONDBLCLK: case WM_NCRBUTTONDOWN: case WM_NCRBUTTONDBLCLK:
    case WM_NCMBUTTONDOWN: case WM_NCMBUTTONDBLCLK: case WM_NCXBUTTONDOWN: case WM_NCXBUTTONDBLCLK:
        break;
    default:
        return;
    }
    if (!m.hwnd || !g_sink) return;
    if (!clickEnds(m.hwnd == g_sink, m.hwnd == g.canvasHwnd, GetAncestor(m.hwnd, GA_ROOT) == g.root)) return;
    // Posted: the hook runs inside Cubase's GetMessage / PeekMessage; the end runs from the sink's own queue message.
    g.endPosted = PostMessageW(g_sink, kMsgEnd, g.session, static_cast<LPARAM>(End::OutsideClick)) != FALSE;
    CU_LOGD("text input: press 0x%X on %p (%s) outside the canvas", m.message, (void*)m.hwnd, className(m.hwnd).c_str());
}

void ownerUnloading(const std::string& modId)
{
    if (g.canvas && g.owner == modId) endInput(End::Unloading);
}

void stop()
{
    g_stopped = true;                                     // first: a focus(c, 0) below cannot begin input again
    endInput(End::Shutdown);
    if (g_depth > 0 && g_park) SetTimer(g_park, kTeardownTimer, kCheckMs, nullptr);   // never under the sink's procedure (I8)
    else teardown();
}

bool holdsFocus(const Canvas* c) { return c && g.canvas == c && g_sink && GetFocus() == g_sink; }
bool isSinkOf(const Canvas* c, HWND h) { return c && h && g.canvas == c && h == g_sink; }
bool returning(const Canvas* c) { return g_returnTo && c && c->hwnd() == g_returnTo; }

void canvasHidden(Canvas* c, bool going)
{
    if (g.canvas == c) endInput(going ? End::Gone : End::Hidden);
    if (going && c && g_sink && c->hwnd() && GetParent(g_sink) == c->hwnd()) park();
}

void canvasUnbound(Canvas* c)
{
    if (g.canvas == c) endInput(End::Unbound);
}

void canvasUnfocused(Canvas* c)
{
    if (holdsFocus(c)) endInput(End::FocusLost);
}

void canvasGone(Canvas* c)
{
    if (g.canvas == c) endInput(End::Gone);
    if (c && g_sink && c->hwnd() && GetParent(g_sink) == c->hwnd()) park();
}

void canvasDpiChanged(Canvas* c)
{
    if (c && g.canvas == c) place();                      // the caret's DIPs are the same, its pixels and font are not
}

} // namespace cucu::textinput
