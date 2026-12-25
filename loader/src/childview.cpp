// Generic managed native child-window host (CuChildView) and Cubase-owned
// dark-titlebar floating window (CuFloatWindow), in three kinds: the owned window (the terminal pop-out), the editor
// window (CU_FLOATWIN_EDITOR: behaves like Cubase's own MixConsole / Key Editor windows, may hold a canvas) and the
// taskbar window (CU_FLOATWIN_TASKBAR: above the active project's window, whichever that is, and there without one).
#include <windows.h>
#include <dwmapi.h>
#include <shobjidl.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <atomic>
#include <cstring>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include "canvas.h"
#include "childview.h"
#include "childview_logic.h"
#include "cubase.h"
#include "json.h"
#include "log.h"
#include "mods.h"
#include "replacefile.h"
#include "runtime.h"
#include "style.h"

#pragma comment(lib, "dwmapi.lib")

namespace cucu::childview {

namespace {

constexpr wchar_t kParkClass[]  = L"CubaysChildPark";
constexpr wchar_t kHostClass[]  = L"CubaysChildHost";
constexpr wchar_t kFloatClass[] = L"CubaysFloatWindow";

constexpr DWORD kDwmAttrDarkMode = 20;      // DWMWA_USE_IMMERSIVE_DARK_MODE (Win10 20H1+ / Win11)
constexpr DWORD kDwmAttrDarkOld  = 19;      // pre-20H1 fallback

// Editor window: the window's own 20 Hz timer (project window still there, modal state, remembered rect).
constexpr UINT_PTR kEditorTimer = 0xCF01;
constexpr UINT     kEditorTimerMs = 50;
constexpr UINT     kTaskbarTimerMs = 200;      // the same timer of a taskbar window: which project window it belongs above
constexpr int      kTabTicks = 10;             // the taskbar drops the button of a window that gets an owner: asked for again on the next tick and this many ticks later (Explorer may be busy)
constexpr ULONGLONG kProjPromptCapMs = 120000; // the project window is held disabled for a prompt of Cubase's at most this long
constexpr int kCloseByMod = -1;                // destroyFloatInternal's embedReason: the mod asked (floatWindowDestroy, onClose returned 0)
constexpr int kCloseByUnload = -2;             // ... its mod is unloading or faulted (cleanupOwner)
constexpr ULONGLONG kCloseWaitWarnMs = 10000;  // a close that waits this long for the window's dialog is logged once (WARN)
constexpr ULONGLONG kStaleModalMs = 400;       // a window left disabled with no dialog of it open is enabled again after this long
constexpr ULONGLONG kStaleCloseMs = 3000;      // a close (W2f / W2b) of a window disabled by someone else with no dialog of it open goes on after this long
constexpr ULONGLONG kRectSaveDelayMs = 300;   // a move / size is written this long after the last change (at once when the drag ends)
// How a key the canvas did not consume reaches Cubase (docs/MODS.md, "Editor windows"): false = PostMessage of the key
// message to the project window (the probe's method 1: Cubase's own message loop sees it), true = SendMessage (method 2:
// Cubase's key handling runs inside our window procedure; use it if a real keyboard loses modifiers with the post).
// The file %APPDATA%\Cubays\window-key-send.txt switches it on, read once at start.
constexpr wchar_t kKeySendFile[] = L"\\window-key-send.txt";

enum class Mode { Parked, Canvas, Float };

struct FloatWinImpl;

struct ChildViewImpl {
    CuChildView handle = nullptr;           // monotonic opaque ID (ABA-proof)
    std::string owner;
    CuChildViewDesc desc{};
    Mode mode = Mode::Parked;
    Canvas* canvas = nullptr;
    CuFloatWindow floatHandle = nullptr;
    HWND parkHwnd = nullptr;                // per-view private parking child under g_parkHwnd
    HWND dockHostHwnd = nullptr;

    bool hasCanvasBounds = false;
    CuRect canvasDipRect{};
    bool hasFloatBounds = false;
    CuRect floatDipRect{};
    bool userVisible = true;

    HWND lastHostHwnd = nullptr;
    int lastParked = -1;
    int lastWPx = -1;
    int lastHPx = -1;
    float lastScale = -1.f;
    int lastVisible = -1;
    bool inFocusCb = false;
    int  inHostSwapDepth = 0;
    HWND swapOldHost = nullptr;             // the host being replaced while swapDockHost runs (guardOwner covers it)
    bool destroying = false;
    uint32_t focusSeq = 0;
    uint32_t syncSeq = 0;
};

struct FloatWinImpl {
    CuFloatWindow handle = nullptr;         // monotonic opaque ID (ABA-proof)
    std::string owner;
    CuFloatWindowDesc desc{};
    HWND hwnd = nullptr;
    HWND ownerHwnd = nullptr;
    float scale = 1.f;
    float dipW = 720.f, dipH = 480.f;
    float minW = 240.f, minH = 160.f;
    bool creating = false;
    bool destroying = false;
    uint32_t resizeSeq = 0;
    // Editor window (CU_FLOATWIN_EDITOR): ownerHwnd is the project window it belongs to (no Win32 owner unless floatWindowSetAlwaysOnTop(1)).
    bool editor = false;
    // Taskbar window (CU_FLOATWIN_TASKBAR): ownerHwnd is the active project's window, null without one (followProject).
    bool taskbar = false;
    int tabTicks = 0;                       // its button is asked for again within that many ticks (kTabTicks)
    Canvas* canvas = nullptr;               // the window canvas (our reference), or null
    HWND lastFocus = nullptr;               // the window's child that had the focus when it was deactivated
    std::string rectKey;                    // the remembered rect's key (with the owner); empty = not remembered
    bool rectDirty = false;
    ULONGLONG rectDirtyAt = 0;
    bool inSizeMove = false;                // the user is dragging the frame: nothing is saved until it ends
    bool wantMax = false;                   // the saved state was maximised: shown that way once
    bool disabledByUs = false;              // we disabled it to follow a disabled project window (only that is ever undone)
    bool projDisabledByUs = false;          // we disabled the project window because something else disabled this window (a plug-in's dialog)
    bool inModalSync = false;               // followModalState is running (its own EnableWindow calls can come back into it)
    ULONGLONG projWaitSince = 0;            // since when giving the project window back waits for a prompt of Cubase's on it
    ULONGLONG staleSince = 0;               // since when the window is disabled with no dialog of it left (followModalState)
    // A close that waits for a dialog the window owns (owns-modal, windowModalBusy), both kinds (embed-modal-contract.md):
    int  closePending = 0;                  // W2f: the CU_EMBED_CLOSED_* reason of a core close; canvas and mod handle live until the real close
    bool bareClose = false;                 // W2b: the mod asked / unloads / faulted: the canvas is gone, only the frame waits
    bool modGone = false;                   // W2b: its handle is dead to the mod, no callback reaches it
    ULONGLONG closeWaitSince = 0;           // since when a close waits (W2f / W2b)
    bool closeWaitWarned = false;
    ULONGLONG closeStaleSince = 0;          // since when a waiting close sees the window disabled with no dialog of it open
};

bool g_classesRegistered = false;
bool g_themeHooked = false;
bool g_shuttingDown = false;
int  g_inFloatCloseDepth = 0;
bool g_keySend = false;                     // see kKeySendFile
HWND g_parkHwnd = nullptr;
HHOOK g_cbtHook = nullptr;                  // UI-thread WH_CBT: detach owned editor floats before their owner HWND is destroyed

uintptr_t g_nextViewId = 1;
uintptr_t g_nextFloatId = 1;
std::map<uintptr_t, ChildViewImpl*> g_views;
std::map<uintptr_t, FloatWinImpl*>  g_floats;
std::set<std::string> g_unloadingOwners;

ChildViewImpl* lookupView(CuChildView h)
{
    if (!h) return nullptr;
    auto it = g_views.find(reinterpret_cast<uintptr_t>(h));
    return it != g_views.end() ? it->second : nullptr;
}

FloatWinImpl* lookupFloat(CuFloatWindow h)
{
    if (!h) return nullptr;
    auto it = g_floats.find(reinterpret_cast<uintptr_t>(h));
    if (it == g_floats.end() || !it->second || it->second->destroying) return nullptr;
    return it->second;
}

// The lookup for what a mod passes in: a window the mod destroyed that waits for a modal loop to end is gone for it.
FloatWinImpl* lookupFloatMod(CuFloatWindow h)
{
    FloatWinImpl* w = lookupFloat(h);
    return (w && !w->modGone) ? w : nullptr;
}

// ---- a faulted mod's windows ------------------------------------------------
// Invariant (MODS.md *Faults*): after a mod faults, no Win32 operation the core drives here (show, hide, reparent,
// focus, destroy) sends a message into a window procedure inside that mod's image; every other window (core, Cubase,
// system, WebView2, plug-ins) keeps its procedure. guardOwner runs before each such operation for the owner and right
// after a callback of it faults: every window the core may touch for that owner whose procedure lies in the faulted
// image gets its class's procedure back (the core's own classes, a system control the mod subclassed with
// SetWindowLongPtr), or DefWindowProc when the class is the mod's too. Windows looked at: the roots (dock hosts, the
// host being swapped out, park slots, floating windows, and any extra the caller is about to touch) with all their
// descendants, plus the same-thread top-level windows owned by a root top-level (a floating window, the park root).
// Changing a window procedure sends no message.
const void* procOf(HWND h)
{
    return reinterpret_cast<const void*>(IsWindowUnicode(h) ? GetWindowLongPtrW(h, GWLP_WNDPROC)
                                                            : GetWindowLongPtrA(h, GWLP_WNDPROC));
}

HMODULE imageAt(const void* p)
{
    PVOID base = nullptr;
    return p ? static_cast<HMODULE>(RtlPcToFileHeader(const_cast<PVOID>(p), &base)) : nullptr;
}

bool inImage(LONG_PTR p, HMODULE img)
{
    return p && imageAt(reinterpret_cast<const void*>(p)) == img;
}

// The class procedure read both ways: for a class of the other character set one read is a CallProc handle, not an
// address, and only the other one shows whether it is the mod's.
bool classIsMods(HWND h, HMODULE img)
{
    return inImage(GetClassLongPtrW(h, GCLP_WNDPROC), img) || inImage(GetClassLongPtrA(h, GCLP_WNDPROC), img);
}

bool isDialog(HWND h)
{
    return GetClassLongPtrW(h, GCW_ATOM) == 0x8002;    // WC_DIALOG
}

// What disarmWindow would change: the window procedure, the dialog procedure, or nothing (kept).
bool modWindow(HWND h, HMODULE img)
{
    if (imageAt(procOf(h)) == img) return true;
    return isDialog(h) && (inImage(GetWindowLongPtrW(h, DWLP_DLGPROC), img) ||
                           inImage(GetWindowLongPtrA(h, DWLP_DLGPROC), img) || classIsMods(h, img));
}

// A dialog's mod code is its dialog procedure (DefDlgProc calls it): cleared, DefDlgProc then answers alone. A window
// procedure in the image goes back to the class's (read in the window's character set), or DefWindowProc when the
// class is the mod's too.
bool disarmWindow(HWND h, HMODULE img)
{
    bool changed = false;
    bool wide = IsWindowUnicode(h) != FALSE;
    if (isDialog(h) && (GetWindowLongPtrW(h, DWLP_DLGPROC) || GetWindowLongPtrA(h, DWLP_DLGPROC))) {
        SetWindowLongPtrW(h, DWLP_DLGPROC, 0);
        changed = true;
    }
    if (imageAt(procOf(h)) == img) {
        LONG_PTR proc = wide ? GetClassLongPtrW(h, GCLP_WNDPROC) : GetClassLongPtrA(h, GCLP_WNDPROC);
        if (!proc || classIsMods(h, img))
            proc = wide ? reinterpret_cast<LONG_PTR>(&DefWindowProcW) : reinterpret_cast<LONG_PTR>(&DefWindowProcA);
        changed |= (wide ? SetWindowLongPtrW(h, GWLP_WNDPROC, proc) : SetWindowLongPtrA(h, GWLP_WNDPROC, proc)) != 0;
    }
    return changed;
}

void addTree(HWND root, std::vector<HWND>& out)
{
    out.push_back(root);
    EnumChildWindows(root, [](HWND h, LPARAM lp) -> BOOL {
        reinterpret_cast<std::vector<HWND>*>(lp)->push_back(h);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&out));
}

// Same-thread top-level windows whose owner chain reaches `top`: hiding or destroying `top` takes them along.
void addOwned(HWND top, std::vector<HWND>& out)
{
    struct Ctx { HWND top; std::vector<HWND> found; } ctx{ top, {} };
    EnumThreadWindows(GetWindowThreadProcessId(top, nullptr), [](HWND h, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(lp);
        int depth = 0;
        for (HWND o = GetWindow(h, GW_OWNER); o && depth < 64; o = GetWindow(o, GW_OWNER), ++depth)
            if (o == c->top) { c->found.push_back(h); break; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    for (HWND h : ctx.found) addTree(h, out);
}

// The windows the core may touch for `owner` (see above) whose procedure lies in `img` get the class's or the default
// procedure. Returns how many were changed; `kept` gets the others (for the log).
int disarmImageWindows(const std::string& owner, HMODULE img, std::initializer_list<HWND> extra, std::vector<HWND>& kept)
{
    std::vector<HWND> roots(extra);
    for (auto& [id, v] : g_views) {
        if (v->owner != owner) continue;
        roots.push_back(v->dockHostHwnd);
        roots.push_back(v->swapOldHost);
        roots.push_back(v->parkHwnd);
    }
    for (auto& [id, w] : g_floats)
        if (w->owner == owner) roots.push_back(w->hwnd);
    roots.push_back(g_parkHwnd);
    std::vector<HWND> all;
    for (HWND r : roots) {
        if (!r || !IsWindow(r)) continue;
        addTree(r, all);
        if (!(GetWindowLongPtrW(r, GWL_STYLE) & WS_CHILD)) addOwned(r, all);
    }
    std::sort(all.begin(), all.end());
    all.erase(std::unique(all.begin(), all.end()), all.end());
    DWORD pid = GetCurrentProcessId();
    int n = 0;
    for (HWND h : all) {
        DWORD p = 0;
        GetWindowThreadProcessId(h, &p);
        if (p != pid) continue;
        if (!modWindow(h, img)) kept.push_back(h);
        else if (disarmWindow(h, img)) ++n;
    }
    return n;
}

bool guardOwner(const std::string& owner, std::initializer_list<HWND> extra = {})
{
    HMODULE img = owner.empty() ? nullptr : faultedImage(owner);
    if (!img) return false;
    static std::set<HMODULE> reported;  // the first pass for a faulted image also lists the windows it left alone
    bool first = reported.insert(img).second;
    std::vector<HWND> kept;
    int n = disarmImageWindows(owner, img, extra, kept);
    if (n || first)
        CU_LOGI("[%s] faulted: %d window procedure(s) in its image replaced (class or default procedure), %zu window(s) "
                "with another procedure kept", owner.c_str(), n, kept.size());
    if (first) {
        for (size_t i = 0; i < kept.size() && i < 24; ++i) {
            wchar_t cls[64]{}, mod[MAX_PATH]{};
            GetClassNameW(kept[i], cls, 64);
            HMODULE pm = imageAt(procOf(kept[i]));
            if (pm) GetModuleFileNameW(pm, mod, MAX_PATH);
            const wchar_t* base = wcsrchr(mod, L'\\');
            CU_LOGD("[%s]   kept %p '%ls' procedure in %ls", owner.c_str(), (void*)kept[i], cls,
                    pm ? (base ? base + 1 : mod) : L"(not an image address)");
        }
    }
    return true;
}

bool copyChildViewDesc(const CuChildViewDesc* src, CuChildViewDesc& dst, const std::string& owner)
{
    dst = {};
    if (!src) return true;
    constexpr size_t kMinV1 = offsetof(CuChildViewDesc, user) + sizeof(src->user);
    if (src->structSize != 0 && src->structSize < kMinV1) {
        CU_LOGE("[%s] childViewCreate: truncated CuChildViewDesc structSize=%u (min %zu)",
                owner.c_str(), src->structSize, kMinV1);
        return false;
    }
    size_t sz = src->structSize ? src->structSize : kMinV1;
    dst.structSize = (uint32_t)std::min<size_t>(sz, sizeof(CuChildViewDesc));
    if (sz >= offsetof(CuChildViewDesc, onHostChanged) + sizeof(src->onHostChanged))
        dst.onHostChanged = src->onHostChanged;
    if (sz >= offsetof(CuChildViewDesc, onVisibilityChanged) + sizeof(src->onVisibilityChanged))
        dst.onVisibilityChanged = src->onVisibilityChanged;
    if (sz >= offsetof(CuChildViewDesc, onFocusRequested) + sizeof(src->onFocusRequested))
        dst.onFocusRequested = src->onFocusRequested;
    if (sz >= offsetof(CuChildViewDesc, user) + sizeof(src->user))
        dst.user = src->user;
    return true;
}

bool copyFloatWindowDesc(const CuFloatWindowDesc* src, CuFloatWindowDesc& dst, const std::string& owner)
{
    dst = {};
    if (!src) return true;
    constexpr size_t kMinV1 = offsetof(CuFloatWindowDesc, user) + sizeof(src->user);
    if (src->structSize != 0 && src->structSize < kMinV1) {
        CU_LOGE("[%s] floatWindowCreate: truncated CuFloatWindowDesc structSize=%u (min %zu)",
                owner.c_str(), src->structSize, kMinV1);
        return false;
    }
    size_t sz = src->structSize ? src->structSize : kMinV1;
    dst.structSize = (uint32_t)std::min<size_t>(sz, sizeof(CuFloatWindowDesc));
    if (sz >= offsetof(CuFloatWindowDesc, title) + sizeof(src->title))         dst.title = src->title;
    if (sz >= offsetof(CuFloatWindowDesc, w) + sizeof(src->w))                 dst.w = src->w;
    if (sz >= offsetof(CuFloatWindowDesc, h) + sizeof(src->h))                 dst.h = src->h;
    if (sz >= offsetof(CuFloatWindowDesc, minW) + sizeof(src->minW))           dst.minW = src->minW;
    if (sz >= offsetof(CuFloatWindowDesc, minH) + sizeof(src->minH))           dst.minH = src->minH;
    if (sz >= offsetof(CuFloatWindowDesc, onClose) + sizeof(src->onClose))     dst.onClose = src->onClose;
    if (sz >= offsetof(CuFloatWindowDesc, onResized) + sizeof(src->onResized)) dst.onResized = src->onResized;
    if (sz >= offsetof(CuFloatWindowDesc, onActivated) + sizeof(src->onActivated)) dst.onActivated = src->onActivated;
    if (sz >= offsetof(CuFloatWindowDesc, user) + sizeof(src->user))           dst.user = src->user;
    if (sz >= offsetof(CuFloatWindowDesc, onDestroyed) + sizeof(src->onDestroyed)) dst.onDestroyed = src->onDestroyed;
    if (sz >= offsetof(CuFloatWindowDesc, flags) + sizeof(src->flags))         dst.flags = src->flags;
    if (sz >= offsetof(CuFloatWindowDesc, canvas) + sizeof(src->canvas))       dst.canvas = src->canvas;
    if (sz >= offsetof(CuFloatWindowDesc, rectKey) + sizeof(src->rectKey))     dst.rectKey = src->rectKey;
    return true;
}

// ---- mod callbacks -----------------------------------------------------------
// Every call into the mod goes through callMod (runtime.h) like any other mod callback: a fault there stops that mod
// (its child views and floating windows go with its other state, mods.cpp disconnect), not Cubase; a faulted mod is
// never called again, and its windows are disarmed at once (guardOwner), before the caller moves on. `owner` is a
// copy: the callback may destroy the view or window that holds the id.
void modHostChanged(std::string owner, void (*fn)(void*, CuChildView, void*, int, int, int, float),
                    void* user, CuChildView v, void* hwnd, int parked, int wPx, int hPx, float scale)
{
    if (!callMod(owner, "child view host changed", [&] { fn(user, v, hwnd, parked, wPx, hPx, scale); })) guardOwner(owner);
}

void modVisChanged(std::string owner, void (*fn)(void*, CuChildView, int), void* user, CuChildView v, int vis)
{
    if (!callMod(owner, "child view visibility", [&] { fn(user, v, vis); })) guardOwner(owner);
}

void modFocusReq(std::string owner, void (*fn)(void*, CuChildView), void* user, CuChildView v)
{
    if (!callMod(owner, "child view focus request", [&] { fn(user, v); })) guardOwner(owner);
}

int modFloatClose(std::string owner, int (*fn)(void*, CuFloatWindow), void* user, CuFloatWindow w)
{
    int keep = 1;                      // skipped or faulted: hide, never destroy under the mod
    if (!callMod(owner, "float window close", [&] { keep = fn(user, w); })) guardOwner(owner);
    return keep;
}

void modFloatResized(std::string owner, void (*fn)(void*, CuFloatWindow, float, float, float),
                     void* user, CuFloatWindow w, float dipW, float dipH, float scale)
{
    if (!callMod(owner, "float window resized", [&] { fn(user, w, dipW, dipH, scale); })) guardOwner(owner);
}

void modFloatActivated(std::string owner, void (*fn)(void*, CuFloatWindow, int), void* user, CuFloatWindow w, int active)
{
    if (!callMod(owner, "float window activated", [&] { fn(user, w, active); })) guardOwner(owner);
}

void modFloatDestroyed(std::string owner, void (*fn)(void*, CuFloatWindow), void* user, CuFloatWindow w)
{
    if (!callMod(owner, "float window destroyed", [&] { fn(user, w); })) guardOwner(owner);
}

// ---- helpers ----------------------------------------------------------------
COLORREF toColorRef(CuColor c)
{
    return RGB((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF);
}

// Cubase's own windows set DWMWA_USE_IMMERSIVE_DARK_MODE = 1 and nothing else (caption, border and text colours are the
// system's, measured pixel for pixel against MixConsole); Cubase 16 has dark colour schemes only, so it is fixed.
void applyThemeToFloat(HWND hwnd)
{
    if (!hwnd || !IsWindow(hwnd)) return;
    BOOL dark = TRUE;
    if (FAILED(DwmSetWindowAttribute(hwnd, kDwmAttrDarkMode, &dark, sizeof dark)))
        DwmSetWindowAttribute(hwnd, kDwmAttrDarkOld, &dark, sizeof dark);
    InvalidateRect(hwnd, nullptr, TRUE);
}

void fillPanelBackground(HWND hwnd)
{
    PAINTSTRUCT ps{};
    HDC hdc = BeginPaint(hwnd, &ps);
    if (hdc) {
        HBRUSH br = CreateSolidBrush(toColorRef(style::color(CU_COL_PANEL)));
        if (br) {
            FillRect(hdc, &ps.rcPaint, br);
            DeleteObject(br);
        }
    }
    EndPaint(hwnd, &ps);
}

void erasePanelBackground(HWND hwnd, HDC hdc)
{
    RECT rc{};
    if (!hdc || !GetClientRect(hwnd, &rc)) return;
    HBRUSH br = CreateSolidBrush(toColorRef(style::color(CU_COL_PANEL)));
    if (br) {
        FillRect(hdc, &rc, br);
        DeleteObject(br);
    }
}

void requestFocus(ChildViewImpl* v);
void syncView(ChildViewImpl* v, bool forceNotify = false);
// externalDestroy: the HWND is already being destroyed (WM_DESTROY, no WM_CLOSE); tellMod: fire onDestroyed (by default
// when the window went on its own; the core closing an editor window passes true).
// embedReason: for a close the core starts (project closed / switched, shutdown) the CuEmbedEvent the embeds in the window
// canvas get, instead of CANVAS_HIDDEN (0 = the canvas just goes).
void destroyFloatInternal(FloatWinImpl* w, bool externalDestroy, bool tellMod, int embedReason = 0);
void destroyFloatInternal(FloatWinImpl* w, bool externalDestroy) { destroyFloatInternal(w, externalDestroy, externalDestroy); }
EmbedCloseFn g_embedCloser = nullptr;
ParkedReapFn g_parkedReaper = nullptr;

// ---- remembered window rects ----------------------------------------------------------------------------------------
// %APPDATA%\Cubays\window-rects.json, one flat object: "<mod id>/<key>" -> "x,y,dipW,dipH,dpi,max" (outer window
// position in screen pixels, client size in DIPs, the window's DPI when saved, 1 when it was maximised). The size is
// kept in DIPs so a DPI change rescales it; the position is clamped into a work area when the window is created.
struct SavedRect { int x = 0, y = 0; float dipW = 0.f, dipH = 0.f; int dpi = 96; bool maximized = false; };

std::map<std::string, std::string> g_rects;   // this process's view: what the file held plus what this process changed
std::set<std::string> g_rectsDirty;           // the keys this process changed and has not written yet
enum class RectsFile { NotLoaded, Loaded, Unreadable };
RectsFile g_rectsFile = RectsFile::NotLoaded;
ULONGLONG g_rectsRetryAt = 0;                 // an unreadable file is asked again after this
bool g_rectsWarned = false;
bool g_rectsBadWarned = false;

std::wstring rectsPath() { return dataDir() + L"\\window-rects.json"; }

// 0 = read, 1 = no such file, 2 = exists but cannot be read now (another Cubase process is replacing it, sharing violation).
int readRectsFile(const std::wstring& path, std::string& text)
{
    for (int attempt = 0; attempt < 4; ++attempt) {
        HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER sz{};
            text.clear();
            bool ok = GetFileSizeEx(f, &sz) && sz.QuadPart <= (1 << 20);   // a rect file is a few hundred bytes
            if (ok) {
                text.resize((size_t)sz.QuadPart);
                DWORD got = 0;
                ok = sz.QuadPart == 0 || (ReadFile(f, text.data(), (DWORD)sz.QuadPart, &got, nullptr) && got == sz.QuadPart);
            }
            CloseHandle(f);
            if (ok) return 0;
            return 2;
        }
        DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) return 1;
        Sleep(10);
    }
    return 2;
}

bool parseRects(const std::string& text, std::map<std::string, std::string>& out, std::string& err)
{
    if (text.find_first_not_of(" \t\r\n") == std::string::npos) return true;
    json::Value v;
    if (!json::parse(text, v, err) || v.kind != json::Value::Obj) {
        if (err.empty()) err = "not a JSON object";
        return false;
    }
    for (auto& [k, x] : v.o)
        if (x.kind == json::Value::Str) out[k] = x.s;
    return true;
}

void loadRects()
{
    if (g_rectsFile == RectsFile::Loaded) return;
    if (g_rectsFile == RectsFile::Unreadable && GetTickCount64() < g_rectsRetryAt) return;
    std::string text;
    int rc = readRectsFile(rectsPath(), text);
    if (rc == 2) {
        g_rectsFile = RectsFile::Unreadable;
        g_rectsRetryAt = GetTickCount64() + 2000;
        if (!g_rectsWarned) { g_rectsWarned = true; CU_LOGW("childview: window-rects.json cannot be read now: nothing is written over it, asked again later"); }
        return;
    }
    if (rc == 0) {
        std::map<std::string, std::string> disk;
        std::string err;
        if (!parseRects(text, disk, err)) {
            // Keep the bad file for the user and start fresh: window positions keep being remembered. A bad file that cannot
            // be moved aside is left as it is (nothing is written over it) and asked again later.
            std::wstring path = rectsPath(), bad = path + L".bad";
            bool kept = MoveFileExW(path.c_str(), bad.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE;
            if (!kept) {
                g_rectsFile = RectsFile::Unreadable;
                g_rectsRetryAt = GetTickCount64() + 2000;
                if (!g_rectsBadWarned) { g_rectsBadWarned = true; CU_LOGW("childview: window-rects.json is not valid (%s) and cannot be moved aside: it is left as it is, nothing is written over it", err.c_str()); }
                return;
            }
            CU_LOGW("childview: window-rects.json is not valid (%s): the file was kept as window-rects.json.bad, starting with an empty list", err.c_str());
        } else {
            for (auto& [k, v] : disk) g_rects.emplace(k, v);      // what this process changed already wins
        }
    }
    g_rectsFile = RectsFile::Loaded;
}

std::string jsonText(const std::string& in)
{
    std::string o;
    for (char c : in) {
        if (c == '"' || c == '\\') { o += '\\'; o += c; }
        else if ((unsigned char)c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += c;
    }
    return o;
}

// Writing the file (a flush to disk costs 10-60 ms): a worker thread does it, one at a time; the UI thread only builds the
// job and, later, takes over the result. The worker reads the file again first and keeps the keys other Cubase processes
// wrote meanwhile; a file that cannot be read or replaced right now is left alone and the keys stay pending.
struct RectsJob {
    std::wstring path;
    std::map<std::string, std::string> dirty;      // this process's changes (key -> value)
    // result
    bool ok = false;
    std::map<std::string, std::string> disk;       // what the file held (other processes' keys included)
    double ms = 0;
    int bad = 0;                                   // the file was not valid when the worker read it: 1 = kept as .bad, 2 = could not be moved aside (nothing written)
};
RectsJob* g_rectsJob = nullptr;                    // the job the worker runs (owned by the UI thread)
struct RectsWorker {
    std::thread t;
    // A core fault before childview::shutdown joined it must not end in std::terminate when the DLL detaches.
    ~RectsWorker() { if (t.joinable()) t.detach(); }
} g_rectsWorker;
std::atomic<bool> g_rectsJobDone{ false };

void runRectsJob(RectsJob* job)                    // worker thread, or inline when blocking
{
    LARGE_INTEGER t0, t1, fq;
    QueryPerformanceCounter(&t0);
    std::string text;
    int rc = readRectsFile(job->path, text);
    if (rc == 0) {
        std::string err;
        std::map<std::string, std::string> disk;
        if (parseRects(text, disk, err)) job->disk = std::move(disk);
        else {                                     // another process (or the user) left a bad file meanwhile: kept, then replaced
            bool kept = MoveFileExW(job->path.c_str(), (job->path + L".bad").c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE;
            job->bad = kept ? 1 : 2;
            if (!kept) rc = 2;                     // never written over
        }
    }
    if (rc != 2) {
        std::map<std::string, std::string> all = job->disk;
        for (auto& [k, v] : job->dirty) all[k] = v;
        std::string out = "{\n";
        size_t i = 0;
        for (auto& [k, v] : all) out += "  \"" + jsonText(k) + "\": \"" + jsonText(v) + "\"" + (++i < all.size() ? ",\n" : "\n");
        out += "}\n";
        std::wstring tmp = job->path + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";   // one per Cubase process
        bool wrote = false;
        HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD put = 0;
            wrote = WriteFile(f, out.data(), (DWORD)out.size(), &put, nullptr) && put == out.size() && FlushFileBuffers(f);
            CloseHandle(f);
        }
        job->ok = wrote && replaceFile(tmp, job->path);
        if (!job->ok) DeleteFileW(tmp.c_str());
    }
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&fq);
    job->ms = (t1.QuadPart - t0.QuadPart) * 1000.0 / fq.QuadPart;
}

// UI thread: takes over a finished write.
void reapRectsJob()
{
    if (!g_rectsJob || !g_rectsJobDone.load()) return;
    if (g_rectsWorker.t.joinable()) g_rectsWorker.t.join();
    RectsJob* job = g_rectsJob;
    g_rectsJob = nullptr;
    g_rectsJobDone = false;
    if (job->bad == 1) CU_LOGW("childview: window-rects.json was not valid when it was written: kept as window-rects.json.bad");
    if (job->bad == 2 && !g_rectsBadWarned) { g_rectsBadWarned = true; CU_LOGW("childview: window-rects.json is not valid and cannot be moved aside: it is left as it is, nothing is written over it"); }
    takeOverWrite(job->ok, job->dirty, job->disk, g_rects, g_rectsDirty);
    if (job->ok) {
        CU_LOGD("childview: window-rects.json written (%zu keys, %.1f ms, off the UI thread)", g_rects.size(), job->ms);
    } else {
        g_rectsRetryAt = GetTickCount64() + 2000;
        CU_LOGW("childview: could not write %ls (kept for the next try)", job->path.c_str());
    }
    delete job;
}

void writeRects()
{
    reapRectsJob();
    if (g_rectsDirty.empty() || g_rectsJob) return;       // nothing to write / one is running (its result is taken later)
    loadRects();
    if (g_rectsFile != RectsFile::Loaded) return;
    auto* job = new RectsJob();
    job->path = rectsPath();
    for (const std::string& k : g_rectsDirty) if (auto it = g_rects.find(k); it != g_rects.end()) job->dirty[k] = it->second;
    g_rectsJob = job;
    g_rectsJobDone = false;
    try {
        g_rectsWorker.t = std::thread([job] { runRectsJob(job); g_rectsJobDone = true; });
    } catch (...) {                                       // no thread: write here
        runRectsJob(job);
        g_rectsJobDone = true;
        reapRectsJob();
    }
}

// From the editor timer: a finished write is taken over, and changes that came in meanwhile (or a write that had to wait) go out.
void flushRectsIfPending()
{
    reapRectsJob();
    if (!g_rectsDirty.empty() && !g_rectsJob && GetTickCount64() >= g_rectsRetryAt) writeRects();
}

// Core shutdown: everything pending is on disk before the process goes on.
void flushRectsBlocking()
{
    if (g_rectsWorker.t.joinable()) g_rectsWorker.t.join();
    g_rectsJobDone = true;
    reapRectsJob();
    if (g_rectsDirty.empty()) return;
    g_rectsRetryAt = 0;                            // the last try: no waiting for the retry time
    loadRects();
    if (g_rectsFile != RectsFile::Loaded) {
        CU_LOGW("childview: %zu changed window rect(s) not saved: window-rects.json cannot be read or replaced at shutdown", g_rectsDirty.size());
        return;
    }
    RectsJob job;
    job.path = rectsPath();
    for (const std::string& k : g_rectsDirty) if (auto it = g_rects.find(k); it != g_rects.end()) job.dirty[k] = it->second;
    runRectsJob(&job);
    if (!job.ok) CU_LOGW("childview: could not write %ls at shutdown", job.path.c_str());
}

std::string rectKeyOf(const std::string& owner, const char* key)
{
    if (!key || !*key) return {};
    std::string k = key;
    if (k.size() > 120) k.resize(120);
    return owner + "/" + k;
}

bool getRect(const std::string& fullKey, SavedRect& out)
{
    loadRects();
    auto it = g_rects.find(fullKey);
    if (it == g_rects.end()) return false;
    SavedRect r;
    long long x = 0, y = 0;
    int dpi = 96, max = 0;
    if (sscanf_s(it->second.c_str(), "%lld,%lld,%f,%f,%d,%d", &x, &y, &r.dipW, &r.dipH, &dpi, &max) < 4) return false;
    if (x < -1000000 || x > 1000000 || y < -1000000 || y > 1000000) return false;     // hand-edited: not a screen position
    if (!std::isfinite(r.dipW) || !std::isfinite(r.dipH) || r.dipW < 1.f || r.dipH < 1.f || r.dipW > 20000.f || r.dipH > 20000.f) return false;
    r.x = (int)x;
    r.y = (int)y;
    r.dpi = (dpi < 48 || dpi > 960) ? 96 : dpi;
    r.maximized = max != 0;
    out = r;
    return true;
}

void putRect(const std::string& fullKey, const SavedRect& r)
{
    loadRects();
    char b[128];
    snprintf(b, sizeof b, "%d,%d,%.2f,%.2f,%d,%d", r.x, r.y, r.dipW, r.dipH, r.dpi, r.maximized ? 1 : 0);
    auto it = g_rects.find(fullKey);
    if (it != g_rects.end() && it->second == b) return;
    g_rects[fullKey] = b;
    g_rectsDirty.insert(fullKey);
    writeRects();
}

// The non-client size of a window of `style` at `dpi`.
SIZE nonClientSize(DWORD style, DWORD exStyle, UINT dpi)
{
    RECT z{ 0, 0, 0, 0 };
    AdjustWindowRectExForDpi(&z, style, FALSE, exStyle, dpi ? dpi : 96);
    return { z.right - z.left, z.bottom - z.top };
}

// Where the window was, in the form it is remembered (normal rect while maximised; minimised counts as its restored state).
bool currentRect(HWND h, SavedRect& out)
{
    if (!h || !IsWindow(h)) return false;
    WINDOWPLACEMENT wp{ sizeof wp };
    if (!GetWindowPlacement(h, &wp)) return false;
    UINT dpi = GetDpiForWindow(h);
    if (!dpi) dpi = 96;
    RECT r{};
    bool max = IsZoomed(h) || (IsIconic(h) && (wp.flags & WPF_RESTORETOMAXIMIZED));
    if (IsZoomed(h) || IsIconic(h)) {
        // rcNormalPosition is in workspace coordinates: relative to the work area of the monitor the window is on (a taskbar at
        // the top or left of it shifts the origin), as Chromium's HWNDMessageHandler::GetWindowPlacement does. Every work area
        // on the test machine starts at its monitor's corner, so the offset itself was not seen non-zero.
        r = wp.rcNormalPosition;
        MONITORINFO mi{ sizeof mi };
        if (GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi)) {
            OffsetRect(&r, mi.rcWork.left - mi.rcMonitor.left, mi.rcWork.top - mi.rcMonitor.top);
        }
    } else if (!GetWindowRect(h, &r)) {
        return false;
    }
    SIZE nc = nonClientSize((DWORD)GetWindowLongW(h, GWL_STYLE), (DWORD)GetWindowLongW(h, GWL_EXSTYLE), dpi);
    float sc = dpi / 96.f;
    out.x = r.left;
    out.y = r.top;
    out.dipW = std::max(1l, (r.right - r.left) - nc.cx) / sc;
    out.dipH = std::max(1l, (r.bottom - r.top) - nc.cy) / sc;
    out.dpi = (int)dpi;
    out.maximized = max;
    return true;
}

void saveRectNow(FloatWinImpl* w)
{
    if (!w || w->rectKey.empty()) return;
    w->rectDirty = false;
    SavedRect r;
    if (w->hwnd && !w->creating && currentRect(w->hwnd, r)) putRect(w->rectKey, r);
}

void markRectDirty(FloatWinImpl* w)
{
    if (!w || w->creating || w->rectKey.empty() || !w->hwnd || !IsWindowVisible(w->hwnd)) return;
    w->rectDirty = true;
    w->rectDirtyAt = GetTickCount64();
}

// Where a remembered window goes: its saved position on the monitor it was on (else the nearest), the size rescaled to that
// monitor's DPI, and moved (and cut to its work area) when it is not wholly on the desktop after the layout changed.
void placeSaved(const SavedRect& sr, DWORD style, DWORD exStyle, int& x, int& y, int& winW, int& winH, UINT& dpi)
{
    POINT pt{ sr.x + 24, sr.y + 12 };
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONULL);
    if (!mon) {
        RECT approx{ sr.x, sr.y, sr.x + std::max(1, (int)std::lround(sr.dipW * sr.dpi / 96.f)), sr.y + std::max(1, (int)std::lround(sr.dipH * sr.dpi / 96.f)) };
        mon = MonitorFromRect(&approx, MONITOR_DEFAULTTONEAREST);
    }
    MONITORINFO mi{ sizeof mi };
    RECT work{ 0, 0, 1920, 1080 };
    float sc = sr.dpi / 96.f;
    if (mon && GetMonitorInfoW(mon, &mi)) {
        work = mi.rcWork;
        sc = Canvas::monitorScaleForPoint({ (mi.rcMonitor.left + mi.rcMonitor.right) / 2, (mi.rcMonitor.top + mi.rcMonitor.bottom) / 2 });
    }
    dpi = (UINT)std::lround(sc * 96.f);
    if (!dpi) dpi = 96;
    RECT wr{ 0, 0, std::max(1, (int)std::lround(sr.dipW * sc)), std::max(1, (int)std::lround(sr.dipH * sc)) };
    AdjustWindowRectExForDpi(&wr, style, FALSE, exStyle, dpi);
    winW = wr.right - wr.left;
    winH = wr.bottom - wr.top;
    x = sr.x;
    y = sr.y;
    // The window rect includes the invisible resize border DWM adds (left, right and bottom, about 7 px): the visible frame is
    // what has to be on the desktop, so a window snapped to a work-area edge stays where it is.
    int bx = std::max(0, GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi) - 1);
    int by = std::max(0, GetSystemMetricsForDpi(SM_CYFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi) - 1);
    std::vector<RECT> works;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM lp) -> BOOL {
        MONITORINFO mi{ sizeof mi };
        if (GetMonitorInfoW(m, &mi)) reinterpret_cast<std::vector<RECT>*>(lp)->push_back(mi.rcWork);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&works));
    // The size is cut only when the window fits no desktop at all (the bounding box of the work areas); a window that spans
    // two monitors is as large as it was.
    RECT desk = work;
    for (const RECT& wk : works) UnionRect(&desk, &desk, &wk);
    winW = std::min<int>(winW, desk.right - desk.left + 2 * bx);
    winH = std::min<int>(winH, desk.bottom - desk.top + by);
    auto inWork = [&](int px, int py) {
        for (const RECT& wk : works) if (px >= wk.left && px < wk.right && py >= wk.top && py < wk.bottom) return true;
        return false;
    };
    // All four corners of the visible frame in some work area; otherwise (the layout or the DPI changed meanwhile) the
    // window is cut to and moved into the work area it was found on.
    bool inside = inWork(x + bx, y) && inWork(x + winW - 1 - bx, y) && inWork(x + bx, y + winH - 1 - by) && inWork(x + winW - 1 - bx, y + winH - 1 - by);
    if (!inside) {
        winW = std::min<int>(winW, work.right - work.left + 2 * bx);
        winH = std::min<int>(winH, work.bottom - work.top + by);
        x = std::clamp<int>(x, work.left - bx, std::max<int>(work.left - bx, work.right - winW + bx));
        y = std::clamp<int>(y, work.top, std::max<int>(work.top, work.bottom - winH + by));
        CU_LOGI("childview: remembered window rect (%d,%d %dx%d px) is not inside a work area: moved to (%d,%d) %dx%d", sr.x, sr.y, std::max(1, (int)std::lround(sr.dipW * sc)), std::max(1, (int)std::lround(sr.dipH * sc)), x, y, winW, winH);
    }
}

// Cubase's window icon is the class icon of its project window (WM_GETICON gives 0), shared: never destroyed here.
void applyCubaseIcon(HWND h, HWND project)
{
    if (!h || !IsWindow(h)) return;
    HICON bigIco = nullptr, smallIco = nullptr;
    if (project && IsWindow(project)) {
        DWORD_PTR r = 0;
        if (SendMessageTimeoutW(project, WM_GETICON, ICON_BIG, 0, SMTO_ABORTIFHUNG, 100, &r)) bigIco = (HICON)r;
        r = 0;
        if (SendMessageTimeoutW(project, WM_GETICON, ICON_SMALL, 0, SMTO_ABORTIFHUNG, 100, &r)) smallIco = (HICON)r;
        if (!bigIco) bigIco = (HICON)GetClassLongPtrW(project, GCLP_HICON);
        if (!smallIco) smallIco = (HICON)GetClassLongPtrW(project, GCLP_HICONSM);
    }
    if (!smallIco) smallIco = bigIco;
    if (bigIco) SendMessageW(h, WM_SETICON, ICON_BIG, (LPARAM)bigIco);
    if (smallIco) SendMessageW(h, WM_SETICON, ICON_SMALL, (LPARAM)smallIco);
}

void rescueDirectChildren(HWND oldParent, HWND newParent, bool hide)
{
    if (!oldParent || !newParent || oldParent == newParent || !IsWindow(oldParent) || !IsWindow(newParent)) return;
    std::vector<HWND> children;
    for (HWND ch = GetWindow(oldParent, GW_CHILD); ch; ch = GetWindow(ch, GW_HWNDNEXT))
        children.push_back(ch);
    for (HWND ch : children) {
        if (hide) ShowWindow(ch, SW_HIDE);
        SetParent(ch, newParent);
    }
}

HWND ensureParkWindow();

HWND createParkSlot(HWND parkRoot)
{
    if (!parkRoot || !IsWindow(parkRoot)) return nullptr;
    return CreateWindowExW(WS_EX_NOPARENTNOTIFY, kParkClass, L"",
                           WS_CHILD | WS_CLIPCHILDREN,
                           0, 0, 16, 16, parkRoot, nullptr, selfModule(), nullptr);
}

HWND createDockHost(HWND parent, CuChildView viewHandle)
{
    if (!parent || !IsWindow(parent)) return nullptr;
    return CreateWindowExW(WS_EX_NOPARENTNOTIFY, kHostClass, L"",
                           WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                           0, 0, 1, 1, parent, nullptr, selfModule(), viewHandle);
}

std::vector<CuChildView> attachedViewsOf(CuFloatWindow fh)
{
    std::vector<CuChildView> out;
    for (auto& [id, v] : g_views)
        if (v->mode == Mode::Float && v->floatHandle == fh) out.push_back(v->handle);
    return out;
}

void editorTick(CuFloatWindow fh);
void followModalState(CuFloatWindow fh);
HWND findCubaseMainHwnd();

// The window canvas learns that its window was shown, hidden, minimised or restored (embeds close, the mod is told).
void refreshCanvasVisibility(CuFloatWindow fh)
{
    FloatWinImpl* w = lookupFloat(fh);
    if (!w || !w->canvas || !Canvas::isAlive(w->canvas) || w->canvas->isDying()) return;
    w->canvas->refreshVisibility();
}

// Keyboard focus belongs inside the window: where it was when the window was deactivated, else its canvas.
void focusInside(FloatWinImpl* w)
{
    if (!w || !w->hwnd || w->creating) return;
    HWND f = GetFocus();
    if (f && f != w->hwnd && IsChild(w->hwnd, f)) return;
    HWND to = (w->lastFocus && IsWindow(w->lastFocus) && IsChild(w->hwnd, w->lastFocus) && IsWindowVisible(w->lastFocus)) ? w->lastFocus
            : (w->canvas && w->canvas->hwnd() && IsWindowVisible(w->canvas->hwnd())) ? w->canvas->hwnd() : nullptr;
    if (to) SetFocus(to);
}

// A key command for Cubase: the key message goes to the project window as it is (WM_CHAR never does): Cubase's key
// pre-dispatch only acts on messages for its own windows, and reads the modifiers from the keyboard state itself.
bool postKeyToCubase(FloatWinImpl* w, UINT msg, WPARAM wp, LPARAM lp)
{
    if (!w || !(w->editor || w->taskbar)) return false;
    if (msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP) {
        bool alt = (lp & (1 << 29)) != 0;
        bool ctrlShift = ((GetKeyState(VK_CONTROL) | GetKeyState(VK_SHIFT)) & 0x8000) != 0;
        // Alt+<key> is a key command and goes. A lone Alt and a bare F10 are only the menu key: sent on, Cubase's window
        // would enter its menu mode, so they are swallowed here (Cubase reads the Alt state itself). Alt+Space is this
        // window's system menu: left to Windows.
        if (wp == VK_MENU || wp == VK_LMENU || wp == VK_RMENU || (wp == VK_F10 && !alt && !ctrlShift)) {
            CU_LOGD("[%s] window key 0x%X (msg 0x%X): the menu key, not sent on", w->owner.c_str(), (unsigned)wp, msg);
            return true;
        }
        if (wp == VK_SPACE && alt) return false;
    }
    HWND proj = w->ownerHwnd;
    if (w->taskbar && (!proj || !IsWindow(proj))) proj = findCubaseMainHwnd();      // no project: the Hub
    CU_LOGD("[%s] window key 0x%X (msg 0x%X, lparam 0x%llX) to Cubase's project window %p by %s", w->owner.c_str(), (unsigned)wp, msg,
            (unsigned long long)lp, (void*)proj, g_keySend ? "SendMessage" : "PostMessage");
    if (!proj || !IsWindow(proj)) return false;
    if (g_keySend) SendMessageW(proj, msg, wp, lp);
    else PostMessageW(proj, msg, wp, lp);
    return true;
}

LRESULT CALLBACK parkWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_ERASEBKGND) return 1;
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT CALLBACK hostWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto vh = reinterpret_cast<CuChildView>(GetWindowLongPtrW(h, GWLP_USERDATA));
    ChildViewImpl* v = lookupView(vh);
    switch (msg) {
    case WM_ERASEBKGND:
        erasePanelBackground(h, reinterpret_cast<HDC>(wp));
        return 1;
    case WM_PAINT:
        fillPanelBackground(h);
        return 0;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
        if (v && !guardOwner(v->owner)) {      // a faulted mod's host takes no focus (it would move it out of its child)
            uint32_t seq = v->focusSeq;
            SetFocus(h);
            if (auto* v2 = lookupView(vh); v2 && v2->focusSeq == seq) requestFocus(v2);
        }
        return 0;
    case WM_SETFOCUS:
        if (v) requestFocus(v);
        return 0;
    case WM_NCDESTROY:
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        return DefWindowProcW(h, msg, wp, lp);
    }
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT CALLBACK floatWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        auto fh = reinterpret_cast<CuFloatWindow>(cs->lpCreateParams);
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(fh));
        if (auto* wf = lookupFloat(fh)) wf->hwnd = h;
    }
    if (msg == WM_NCDESTROY) {
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        return DefWindowProcW(h, msg, wp, lp);
    }
    auto fh = reinterpret_cast<CuFloatWindow>(GetWindowLongPtrW(h, GWLP_USERDATA));
    FloatWinImpl* w = lookupFloat(fh);
    // A window the core is tearing down (or no longer lists) is destroyed by the core only: a close a plug-in's removed() or
    // a dialog loop pumps meanwhile (WM_CLOSE, Alt+F4 / the close button as SC_CLOSE) must not DestroyWindow under it.
    if (msg == WM_CLOSE || (msg == WM_SYSCOMMAND && (wp & 0xFFF0) == SC_CLOSE)) {
        if (!w || w->destroying || w->closePending || w->bareClose) return 0;   // (a window that waits to close: hiding it would hide the dialog it owns)
    }
    if (!w) return DefWindowProcW(h, msg, wp, lp);

    switch (msg) {
    case WM_ERASEBKGND:
        erasePanelBackground(h, reinterpret_cast<HDC>(wp));
        return 1;
    case WM_PAINT:
        fillPanelBackground(h);
        return 0;
    case WM_ENTERSIZEMOVE:
        w->inSizeMove = true;
        return 0;
    case WM_EXITSIZEMOVE:
        w->inSizeMove = false;
        if (w->rectDirty) saveRectNow(w);
        return 0;
    case WM_MOVE:
        markRectDirty(w);
        break;
    case WM_TIMER:
        if (wp == kEditorTimer) { editorTick(fh); return 0; }
        break;
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYDOWN:
    case WM_SYSKEYUP:
        // Keys that reach the frame itself (no canvas focused, or sent by the mod): handed to Cubase as the canvas does.
        if ((w->editor || w->taskbar) && !((msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP) && wp == VK_F4) && postKeyToCubase(w, msg, wp, lp)) return 0;
        break;
    case WM_SYSCHAR:
    case WM_SYSDEADCHAR:
        // The character of an Alt+key the window forwarded as a key command: DefWindowProc would start the menu key
        // handling (SC_KEYMENU, a beep). Alt+Space stays Windows' (the system menu).
        if ((w->editor || w->taskbar) && wp != VK_SPACE) return 0;
        break;
    case WM_GETMINMAXINFO: {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
        UINT dpi = GetDpiForWindow(h);
        float sc = dpi ? dpi / 96.f : w->scale;
        RECT wr{ 0, 0,
                 std::max(1, (int)std::lround(w->minW * sc)),
                 std::max(1, (int)std::lround(w->minH * sc)) };
        AdjustWindowRectExForDpi(&wr, (DWORD)GetWindowLongW(h, GWL_STYLE), FALSE,
                                 (DWORD)GetWindowLongW(h, GWL_EXSTYLE), dpi ? dpi : 96);
        mmi->ptMinTrackSize.x = wr.right - wr.left;
        mmi->ptMinTrackSize.y = wr.bottom - wr.top;
        return 0;
    }
    case WM_DPICHANGED: {
        guardOwner(w->owner);
        w = lookupFloat(fh);
        if (!w) return 0;
        UINT dpi = HIWORD(wp);
        w->scale = dpi ? dpi / 96.f : 1.f;
        uint32_t beforeResize = w->resizeSeq;
        if (auto* prc = reinterpret_cast<const RECT*>(lp)) {
            SetWindowPos(h, nullptr, prc->left, prc->top,
                         prc->right - prc->left, prc->bottom - prc->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
        w = lookupFloat(fh);
        if (!w || w->creating) return 0;
        RECT crc{}; GetClientRect(h, &crc);
        w->dipW = crc.right / w->scale;
        w->dipH = crc.bottom / w->scale;
        // The window canvas fills the client area; the WM_SIZE that normally does this may not have come (same pixel size).
        if (w->canvas && w->canvas->hwnd())
            SetWindowPos(w->canvas->hwnd(), nullptr, 0, 0, std::max<LONG>(1, crc.right), std::max<LONG>(1, crc.bottom), SWP_NOZORDER | SWP_NOACTIVATE);
        w = lookupFloat(fh);
        if (!w) return 0;
        // SetWindowPos above usually sends WM_SIZE synchronously; only sync/notify here if it did not.
        if (w->resizeSeq == beforeResize) {
            ++w->resizeSeq;
            for (CuChildView vh : attachedViewsOf(fh))
                if (auto* v = lookupView(vh)) syncView(v);
            w = lookupFloat(fh);
            if (w && w->desc.onResized) {
                modFloatResized(w->owner, w->desc.onResized, w->desc.user, fh, w->dipW, w->dipH, w->scale);
            }
        }
        return 0;
    }
    case WM_SIZE: {
        if (wp == SIZE_MINIMIZED) {
            if (!w->creating) {
                for (CuChildView vh : attachedViewsOf(fh))
                    if (auto* v = lookupView(vh)) syncView(v);
                refreshCanvasVisibility(fh);       // a minimised window counts as hidden: its embeds close
            }
            return 0;
        }
        UINT dpi = GetDpiForWindow(h);
        w->scale = dpi ? dpi / 96.f : 1.f;
        int wPx = LOWORD(lp), hPx = HIWORD(lp);
        w->dipW = wPx / w->scale;
        w->dipH = hPx / w->scale;
        if (w->creating) return 0;
        ++w->resizeSeq;
        if (w->canvas && w->canvas->hwnd())
            SetWindowPos(w->canvas->hwnd(), nullptr, 0, 0, std::max(1, wPx), std::max(1, hPx), SWP_NOZORDER | SWP_NOACTIVATE);
        w = lookupFloat(fh);
        if (!w) return 0;
        markRectDirty(w);
        for (CuChildView vh : attachedViewsOf(fh))
            if (auto* v = lookupView(vh)) syncView(v);
        w = lookupFloat(fh);
        if (w && w->desc.onResized) {
            modFloatResized(w->owner, w->desc.onResized, w->desc.user, fh, w->dipW, w->dipH, w->scale);
        }
        refreshCanvasVisibility(fh);               // restored from minimised: visible again
        return 0;
    }
    case WM_ACTIVATE: {
        if (w->creating) return 0;
        int active = (LOWORD(wp) != WA_INACTIVE) ? 1 : 0;
        if (!active) {                             // the focus goes back to where it was (an embedded plug-in, the canvas)
            HWND f = GetFocus();
            w->lastFocus = (f && f != h && IsChild(h, f)) ? f : nullptr;
        }
        if (w->desc.onActivated) {
            modFloatActivated(w->owner, w->desc.onActivated, w->desc.user, fh, active);
        }
        if (active && lookupFloat(fh)) {
            for (CuChildView vh : attachedViewsOf(fh))
                if (auto* v = lookupView(vh); v && v->lastVisible == 1) requestFocus(v);
            focusInside(lookupFloat(fh));
        }
        return 0;
    }
    case WM_SETFOCUS: {
        if (w->creating) return 0;
        for (CuChildView vh : attachedViewsOf(fh))
            if (auto* v = lookupView(vh); v && v->lastVisible == 1) requestFocus(v);
        focusInside(lookupFloat(fh));
        return 0;
    }
    case WM_SHOWWINDOW: {
        if (!w->creating) {
            for (CuChildView vh : attachedViewsOf(fh))
                if (auto* v = lookupView(vh)) syncView(v);
            refreshCanvasVisibility(fh);
        }
        break;
    }
    case WM_CLOSE: {
        std::vector<std::pair<CuChildView, uint32_t>> prevAttached;
        for (CuChildView vh : attachedViewsOf(fh))
            if (auto* v = lookupView(vh)) prevAttached.push_back({ vh, v->focusSeq });
        int keepAlive = 1;
        ++g_inFloatCloseDepth;
        if (w->desc.onClose) {
            keepAlive = modFloatClose(w->owner, w->desc.onClose, w->desc.user, fh);
        }
        --g_inFloatCloseDepth;
        w = lookupFloat(fh);
        if (!w) return 0;                   // callback destroyed the float window itself
        if (keepAlive != 0) {
            guardOwner(w->owner);
            bool wasActive = (GetActiveWindow() == h);
            ShowWindow(h, SW_HIDE);
            for (CuChildView vh : attachedViewsOf(fh))
                if (auto* v = lookupView(vh)) syncView(v);
            w = lookupFloat(fh);
            if (wasActive && w && w->ownerHwnd && IsWindow(w->ownerHwnd))
                SetActiveWindow(w->ownerHwnd);
            // If onClose docked a child back into a visible canvas, push focus once after activating Cubase.
            for (auto& [vh, prevSeq] : prevAttached) {
                if (auto* v = lookupView(vh); v && v->mode == Mode::Canvas && v->lastVisible == 1 && v->focusSeq == prevSeq)
                    requestFocus(v);
            }
        } else {
            destroyFloatInternal(w, false, false, kCloseByMod);
        }
        return 0;
    }
    case WM_DESTROY: {
        // No WM_CLOSE came (the owner went away under an owned window): the mod hears of it here.
        if (!w->destroying && !w->creating) destroyFloatInternal(w, true);
        return DefWindowProcW(h, msg, wp, lp);
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void ensureClasses()
{
    if (g_classesRegistered) return;
    g_classesRegistered = true;

    WNDCLASSEXW wc{ sizeof wc };
    wc.hInstance = selfModule();
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);

    wc.lpfnWndProc = &parkWndProc;
    wc.lpszClassName = kParkClass;
    RegisterClassExW(&wc);

    wc.lpfnWndProc = &hostWndProc;
    wc.lpszClassName = kHostClass;
    RegisterClassExW(&wc);

    wc.lpfnWndProc = &floatWndProc;
    wc.lpszClassName = kFloatClass;
    RegisterClassExW(&wc);
}

HWND ensureParkWindow()
{
    ensureClasses();
    if (!g_parkHwnd || !IsWindow(g_parkHwnd)) {
        g_parkHwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                     kParkClass, L"",
                                     WS_POPUP | WS_CLIPCHILDREN,
                                     -32000, -32000, 16, 16,
                                     nullptr, nullptr, selfModule(), nullptr);
        if (!g_parkHwnd) CU_LOGE("childview: failed to create park HWND (%lu)", GetLastError());
    }
    return g_parkHwnd;
}

HWND findCubaseMainHwnd()
{
    DWORD pid = GetCurrentProcessId();
    auto isGood = [&](HWND h) -> bool {
        if (!h || !IsWindow(h) || !IsWindowVisible(h)) return false;
        DWORD p = 0;
        GetWindowThreadProcessId(h, &p);
        if (p != pid) return false;
        if (GetWindow(h, GW_OWNER) != nullptr) return false;
        wchar_t cls[64]{};
        if (GetClassNameW(h, cls, 64) > 0) {
            if (!wcscmp(cls, kParkClass) || !wcscmp(cls, kFloatClass) || !wcscmp(cls, L"CubaysPopup"))
                return false;
        }
        return true;
    };
    if (HWND fg = GetActiveWindow(); isGood(fg)) return fg;
    if (HWND fg = GetForegroundWindow(); isGood(fg)) return fg;

    struct Best { DWORD pid; HWND hwnd; long long area; } best{ pid, nullptr, -1 };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* b = reinterpret_cast<Best*>(lp);
        DWORD p = 0;
        GetWindowThreadProcessId(h, &p);
        if (p != b->pid || !IsWindowVisible(h) || GetWindow(h, GW_OWNER) != nullptr) return TRUE;
        wchar_t cls[64]{};
        if (GetClassNameW(h, cls, 64) > 0 &&
            (!wcscmp(cls, kParkClass) || !wcscmp(cls, kFloatClass) || !wcscmp(cls, L"CubaysPopup")))
            return TRUE;
        RECT rc{};
        if (!GetWindowRect(h, &rc)) return TRUE;
        long long area = (long long)(rc.right - rc.left) * (long long)(rc.bottom - rc.top);
        if (area > b->area) { b->area = area; b->hwnd = h; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&best));
    return best.hwnd;
}

// Every visible project window, topmost first: the root windows of the canvases the zones host (their binding has a zone). When
// no zone canvas exists (the Lower / Right Zone hidden), by the menu: Cubase's top-level windows (project, MixConsole, Key
// Editor ...) are all one window class with a title that ends in the project's name, but the project window's menu bar is the
// longest by far (Project, Audio, MIDI, Scores ... on top of what the editors have).
std::vector<HWND> projectWindows()
{
    std::vector<HWND> roots;
    for (Canvas* c : Canvas::all()) {
        if (!c->hwnd() || c->isPopup() || c->isWindowCanvas()) continue;
        CanvasBinding* b = c->binding();
        if (!b || !b->zone) continue;
        HWND r = GetAncestor(c->hwnd(), GA_ROOT);
        if (r && IsWindowVisible(r) && std::find(roots.begin(), roots.end(), r) == roots.end()) roots.push_back(r);
    }
    if (roots.empty()) {
        struct Ctx { DWORD pid; std::vector<std::pair<HWND, int>> win; } ctx{ GetCurrentProcessId(), {} };
        EnumWindows([](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            DWORD p = 0;
            GetWindowThreadProcessId(h, &p);
            if (p != c->pid || !IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
            wchar_t cn[64]{};
            if (GetClassNameW(h, cn, 64) < 20 || wcsncmp(cn, L"SteinbergWindowClass", 20) != 0) return TRUE;
            HMENU m = GetMenu(h);
            int n = m ? GetMenuItemCount(m) : 0;
            if (n > 0) c->win.push_back({ h, n });
            return TRUE;
        }, reinterpret_cast<LPARAM>(&ctx));
        int best = 0;
        for (auto& [h, n] : ctx.win) best = std::max(best, n);
        for (auto& [h, n] : ctx.win) if (n == best) roots.push_back(h);
    }
    std::vector<HWND> ordered;
    for (HWND t = GetTopWindow(nullptr); t; t = GetWindow(t, GW_HWNDNEXT))
        if (std::find(roots.begin(), roots.end(), t) != roots.end()) ordered.push_back(t);
    return ordered;
}

// The project window of the active project, null when it has none (yet). Cubase is asked; only when it cannot be (no project is
// active, not mapped) the project windows found on the screen decide. `opening`: the active project is there, its window not yet.
HWND activeProjectWindow(bool* opening = nullptr)
{
    void* own = nullptr;
    const bool told = cb::activeProjectWindow(own);
    if (opening) *opening = told && !own;
    return chooseProjectWindow(told, static_cast<HWND>(own), told ? std::vector<HWND>{} : projectWindows(), GetActiveWindow());
}

// The project window for a root window an owner canvas lives in: itself, or (an editor window's canvas) the project
// window that editor window belongs to.
HWND projectOfRoot(HWND root)
{
    if (!root) return nullptr;
    wchar_t cn[40]{};
    if (GetClassNameW(root, cn, 40) && !wcscmp(cn, kFloatClass)) {
        auto fh = reinterpret_cast<CuFloatWindow>(GetWindowLongPtrW(root, GWLP_USERDATA));
        if (FloatWinImpl* f = lookupFloat(fh)) return f->ownerHwnd;
        return nullptr;
    }
    return root;
}

void requestFocus(ChildViewImpl* v)
{
    if (!v || !lookupView(v->handle) || v->inFocusCb || v->inHostSwapDepth > 0 || v->destroying) return;
    if (g_shuttingDown || g_unloadingOwners.count(v->owner)) return;
    if (v->lastParked != 0 || v->lastVisible != 1) return;
    if (!v->desc.onFocusRequested) return;
    CuChildView vh = v->handle;
    ++v->focusSeq;
    v->inFocusCb = true;
    {
        modFocusReq(v->owner, v->desc.onFocusRequested, v->desc.user, vh);
    }
    if (auto* v2 = lookupView(vh)) v2->inFocusCb = false;
}

void syncView(ChildViewImpl* v, bool forceNotify)
{
    if (!v) return;
    CuChildView vh = v->handle;
    if (!lookupView(vh) || v->destroying) return;
    guardOwner(v->owner);
    v = lookupView(vh);
    if (!v || v->destroying) return;
    uint32_t mySeq = ++v->syncSeq;
    auto stillCurrent = [&]() -> ChildViewImpl* {
        ChildViewImpl* cur = lookupView(vh);
        return (cur && !cur->destroying && cur->syncSeq == mySeq) ? cur : nullptr;
    };

    HWND targetHost = nullptr;
    int parked = 1;
    int wPx = 0, hPx = 0;
    float scale = 1.f;
    int effVis = 0;

    FloatWinImpl* fw = (v->mode == Mode::Float) ? lookupFloat(v->floatHandle) : nullptr;

    if (v->mode == Mode::Canvas && v->canvas && Canvas::isAlive(v->canvas) &&
        v->canvas->hwnd() && !v->canvas->inInitialAttach() &&
        v->dockHostHwnd && IsWindow(v->dockHostHwnd)) {
        HWND dh = v->dockHostHwnd;
        scale = Canvas::safeScale(v->canvas);
        CuRect dip = v->hasCanvasBounds ? v->canvasDipRect : v->canvas->bounds();
        int xPx = (int)std::lround(dip.x * scale);
        int yPx = (int)std::lround(dip.y * scale);
        wPx = std::max(0, (int)std::lround(dip.w * scale));
        hPx = std::max(0, (int)std::lround(dip.h * scale));
        bool show = v->userVisible && v->canvas->visible() && wPx > 0 && hPx > 0;
        SetWindowPos(dh, nullptr, xPx, yPx, std::max(1, wPx), std::max(1, hPx),
                     SWP_NOZORDER | SWP_NOACTIVATE);
        v = stillCurrent();
        if (!v || v->dockHostHwnd != dh || !IsWindow(dh)) return;
        bool curVis = (GetWindowLongW(dh, GWL_STYLE) & WS_VISIBLE) != 0;
        if (show != curVis) {
            ShowWindow(dh, show ? SW_SHOWNA : SW_HIDE);
            v = stillCurrent();
            if (!v || v->dockHostHwnd != dh || !IsWindow(dh)) return;
        }
        targetHost = dh;
        parked = 0;
        effVis = show ? 1 : 0;
    } else if (fw && fw->hwnd && IsWindow(fw->hwnd) &&
               v->dockHostHwnd && IsWindow(v->dockHostHwnd)) {
        HWND dh = v->dockHostHwnd;
        scale = fw->scale > 0.1f ? fw->scale : 1.f;
        int xPx = 0, yPx = 0;
        if (v->hasFloatBounds) {
            xPx = (int)std::lround(v->floatDipRect.x * scale);
            yPx = (int)std::lround(v->floatDipRect.y * scale);
            wPx = std::max(0, (int)std::lround(v->floatDipRect.w * scale));
            hPx = std::max(0, (int)std::lround(v->floatDipRect.h * scale));
        } else {
            RECT crc{};
            GetClientRect(fw->hwnd, &crc);
            wPx = std::max(0, (int)(crc.right - crc.left));
            hPx = std::max(0, (int)(crc.bottom - crc.top));
        }
        bool winVis = IsWindowVisible(fw->hwnd) != FALSE && !IsIconic(fw->hwnd);
        bool show = v->userVisible && winVis && wPx > 0 && hPx > 0;
        SetWindowPos(dh, nullptr, xPx, yPx, std::max(1, wPx), std::max(1, hPx),
                     SWP_NOZORDER | SWP_NOACTIVATE);
        v = stillCurrent();
        if (!v || v->dockHostHwnd != dh || !IsWindow(dh)) return;
        bool curVis = (GetWindowLongW(dh, GWL_STYLE) & WS_VISIBLE) != 0;
        if (show != curVis) {
            ShowWindow(dh, show ? SW_SHOWNA : SW_HIDE);
            v = stillCurrent();
            if (!v || v->dockHostHwnd != dh || !IsWindow(dh)) return;
        }
        targetHost = dh;
        parked = 0;
        effVis = show ? 1 : 0;
    } else {
        if (!v->parkHwnd || !IsWindow(v->parkHwnd)) v->parkHwnd = createParkSlot(ensureParkWindow());
        targetHost = v->parkHwnd;
        parked = 1;
        wPx = 0;
        hPx = 0;
        scale = 1.f;
        effVis = 0;
    }

    // When hiding/parking from a visible state, notify visibility=0 BEFORE onHostChanged
    // so the child hides before reparenting and lastVisible is already 0 during host swap.
    if (effVis == 0 && v->lastVisible == 1) {
        v->lastVisible = 0;
        if (v->desc.onVisibilityChanged) {
            modVisChanged(v->owner, v->desc.onVisibilityChanged, v->desc.user, vh, 0);
        }
        v = stillCurrent();
        if (!v) return;
    }

    bool hostChanged = forceNotify ||
                       targetHost != v->lastHostHwnd ||
                       parked != v->lastParked ||
                       wPx != v->lastWPx ||
                       hPx != v->lastHPx ||
                       std::fabs(scale - v->lastScale) > 0.001f;
    if (hostChanged) {
        v->lastHostHwnd = targetHost;
        v->lastParked = parked;
        v->lastWPx = wPx;
        v->lastHPx = hPx;
        v->lastScale = scale;
        if (v->desc.onHostChanged && targetHost) {
            modHostChanged(v->owner, v->desc.onHostChanged, v->desc.user, vh,
                           targetHost, parked, wPx, hPx, scale);
        }
    }
    v = stillCurrent();
    if (!v) return;

    if (effVis != v->lastVisible) {
        v->lastVisible = effVis;
        if (v->desc.onVisibilityChanged) {
            modVisChanged(v->owner, v->desc.onVisibilityChanged, v->desc.user, vh, effVis);
        }
    }
}

void swapDockHost(ChildViewImpl* v, HWND newHost, bool rescueHide)
{
    if (!v) return;
    CuChildView vh = v->handle;
    std::string owner = v->owner;
    HWND oldHost = v->dockHostHwnd;
    // Detach GWLP_USERDATA on oldHost before syncView so reparenting a focused native child
    // inside onHostChanged cannot trigger a re-entrant WM_SETFOCUS -> onFocusRequested.
    if (oldHost && oldHost != newHost && IsWindow(oldHost))
        SetWindowLongPtrW(oldHost, GWLP_USERDATA, 0);
    v->dockHostHwnd = newHost;
    HWND prevOld = v->swapOldHost;
    if (oldHost != newHost) v->swapOldHost = oldHost;
    ++v->inHostSwapDepth;
    syncView(v, true);
    ChildViewImpl* alive = lookupView(vh);
    if (alive) {
        if (alive->inHostSwapDepth > 0) --alive->inHostSwapDepth;
        alive->swapOldHost = prevOld;
    }
    if (oldHost && oldHost != newHost && IsWindow(oldHost)) {
        guardOwner(owner, { oldHost });     // a callback above may have faulted: before anything is moved or destroyed
        if (alive) {
            HWND curDock = alive->dockHostHwnd;
            HWND rescueTarget = (curDock && curDock != oldHost && IsWindow(curDock)) ? curDock : alive->parkHwnd;
            bool hideOnRescue = (rescueTarget == alive->parkHwnd) ? rescueHide : false;
            rescueDirectChildren(oldHost, rescueTarget, hideOnRescue);
        }
        // If onHostChanged destroyed `v`, destroy oldHost directly without rescuing children onto g_parkHwnd.
        SetWindowLongPtrW(oldHost, GWLP_USERDATA, 0);
        DestroyWindow(oldHost);
    }
}

void parkView(ChildViewImpl* v)
{
    if (!v || !lookupView(v->handle)) return;
    v->mode = Mode::Parked;
    v->canvas = nullptr;
    v->floatHandle = nullptr;
    swapDockHost(v, nullptr, true);
}

// A visible popup owned by `owner`: the dialog a plug-in in the window opened (it runs its own message loop on the stack of the
// plug-in that opened it). Tooltips and other no-activate popups do not count. A dialog Cubase's own prompt disabled is still
// there (enabledOnly false); enabledOnly is for the prompt of Cubase's project window, the one that is the active modal.
// When modalOnly is true (owner is Cubase's project window), owned tool / floating palette windows (WS_EX_TOOLWINDOW, e.g.
// Cubase's Always-on-Top plug-in editors and UPanel) and owned editor / document frames (WS_EX_APPWINDOW, WS_MINIMIZEBOX,
// or non-WS_POPUP non-dialog windows) are skipped, while standard Win32 dialogs (#32770 / WC_DIALOG),
// WS_EX_DLGMODALFRAME windows, and Cubase's native WS_POPUP modal dialogs still match.
// When modalOnly is false (owner is our own float window, already disabled), keep the broader check so no plug-in's custom
// modal dialog is missed.
// When chain is true, everything the owner's destruction takes with it counts: a popup behind other owned windows (a plug-in's
// helper window that owns the dialog), and a dialog that is not visible yet or was hidden with its owner.
struct OwnedPopupFind { HWND owner; bool enabledOnly; bool modalOnly; bool chain; bool found; };

bool ownerChainHas(HWND h, HWND owner)
{
    int depth = 0;
    for (HWND o = GetWindow(h, GW_OWNER); o && depth < 32; o = GetWindow(o, GW_OWNER), ++depth)
        if (o == owner) return true;
    return false;
}

BOOL CALLBACK findOwnedPopup(HWND h, LPARAM lp)
{
    auto* f = reinterpret_cast<OwnedPopupFind*>(lp);
    if (f->chain ? !ownerChainHas(h, f->owner) : GetWindow(h, GW_OWNER) != f->owner) return TRUE;
    if (!IsWindowVisible(h) && !(f->chain && isDialog(h))) return TRUE;
    if (f->enabledOnly && !IsWindowEnabled(h)) return TRUE;
    LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if (ex & WS_EX_NOACTIVATE) return TRUE;
    wchar_t cn[40]{};
    if (GetClassNameW(h, cn, 40) &&
        (wcscmp(cn, L"tooltips_class32") == 0 || wcscmp(cn, kFloatClass) == 0 ||
         wcscmp(cn, kParkClass) == 0 || wcscmp(cn, L"CubaysPopup") == 0 ||
         wcscmp(cn, L"CubaysTooltip") == 0)) return TRUE;
    if (f->modalOnly) {
        if (ex & (WS_EX_TOOLWINDOW | WS_EX_APPWINDOW)) return TRUE;
        if (!isDialog(h) && !(ex & WS_EX_DLGMODALFRAME)) {
            LONG_PTR st = GetWindowLongPtrW(h, GWL_STYLE);
            // Narrowed from (WS_MINIMIZEBOX | WS_MAXIMIZEBOX) to WS_MINIMIZEBOX: Cubase's sizable WS_POPUP modal dialogs
            // can carry WS_MAXIMIZEBOX without WS_EX_DLGMODALFRAME; skipping WS_MINIMIZEBOX (along with TOOLWINDOW,
            // APPWINDOW and non-WS_POPUP) excludes modeless editor frames as a low-risk trade-off against rare
            // minimisable dialogs in a double-modal overlap.
            if (st & WS_MINIMIZEBOX) return TRUE;
            if (!(st & WS_POPUP)) return TRUE;
        }
    }
    f->found = true;
    return FALSE;
}

bool hasOwnedPopup(HWND owner, bool enabledOnly, bool modalOnly = false)
{
    OwnedPopupFind f{ owner, enabledOnly, modalOnly, false, false };
    EnumWindows(&findOwnedPopup, reinterpret_cast<LPARAM>(&f));
    return f.found;
}

// A dialog or menu of the window's own is open: anything its destruction would take with it (OwnedPopupFind::chain), or a
// native menu that belongs to it or to a window it owns.
bool ownsOpenDialogOrMenu(HWND owner)
{
    OwnedPopupFind f{ owner, false, false, true, false };
    EnumWindows(&findOwnedPopup, reinterpret_cast<LPARAM>(&f));
    if (f.found) return true;
    GUITHREADINFO gi{ sizeof gi };
    if (!GetGUIThreadInfo(GetCurrentThreadId(), &gi) || !(gi.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE))) return false;
    HWND root = gi.hwndMenuOwner ? GetAncestor(gi.hwndMenuOwner, GA_ROOT) : nullptr;
    return root && (root == owner || ownerChainHas(root, owner));
}

// Before Windows destroys a project window, clear GWLP_HWNDPARENT on any Always-on-Top editor window or taskbar window it owns
// so Windows does not synchronously destroy our float (and any modal dialog it owns) inside DestroyWindow(owner). The editor
// window then closes through the core's normal path (onProjectChanged / editorTick / closeEditorWindows ->
// destroyFloatInternal with PROJECT_CHANGED / SHUTDOWN and W2f modal wait); the taskbar window stays.
// The same before a project window is minimised, for the taskbar window: Windows hides what a minimised window owns, and its
// taskbar button with it.
LRESULT CALLBACK cbtProc(int code, WPARAM wp, LPARAM lp)
{
    const int cmd = code == HCBT_MINMAX ? LOWORD(lp) : 0;
    const bool minimise = cmd == SW_MINIMIZE || cmd == SW_SHOWMINIMIZED || cmd == SW_SHOWMINNOACTIVE || cmd == SW_FORCEMINIMIZE;
    if ((code == HCBT_DESTROYWND || minimise) && wp) {
        HWND dying = reinterpret_cast<HWND>(wp);
        // Snapshot matching HWNDs before mutating owner, and include floats mid-closeNow (w->destroying) so a re-entrant
        // DestroyWindow(proj) inside a plug-in's removed() cannot destroy our float HWND under closeNow.
        std::vector<HWND> detach;
        for (auto& [id, w] : g_floats) {
            if (!w || !(w->taskbar || (w->editor && !minimise)) || !w->hwnd || !IsWindow(w->hwnd)) continue;
            if (GetWindow(w->hwnd, GW_OWNER) != dying) continue;
            detach.push_back(w->hwnd);
            if (w->taskbar) w->tabTicks = kTabTicks;
        }
        for (HWND h : detach) {
            if (IsWindow(h) && GetWindow(h, GW_OWNER) == dying)
                SetWindowLongPtrW(h, GWLP_HWNDPARENT, 0);
        }
    }
    return CallNextHookEx(g_cbtHook, code, wp, lp);
}

void ensureCbtHook()
{
    if (g_cbtHook) return;
    g_cbtHook = SetWindowsHookExW(WH_CBT, &cbtProc, nullptr, GetCurrentThreadId());
    if (!g_cbtHook) CU_LOGW("childview: WH_CBT hook failed (%lu)", GetLastError());
}

// owns-modal(W) (embed-modal-contract.md section 1): the window is disabled by someone other than the core, or by the core for
// a Cubase prompt while a popup it owns is open (a modeless popup beside an enabled window is no modal loop). Destroying it
// would destroy a modal dialog it owns. Pure: it tears nothing down and calls no plug-in or mod.
bool windowModalBusy(const FloatWinImpl* w)
{
    if (!w || !w->hwnd || !IsWindow(w->hwnd) || IsWindowEnabled(w->hwnd)) return false;
    return !w->disabledByUs || hasOwnedPopup(w->hwnd, false);
}

// A core close (project changed, project window gone) waits only for what the window really owns: Cubase's progress window
// disables it as well, for as long as the activation of a project takes.
bool coreCloseMustWait(const FloatWinImpl* w)
{
    if (!windowModalBusy(w)) return false;
    CloseState s{};
    s.disabledByUs = w->disabledByUs;
    s.onScreen = IsWindowVisible(w->hwnd) && !IsIconic(w->hwnd);
    s.ownsPopup = hasOwnedPopup(w->hwnd, false);
    s.ownsOpen = ownsOpenDialogOrMenu(w->hwnd);
    if (coreCloseWaits(s)) return true;
    CU_LOGI("[%s] %s window %p: disabled, but no dialog or menu of its own is open: closing now", w->owner.c_str(),
            w->editor ? "editor" : "owned", (void*)w->hwnd);
    return false;
}

// The window found again by its handle after foreign code ran, also while it is being destroyed (lookupFloat hides those).
FloatWinImpl* lookupAny(CuFloatWindow fh)
{
    auto it = g_floats.find(reinterpret_cast<uintptr_t>(fh));
    return it != g_floats.end() ? it->second : nullptr;
}

// A close pending (W2f / W2b) runs on the window's timer: an owned window gets the editor window's timer for it.
void armCloseWait(FloatWinImpl* w)
{
    if (!w->closeWaitSince) w->closeWaitSince = GetTickCount64();
    w->closeWaitWarned = false;
    if (!w->editor && w->hwnd && IsWindow(w->hwnd)) SetTimer(w->hwnd, kEditorTimer, kEditorTimerMs, nullptr);
}

// W1 / W2f -> W2b (the mod asked, or is unloading / faulted, while owns-modal(W)): the canvas is destroyed now (its embeds
// torn down, or parked when their plug-in is busy; the mod is told as for a destroy unless it is unloading), the handle
// is dead for the mod, no pointer into it is kept; only the frame waits for its dialog (editorTick) and then goes,
// nobody told.
void closeBare(CuFloatWindow fh, bool unloading)
{
    FloatWinImpl* w = lookupFloat(fh);
    if (!w || w->bareClose) return;
    w->bareClose = true;               // from here WM_CLOSE / SC_CLOSE are swallowed and a nested destroy does nothing
    w->modGone = true;
    w->closePending = 0;
    w->desc.onClose = nullptr; w->desc.onResized = nullptr; w->desc.onActivated = nullptr; w->desc.onDestroyed = nullptr;
    w->desc.canvas = nullptr; w->desc.title = nullptr; w->desc.user = nullptr;
    armCloseWait(w);
    CU_LOGW("[%s] %s window %p: %s while a dialog it owns is open: its canvas goes now, the frame when the dialog is closed (W2b)",
            w->owner.c_str(), w->editor ? "editor" : "owned", (void*)w->hwnd, unloading ? "its mod is unloading" : "destroy requested by the mod");
    for (CuChildView vh : attachedViewsOf(fh))
        if (auto* v = lookupView(vh)) parkView(v);
    if (!(w = lookupFloat(fh))) return;
    if (Canvas* c = w->canvas) {
        w->canvas = nullptr;
        if (Canvas::isAlive(c)) {
            if (unloading) c->muteForUnload();   // the mod already ran CubaysModExit
            c->removed();                        // the embed hook hears "going": a busy plug-in's view is parked
            c->clearWindow();
            c->release();
        }
    }
}

// The close itself (W1 with no dialog of its own, W2 when the dialog is gone, shutdown, destroyed from outside).
void closeNow(FloatWinImpl* w, bool externalDestroy, bool tellMod, int embedReason)
{
    LARGE_INTEGER fq{}, tc0{}, tc1{}, tc2{}, tc3{}, tc4{};
    QueryPerformanceFrequency(&fq);
    QueryPerformanceCounter(&tc0);
    auto msBetween = [&](LARGE_INTEGER a, LARGE_INTEGER b) { return (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)fq.QuadPart; };
    CuFloatWindow fh = w->handle;
    const bool unloading = embedReason == kCloseByUnload || g_unloadingOwners.count(w->owner) != 0;
    if (embedReason == kCloseByMod || embedReason == kCloseByUnload) { embedReason = 0; tellMod = false; }
    if (embedReason == CU_EMBED_CLOSED_SHUTDOWN && !g_shuttingDown && windowModalBusy(w))
        CU_LOGW("[%s] %s window %p: closed at shutdown with a modal dialog of it open (L2)", w->owner.c_str(), w->editor ? "editor" : "owned", (void*)w->hwnd);
    if (w->rectDirty) saveRectNow(w);            // while the window still has its rect
    w->destroying = true;                        // from here lookupFloat hides it: no nested close, no API call acts on it
    if (w->projDisabledByUs) {                   // the project window was disabled for this window's dialog: never left disabled
        w->projDisabledByUs = false;
        if (w->ownerHwnd && IsWindow(w->ownerHwnd)) EnableWindow(w->ownerHwnd, TRUE);
    }
    // Hide the frame immediately (w->destroying is already true, so floatWndProc ignores WM_SHOWWINDOW/WM_ACTIVATE):
    // closing feels instant instead of keeping the window frozen on screen while embeds/canvas tear down.
    if (!externalDestroy && w->hwnd && IsWindow(w->hwnd) && IsWindowVisible(w->hwnd)) {
        ShowWindow(w->hwnd, SW_HIDE);
        if (!(w = lookupAny(fh))) return;
    }

    // Park any CuChildView hosted inside this floating window BEFORE destroying its HWND.
    for (CuChildView vh : attachedViewsOf(fh))
        if (auto* v = lookupView(vh)) parkView(v);
    if (!(w = lookupAny(fh))) return;
    QueryPerformanceCounter(&tc1);

    // The embeds get the core's reason (a busy plug-in's view is parked, closed for the mod).
    if (embedReason && g_embedCloser && w->canvas && Canvas::isAlive(w->canvas) && w->canvas->hwnd() && !unloading) {
        g_embedCloser(w->canvas->hwnd(), embedReason);
        if (!(w = lookupAny(fh))) return;
    }
    QueryPerformanceCounter(&tc2);

    // The window canvas goes first, while the window is still there: hidden (its embeds close, the mod hears
    // visibility 0), detached, destroyed. `destroying` already makes every host call on this window a no-op.
    if (Canvas* c = w->canvas) {
        w->canvas = nullptr;
        if (Canvas::isAlive(c)) {
            if (unloading) c->muteForUnload();   // the mod already ran CubaysModExit
            c->removed();
            c->clearWindow();
            c->release();
        }
        if (!(w = lookupAny(fh))) return;
    }
    QueryPerformanceCounter(&tc3);

    // The parked views whose root was this window: reaped now when their plug-in is not busy (its death would destroy the
    // plug-in's owned windows before their removed()).
    if (g_parkedReaper && w->hwnd && IsWindow(w->hwnd)) {
        g_parkedReaper(w->hwnd);
        if (!(w = lookupAny(fh))) return;
    }

    std::string owner = w->owner;
    auto onDestroyed = w->desc.onDestroyed;
    void* user = w->desc.user;

    g_floats.erase(reinterpret_cast<uintptr_t>(fh));
    HWND h = w->hwnd;
    w->hwnd = nullptr;
    if (h && IsWindow(h)) {
        if (!externalDestroy) guardOwner(owner, { h });
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        if (!externalDestroy) {
            DestroyWindow(h);
            QueryPerformanceCounter(&tc4);
            CU_LOGI("[%s] window %p destroyed (perf: total=%.1fms pre=%.1fms embedClose=%.1fms canvasRem=%.1fms destroyWin=%.1fms)",
                    owner.c_str(), (void*)h, msBetween(tc0, tc4), msBetween(tc0, tc1), msBetween(tc1, tc2),
                    msBetween(tc2, tc3), msBetween(tc3, tc4));
        }
    }
    delete w;

    if (tellMod && onDestroyed && !g_shuttingDown && !g_unloadingOwners.count(owner)) {
        modFloatDestroyed(owner, onDestroyed, user, fh);
    }
}

// Every close of a float window of either kind goes through here (contract section 3, window events). Outside shutdown and a
// destruction from outside, a window is never destroyed while owns-modal(W) (invariant 14): a core reason waits with the
// canvas live (W2f, the first reason kept, the mod told at the real close), but only for a dialog or menu that is there
// (coreCloseMustWait); the mod's request, its unload or fault destroys the canvas now and leaves only the frame waiting (W2b).
// editorTick ends both once the dialog is gone.
void destroyFloatInternal(FloatWinImpl* w, bool externalDestroy, bool tellMod, int embedReason)
{
    if (!w || !lookupFloat(w->handle) || w->destroying) return;
    CuFloatWindow fh = w->handle;
    const bool atShutdown = g_shuttingDown || embedReason == CU_EMBED_CLOSED_SHUTDOWN;
    if (!externalDestroy && !atShutdown) {
        const bool unloading = embedReason == kCloseByUnload || g_unloadingOwners.count(w->owner) != 0;
        if (w->bareClose) return;                // W2b: only its dialog's end, shutdown or Windows end it
        if (windowModalBusy(w)) {                // owns-modal(W)
            if (embedReason == kCloseByMod || unloading || embedReason == 0) {
                closeBare(fh, unloading);
                return;
            }
            if (coreCloseMustWait(w)) {
                if (!w->closePending) {          // W2f, the first reason kept
                    w->closePending = embedReason;
                    armCloseWait(w);
                    CU_LOGW("[%s] %s window %p: a dialog it owns is open, closing (reason %d) waits for it (W2f)", w->owner.c_str(),
                            w->editor ? "editor" : "owned", (void*)w->hwnd, embedReason);
                }
                return;
            }
        }
    }
    closeNow(w, externalDestroy, tellMod, embedReason);
}

// The two windows share their modal state: a disabled project window (a Cubase prompt) disables the editor window too, as
// Cubase's own windows are; and a window a plug-in's dialog disabled (the dialog is owned by it) disables the project window,
// as the Lower Zone's dialogs do (they are owned by the project window). Without that the user could close or switch the
// project, delete the insert or quit while the plug-in's message loop runs, and the teardown would run under it.
// Each side is enabled again only by the one that disabled it; a window someone else disabled stays as it is. It runs on the
// window's tick (50 ms), not on WM_ENABLE: Cubase's own prompts disable its windows one after the other, and a reaction between
// two of them would take the editor window for a plug-in's dialog (and hold the project window disabled under Cubase's prompt).
void followModalState(CuFloatWindow fh)
{
    FloatWinImpl* w = lookupFloat(fh);
    if (!w || !w->editor || w->creating || !w->hwnd || w->inModalSync) return;
    HWND proj = w->ownerHwnd;
    if (!proj || !IsWindow(proj)) return;
    w->inModalSync = true;
    HWND self = w->hwnd;
    const char* owner = w->owner.c_str();
    bool projEn = IsWindowEnabled(proj) != FALSE;
    bool selfEn = IsWindowEnabled(self) != FALSE;
    bool alive = true;
    if (!selfEn && w->projDisabledByUs && !w->disabledByUs) {
        // A dialog opened over a window that was disabled already (a Cubase prompt was up) leaves it disabled when it closes: Windows
        // enables an owner only if the dialog disabled it. Once no dialog of the window is left, the disable is nobody's any more
        // and both windows would stay disabled for good.
        // (A minimised or hidden window hides its dialog with it: not seen, not stale.)
        if (IsIconic(self) || !IsWindowVisible(self) || hasOwnedPopup(self, false)) w->staleSince = 0;
        else if (!w->staleSince) w->staleSince = GetTickCount64();
        else if (GetTickCount64() - w->staleSince >= kStaleModalMs) {
            CU_LOGW("[%s] editor window %p: the dialog that disabled it is gone and it was left disabled: enabled again", owner, (void*)self);
            w->staleSince = 0;
            EnableWindow(self, TRUE);
            alive = lookupFloat(fh) != nullptr;
            selfEn = true;
        }
    } else {
        w->staleSince = 0;
    }
    if (alive && w->projDisabledByUs && (selfEn || w->disabledByUs)) {
        // No dialog of the window is left: the project window is ours to give back, unless a prompt of Cubase's is up on it (Cubase
        // opened it over the window we hold disabled, and it does not enable what it did not disable): then it waits for the prompt
        // (at most kProjPromptCapMs) and the editor window follows it meanwhile.
        ULONGLONG now = GetTickCount64();
        if (projEn) {
            w->projDisabledByUs = false;
            w->projWaitSince = 0;
        } else if (hasOwnedPopup(proj, true, /*modalOnly=*/true) && (!w->projWaitSince || now - w->projWaitSince < kProjPromptCapMs)) {
            if (!w->projWaitSince) {
                w->projWaitSince = now;
                CU_LOGI("[%s] editor window %p: the project window stays disabled, a prompt of it is open", owner, (void*)self);
            }
        } else {
            CU_LOGI("[%s] editor window %p enabled again: the project window is enabled", owner, (void*)self);
            w->projDisabledByUs = false;
            w->projWaitSince = 0;
            EnableWindow(proj, TRUE);
            alive = lookupFloat(fh) != nullptr;
            projEn = IsWindowEnabled(proj) != FALSE;
        }
    }
    if (alive && selfEn && !projEn) {                     // a Cubase prompt: the window follows
        CU_LOGI("[%s] editor window %p disabled with the project window", owner, (void*)self);
        w->disabledByUs = true;
        EnableWindow(self, FALSE);
        alive = lookupFloat(fh) != nullptr;
        selfEn = false;
    } else if (alive && !selfEn && projEn && w->disabledByUs) {
        w->disabledByUs = false;
        if (hasOwnedPopup(self, false)) {                 // the prompt closed while a dialog of the window is open: that dialog now owns the state
            CU_LOGI("[%s] editor window %p stays disabled: a dialog of it is open", owner, (void*)self);
        } else {
            CU_LOGI("[%s] editor window %p enabled with the project window", owner, (void*)self);
            EnableWindow(self, TRUE);
            alive = lookupFloat(fh) != nullptr;
            selfEn = true;
        }
    } else if (alive && selfEn) {
        w->disabledByUs = false;                          // someone else enabled it meanwhile: nothing of ours left to undo
    }
    if (alive && (w = lookupFloat(fh))) {
        projEn = IsWindowEnabled(proj) != FALSE;
        if (!selfEn && !w->disabledByUs && projEn) {      // someone else disabled the window: the project window follows
            CU_LOGI("[%s] editor window %p disabled by a dialog of its own: the project window is disabled too", owner, (void*)self);
            w->projDisabledByUs = true;
            EnableWindow(proj, FALSE);
        }
    }
    if (FloatWinImpl* w2 = lookupFloat(fh)) w2->inModalSync = false;
}

// A waiting close (W2f / W2b) of a window someone else disabled with no dialog of it open (a dialog opened over a window
// that was disabled already leaves it disabled; a plug-in that disables it and never shows one) is not waiting for
// anything: after kStaleCloseMs it goes on (both kinds; followModalState's recovery is the editor kind's and only for the
// case it handles). A minimised or hidden window hides its dialog with it: not stale.
bool closeWaitStale(FloatWinImpl* w)
{
    if (w->disabledByUs || IsIconic(w->hwnd) || !IsWindowVisible(w->hwnd) || hasOwnedPopup(w->hwnd, false)) {
        w->closeStaleSince = 0;
        return false;
    }
    ULONGLONG now = GetTickCount64();
    if (!w->closeStaleSince) w->closeStaleSince = now;
    if (now - w->closeStaleSince < kStaleCloseMs) return false;
    CU_LOGW("[%s] %s window %p: disabled with no dialog of it open for %llu ms: its close (%s) goes on", w->owner.c_str(),
            w->editor ? "editor" : "owned", (void*)w->hwnd, (unsigned long long)(now - w->closeStaleSince),
            w->bareClose ? "W2b" : "W2f");
    return true;
}

void syncTaskbarTab(HWND h, bool showTab)
{
    if (!h || !IsWindow(h) || !IsWindowVisible(h)) return;
    ITaskbarList* tbl = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&tbl))) && tbl) {
        if (SUCCEEDED(tbl->HrInit())) {
            if (showTab) tbl->AddTab(h);
            else tbl->DeleteTab(h);
        }
        tbl->Release();
    }
}

// Makes `owner` the owner of `h` (null: none). On the screen, `h` goes directly above it if it is behind it, without jumping
// over other apps above the owner.
void setOwner(HWND h, HWND owner, UINT swp)
{
    SetWindowLongPtrW(h, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(owner));
    HWND after = nullptr;
    bool above = !owner || !IsWindowVisible(h) || !IsWindowVisible(owner);
    for (HWND t = above ? nullptr : GetWindow(h, GW_HWNDNEXT); t && !above; t = GetWindow(t, GW_HWNDNEXT)) above = t == owner;
    if (above) {
        swp |= SWP_NOZORDER;
    } else {
        HWND prev = GetWindow(owner, GW_HWNDPREV);
        while (prev && (prev == h || (GetWindowLongW(prev, GWL_EXSTYLE) & WS_EX_TOPMOST)))
            prev = GetWindow(prev, GW_HWNDPREV);
        after = prev ? prev : HWND_TOP;
    }
    SetWindowPos(h, after, 0, 0, 0, 0, swp | SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

// A window can have an owner that is on the screen only: Windows hides what a minimised window owns.
bool canOwn(HWND h) { return h && IsWindow(h) && IsWindowVisible(h) && !IsIconic(h); }

// The active project's window as Cubase tells it, null without a project (activeProjectWindow would then take the Hub or MediaBay).
HWND toldProjectWindow()
{
    void* own = nullptr;
    return cb::activeProjectWindow(own) ? static_cast<HWND>(own) : nullptr;
}

// A taskbar window belongs above the active project's window: owned by it while that is on the screen, by nobody otherwise.
void followProject(FloatWinImpl* w)
{
    HWND proj = toldProjectWindow();
    HWND want = canOwn(proj) ? proj : nullptr;
    w->ownerHwnd = proj;
    HWND now = GetWindow(w->hwnd, GW_OWNER);
    if (now == want) {
        if (w->tabTicks && (w->tabTicks-- == kTabTicks || !w->tabTicks)) syncTaskbarTab(w->hwnd, true);
        return;
    }
    w->tabTicks = kTabTicks;
    CU_LOGI("[%s] taskbar window %p: owner %p -> %p (project window %p)", w->owner.c_str(), (void*)w->hwnd, (void*)now, (void*)want, (void*)proj);
    setOwner(w->hwnd, want, 0);
}

// The window's own timer (an editor or taskbar window always, an owned window while a close waits): an editor window follows its
// project window (gone: it goes too) and keeps the shared modal state, a taskbar window goes to the active project's window;
// both write a moved / sized rect once the change has settled; any kind finishes a close that waits for its dialog (W2f / W2b).
void editorTick(CuFloatWindow fh)
{
    FloatWinImpl* w = lookupFloat(fh);
    if (!w || w->creating) return;
    HWND proj = w->ownerHwnd;
    if (w->editor) {
        followModalState(fh);
        if (!(w = lookupFloat(fh))) return;
    }
    if (w->closePending || w->bareClose) {
        if (windowModalBusy(w) && !closeWaitStale(w)) {
            ULONGLONG now = GetTickCount64();
            if (!w->closeWaitWarned && w->closeWaitSince && now - w->closeWaitSince >= kCloseWaitWarnMs) {
                w->closeWaitWarned = true;
                CU_LOGW("[%s] %s window %p: its close (%s) has waited %llu ms for a dialog it owns", w->owner.c_str(),
                        w->editor ? "editor" : "owned", (void*)w->hwnd, w->bareClose ? "W2b" : "W2f",
                        (unsigned long long)(now - w->closeWaitSince));
            }
            return;
        }
        int reason = w->closePending;
        bool bare = w->bareClose;
        CU_LOGI("[%s] %s window %p: %s after %llu ms, closing (%s)", w->owner.c_str(), w->editor ? "editor" : "owned",
                (void*)w->hwnd, w->closeStaleSince ? "no dialog of it is open" : "the dialog it owns is closed",
                (unsigned long long)(GetTickCount64() - w->closeWaitSince),
                bare ? "W2b: the frame, nobody told" : "W2f: with the kept reason");
        if (bare) closeNow(w, false, false, 0);
        else closeNow(w, false, true, reason);
        return;
    }
    if (!w->editor && !w->taskbar) return;
    if (w->taskbar) {
        followProject(w);
        if (!(w = lookupFloat(fh))) return;
    }
    if (w->editor && (!proj || !IsWindow(proj))) {
        CU_LOGI("[%s] editor window %p: its project window is gone, closing", w->owner.c_str(), (void*)w->hwnd);
        destroyFloatInternal(w, false, true, CU_EMBED_CLOSED_PROJECT_CHANGED);
        return;
    }
    if (w->rectDirty && !w->inSizeMove && GetTickCount64() - w->rectDirtyAt >= kRectSaveDelayMs) saveRectNow(w);
    flushRectsIfPending();
}

bool onCanvasForwardKey(Canvas* c, UINT msg, WPARAM wp, LPARAM lp)
{
    if (!c || !c->isWindowCanvas()) return false;
    return postKeyToCubase(lookupFloat(c->window()), msg, wp, lp);
}

// ---- Canvas hooks -----------------------------------------------------------
void onCanvasAttached(Canvas* c)
{
    if (!c || !c->hwnd() || c->inInitialAttach()) return;
    std::vector<CuChildView> list;
    for (auto& [id, v] : g_views)
        if (v->mode == Mode::Canvas && v->canvas == c && !v->dockHostHwnd) list.push_back(v->handle);
    for (CuChildView vh : list) {
        ChildViewImpl* v = lookupView(vh);
        if (!v || v->mode != Mode::Canvas || v->canvas != c || v->dockHostHwnd) continue;
        int prevVis = v->lastVisible;
        ensureClasses();
        HWND nh = createDockHost(c->hwnd(), vh);
        if (nh) {
            swapDockHost(v, nh, false);
            if (prevVis != 1 && g_inFloatCloseDepth == 0) {
                if (auto* v2 = lookupView(vh); v2 && v2->lastVisible == 1) requestFocus(v2);
            }
        }
    }
}

void onCanvasVisibilityChanged(Canvas* c, bool visible)
{
    if (!c) return;
    std::vector<CuChildView> list;
    for (auto& [id, v] : g_views)
        if (v->mode == Mode::Canvas && v->canvas == c) list.push_back(v->handle);
    for (CuChildView vh : list) {
        ChildViewImpl* v = lookupView(vh);
        if (!v || v->mode != Mode::Canvas || v->canvas != c) continue;
        int prevVis = v->lastVisible;
        syncView(v);
        v = lookupView(vh);
        if (visible && prevVis != 1 && v && v->lastVisible == 1)
            requestFocus(v);
    }
}

void onCanvasDetaching(Canvas* c)
{
    if (!c) return;
    std::vector<CuChildView> list;
    for (auto& [id, v] : g_views)
        if (v->mode == Mode::Canvas && v->canvas == c) list.push_back(v->handle);
    for (CuChildView vh : list) {
        if (auto* v = lookupView(vh); v && v->mode == Mode::Canvas && v->canvas == c)
            parkView(v);
    }
}

void onCanvasResized(Canvas* c, float, float)
{
    if (!c) return;
    std::vector<CuChildView> list;
    for (auto& [id, v] : g_views)
        if (v->mode == Mode::Canvas && v->canvas == c) list.push_back(v->handle);
    for (CuChildView vh : list)
        if (auto* v = lookupView(vh)) syncView(v);
}

void onCanvasDpiChanged(Canvas* c, float, float)
{
    if (!c) return;
    std::vector<CuChildView> list;
    for (auto& [id, v] : g_views)
        if (v->mode == Mode::Canvas && v->canvas == c) list.push_back(v->handle);
    for (CuChildView vh : list)
        if (auto* v = lookupView(vh)) syncView(v);
}

void onCanvasFocus(Canvas* c)
{
    if (!c) return;
    std::vector<CuChildView> list;
    for (auto& [id, v] : g_views)
        if (v->mode == Mode::Canvas && v->canvas == c) list.push_back(v->handle);
    for (CuChildView vh : list) {
        if (auto* v = lookupView(vh); v && v->lastVisible == 1) requestFocus(v);
    }
}

} // namespace

void start()
{
    g_shuttingDown = false;
    ensureClasses();
    ensureCbtHook();
    Canvas::ChildViewHooks hooks{};
    hooks.onAttached = &onCanvasAttached;
    hooks.onVisibilityChanged = &onCanvasVisibilityChanged;
    hooks.onDetaching = &onCanvasDetaching;
    hooks.onResized = &onCanvasResized;
    hooks.onDpiChanged = &onCanvasDpiChanged;
    hooks.onFocus = &onCanvasFocus;
    hooks.forwardKey = &onCanvasForwardKey;
    Canvas::setChildViewHooks(hooks);
    g_keySend = GetFileAttributesW((dataDir() + kKeySendFile).c_str()) != INVALID_FILE_ATTRIBUTES;
    if (g_keySend) CU_LOGI("childview: window key commands go to Cubase with SendMessage (window-key-send.txt)");
    if (!g_themeHooked) {
        g_themeHooked = true;
        style::onRolesChanged([] {
            std::set<std::string> owners;
            for (auto& [id, w] : g_floats) owners.insert(w->owner);
            for (auto& [id, v] : g_views) owners.insert(v->owner);
            for (auto& o : owners) guardOwner(o);
            for (auto& [id, w] : g_floats) applyThemeToFloat(w->hwnd);
            for (auto& [id, v] : g_views)
                if (v->dockHostHwnd && IsWindow(v->dockHostHwnd)) InvalidateRect(v->dockHostHwnd, nullptr, TRUE);
        });
    }
}

void shutdown()
{
    g_shuttingDown = true;
    if (g_cbtHook) {
        UnhookWindowsHookEx(g_cbtHook);
        g_cbtHook = nullptr;
    }
    Canvas::setChildViewHooks({});
    std::vector<CuChildView> viewIds;
    viewIds.reserve(g_views.size());
    for (auto& [id, v] : g_views) viewIds.push_back(v->handle);
    for (CuChildView vh : viewIds) destroy(vh);

    std::vector<CuFloatWindow> floatIds;
    floatIds.reserve(g_floats.size());
    for (auto& [id, w] : g_floats) floatIds.push_back(w->handle);
    for (CuFloatWindow fh : floatIds)
        if (auto* w = lookupFloat(fh)) destroyFloatInternal(w, false);

    if (g_parkHwnd && IsWindow(g_parkHwnd)) {
        DestroyWindow(g_parkHwnd);
        g_parkHwnd = nullptr;
    }
    flushRectsBlocking();
}

void beginOwnerUnload(const std::string& owner)
{
    if (!owner.empty()) g_unloadingOwners.insert(owner);
}

void endOwnerUnload(const std::string& owner)
{
    g_unloadingOwners.erase(owner);
}

void quarantineOwner(const std::string& owner)
{
    guardOwner(owner);
}

void disarmOwnerImage(const std::string& owner, void* image)
{
    HMODULE img = static_cast<HMODULE>(image);
    if (owner.empty() || !img) return;
    int frames = 0;
    for (auto& [id, w] : g_floats)
        if (w->owner == owner) ++frames;
    std::vector<HWND> kept;
    int n = disarmImageWindows(owner, img, {}, kept);
    if (n || frames)
        CU_LOGI("[%s] unloading: %d window procedure(s) in its image replaced (class or default procedure) on %d frame(s) left"
                " waiting for a dialog (W2b) and the core's park windows, %zu window(s) with another procedure kept",
                owner.c_str(), n, frames, kept.size());
}

void cleanupOwner(const std::string& owner)
{
    std::vector<CuChildView> views;
    for (auto& [id, v] : g_views) if (v->owner == owner) views.push_back(v->handle);
    for (CuChildView vh : views) destroy(vh);

    std::vector<CuFloatWindow> floats;
    for (auto& [id, w] : g_floats) if (w->owner == owner) floats.push_back(w->handle);
    for (CuFloatWindow fh : floats)
        if (auto* w = lookupFloat(fh)) destroyFloatInternal(w, false, false, kCloseByUnload);
}

CuChildView create(const std::string& owner, CuCanvas canvas, const CuChildViewDesc* desc)
{
    if (!onUiThread()) { CU_LOGE("[%s] childViewCreate must run on the UI thread", owner.c_str()); return nullptr; }
    CuChildViewDesc parsed{};
    if (!copyChildViewDesc(desc, parsed, owner)) return nullptr;
    ensureClasses();
    HWND parkRoot = ensureParkWindow();
    if (!parkRoot) return nullptr;
    HWND parkSlot = createParkSlot(parkRoot);
    if (!parkSlot) {
        CU_LOGE("[%s] childViewCreate: failed to create private park HWND (%lu)", owner.c_str(), GetLastError());
        return nullptr;
    }

    auto* v = new ChildViewImpl();
    CuChildView vh = reinterpret_cast<CuChildView>(g_nextViewId++);
    v->handle = vh;
    v->owner = owner;
    v->desc = parsed;
    v->parkHwnd = parkSlot;
    g_views[reinterpret_cast<uintptr_t>(vh)] = v;

    Canvas* c = reinterpret_cast<Canvas*>(canvas);
    if (c && Canvas::isAlive(c) && !c->isDying()) {
        v->mode = Mode::Canvas;
        v->canvas = c;
        if (c->hwnd() && !c->inInitialAttach()) v->dockHostHwnd = createDockHost(c->hwnd(), vh);
    } else {
        v->mode = Mode::Parked;
    }
    syncView(v, true);
    return lookupView(vh) ? vh : nullptr;
}

void destroy(CuChildView handle)
{
    if (!onUiThread()) { CU_LOGE("childview: childViewDestroy must run on the UI thread"); return; }
    ChildViewImpl* v = lookupView(handle);
    if (!v || v->destroying) return;
    v->destroying = true;
    g_views.erase(reinterpret_cast<uintptr_t>(handle));

    HWND dh = v->dockHostHwnd;
    HWND ph = v->parkHwnd;
    guardOwner(v->owner, { dh, ph });
    v->dockHostHwnd = nullptr;
    v->parkHwnd = nullptr;
    v->canvas = nullptr;
    v->floatHandle = nullptr;
    if (dh && IsWindow(dh)) {
        SetWindowLongPtrW(dh, GWLP_USERDATA, 0);
        DestroyWindow(dh);
    }
    // Destroying the view's private park slot guarantees no parked native child HWND
    // survives destroy() or mod FreeLibrary.
    if (ph && IsWindow(ph)) DestroyWindow(ph);
    delete v;
}

void setBounds(CuChildView handle, CuRect dipRect)
{
    if (!onUiThread()) { CU_LOGE("childview: childViewSetBounds must run on the UI thread"); return; }
    if (!std::isfinite(dipRect.x) || !std::isfinite(dipRect.y) ||
        !std::isfinite(dipRect.w) || !std::isfinite(dipRect.h)) return;
    ChildViewImpl* v = lookupView(handle);
    if (!v) return;
    if (v->mode == Mode::Float) {
        if (dipRect.w > 0.f && dipRect.h > 0.f) {
            v->hasFloatBounds = true;
            v->floatDipRect = dipRect;
        } else {
            v->hasFloatBounds = false;
            v->floatDipRect = {};
        }
    } else {
        v->hasCanvasBounds = true;
        v->canvasDipRect = dipRect;
    }
    syncView(v);
}

void setVisible(CuChildView handle, int visible)
{
    if (!onUiThread()) { CU_LOGE("childview: childViewSetVisible must run on the UI thread"); return; }
    ChildViewImpl* v = lookupView(handle);
    if (!v) return;
    v->userVisible = (visible != 0);
    syncView(v);
}

void focus(CuChildView handle)
{
    if (!onUiThread()) { CU_LOGE("childview: childViewFocus must run on the UI thread"); return; }
    ChildViewImpl* v = lookupView(handle);
    if (!v || v->lastParked != 0 || v->lastVisible != 1) return;
    if (guardOwner(v->owner)) return;       // a faulted mod's view takes no focus
    uint32_t seq = v->focusSeq;
    if (v->dockHostHwnd && IsWindow(v->dockHostHwnd)) SetFocus(v->dockHostHwnd);
    if (auto* v2 = lookupView(handle); v2 && v2->focusSeq == seq) requestFocus(v2);
}

void attachCanvas(CuChildView handle, CuCanvas canvas)
{
    if (!onUiThread()) { CU_LOGE("childview: childViewAttachCanvas must run on the UI thread"); return; }
    ChildViewImpl* v = lookupView(handle);
    if (!v) return;
    Canvas* c = reinterpret_cast<Canvas*>(canvas);
    if (!c || !Canvas::isAlive(c) || c->isDying()) {
        parkView(v);
        return;
    }
    bool ready = c->hwnd() && !c->inInitialAttach();
    if (v->mode == Mode::Canvas && v->canvas == c && (v->dockHostHwnd || !ready)) {
        syncView(v);
        return;
    }
    v->mode = Mode::Canvas;
    v->canvas = c;
    v->floatHandle = nullptr;
    HWND nh = ready ? createDockHost(c->hwnd(), handle) : nullptr;
    swapDockHost(v, nh, nh == nullptr);
    if (g_inFloatCloseDepth == 0) {
        if (auto* v2 = lookupView(handle); v2 && v2->lastVisible == 1) requestFocus(v2);
    }
}

void attachFloat(CuChildView handle, CuFloatWindow win)
{
    if (!onUiThread()) { CU_LOGE("childview: childViewAttachFloat must run on the UI thread"); return; }
    ChildViewImpl* v = lookupView(handle);
    if (!v) return;
    FloatWinImpl* w = lookupFloatMod(win);
    if (w && w->owner != v->owner) {
        CU_LOGE("[%s] childViewAttachFloat: the floating window belongs to '%s' - refused", v->owner.c_str(), w->owner.c_str());
        return;
    }
    if (!w || !w->hwnd || !IsWindow(w->hwnd)) {
        parkView(v);
        return;
    }
    if (v->mode == Mode::Float && v->floatHandle == win && v->dockHostHwnd) {
        syncView(v);
        return;
    }
    v->mode = Mode::Float;
    v->canvas = nullptr;
    v->floatHandle = win;
    v->hasFloatBounds = false;
    v->floatDipRect = {};
    HWND nh = createDockHost(w->hwnd, handle);
    swapDockHost(v, nh, nh == nullptr);
    if (auto* v2 = lookupView(handle); v2 && v2->lastVisible == 1) requestFocus(v2);
}

CuFloatWindow floatCreate(const std::string& owner, CuCanvas ownerCanvas, const CuFloatWindowDesc* desc)
{
    if (!onUiThread()) { CU_LOGE("[%s] floatWindowCreate must run on the UI thread", owner.c_str()); return nullptr; }
    CuFloatWindowDesc parsed{};
    if (!copyFloatWindowDesc(desc, parsed, owner)) return nullptr;
    ensureClasses();

    auto* w = new FloatWinImpl();
    CuFloatWindow fh = reinterpret_cast<CuFloatWindow>(g_nextFloatId++);
    w->handle = fh;
    w->owner = owner;
    w->desc = parsed;
    auto posOr = [](float val, float def) { return (std::isfinite(val) && val > 0.f) ? val : def; };
    w->dipW = posOr(w->desc.w, 720.f);
    w->dipH = posOr(w->desc.h, 480.f);
    w->minW = posOr(w->desc.minW, 240.f);
    w->minH = posOr(w->desc.minH, 160.f);

    // The project window the float belongs to: the owner canvas's (a window canvas's project when the canvas is one), else
    // the project window the zones live in, else Cubase's active main window.
    bool editor = (w->desc.flags & CU_FLOATWIN_EDITOR) != 0;
    bool taskbar = !editor && (w->desc.flags & CU_FLOATWIN_TASKBAR);
    HWND ownerRoot = nullptr;
    Canvas* oc = reinterpret_cast<Canvas*>(ownerCanvas);
    if (taskbar)
        ownerRoot = toldProjectWindow();
    else if (oc && Canvas::isAlive(oc) && oc->hwnd())
        ownerRoot = projectOfRoot(GetAncestor(oc->hwnd(), GA_ROOT));
    if (!ownerRoot && editor) {
        bool opening = false;
        ownerRoot = activeProjectWindow(&opening);         // the project window only: never MixConsole or another editor
        if (!ownerRoot) {
            if (opening) CU_LOGI("[%s] floatWindowCreate: the project being opened has no window yet, none made", owner.c_str());
            else CU_LOGE("[%s] floatWindowCreate: no project window to attach the editor window to", owner.c_str());
            delete w;
            return nullptr;
        }
    }
    HWND proj = ownerRoot;
    if (!ownerRoot) ownerRoot = findCubaseMainHwnd();       // a taskbar window without a project: for its place and icon only
    w->ownerHwnd = taskbar ? proj : ownerRoot;
    w->editor = editor;
    w->taskbar = taskbar;
    w->rectKey = rectKeyOf(owner, w->desc.rectKey);

    UINT dpi = ownerRoot ? GetDpiForWindow(ownerRoot) : GetDpiForSystem();
    if (!dpi) dpi = 96;
    w->scale = dpi / 96.f;

    DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
    DWORD exStyle = editor || taskbar ? WS_EX_APPWINDOW : 0;
    RECT wr{ 0, 0,
             std::max(1, (int)std::lround(w->dipW * w->scale)),
             std::max(1, (int)std::lround(w->dipH * w->scale)) };
    AdjustWindowRectExForDpi(&wr, style, FALSE, exStyle, dpi);
    int winW = wr.right - wr.left;
    int winH = wr.bottom - wr.top;

    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    SavedRect saved;
    if (!w->rectKey.empty() && getRect(w->rectKey, saved)) {
        placeSaved(saved, style, exStyle, x, y, winW, winH, dpi);
        w->scale = dpi / 96.f;
        w->wantMax = saved.maximized;
    } else {
        RECT work{};
        HMONITOR mon = ownerRoot ? MonitorFromWindow(ownerRoot, MONITOR_DEFAULTTONEAREST)
                                 : MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{ sizeof mi };
        if (mon && GetMonitorInfoW(mon, &mi)) work = mi.rcWork;
        if (ownerRoot && IsWindow(ownerRoot) && !IsIconic(ownerRoot)) {
            RECT orc{};
            if (GetWindowRect(ownerRoot, &orc)) {
                x = (orc.left + orc.right - winW) / 2;
                y = (orc.top + orc.bottom - winH) / 2;
            }
        } else if (work.right > work.left) {
            x = (work.left + work.right - winW) / 2;
            y = (work.top + work.bottom - winH) / 2;
        }
        if (work.right > work.left && x != CW_USEDEFAULT) {
            if (x + winW > work.right) x = work.right - winW;
            if (y + winH > work.bottom) y = work.bottom - winH;
            if (x < work.left) x = work.left;
            if (y < work.top) y = work.top;
        }
    }

    LARGE_INTEGER fq{}, tf0{}, tf1{}, tf2{}, tf3{}, tf4{};
    QueryPerformanceFrequency(&fq);
    QueryPerformanceCounter(&tf0);
    auto msBetween = [&](LARGE_INTEGER a, LARGE_INTEGER b) { return (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)fq.QuadPart; };
    std::wstring title = (w->desc.title && *w->desc.title) ? widen(w->desc.title) : L"Cubays";
    w->creating = true;
    g_floats[reinterpret_cast<uintptr_t>(fh)] = w;
    // An editor window has no owner (Cubase's own editor windows have none: taskbar button, may sit behind the project window).
    HWND winOwner = editor ? nullptr : taskbar ? (canOwn(proj) ? proj : nullptr) : ownerRoot;
    if (taskbar) ensureCbtHook();
    HWND hwnd = CreateWindowExW(exStyle, kFloatClass, title.c_str(), style,
                                x, y, winW, winH, winOwner, nullptr, selfModule(), fh);
    QueryPerformanceCounter(&tf1);
    if (auto* alive = lookupFloat(fh)) alive->creating = false;
    if (!hwnd) {
        CU_LOGE("[%s] floatWindowCreate failed (%lu)", owner.c_str(), GetLastError());
        if (auto* alive = lookupFloat(fh)) {
            g_floats.erase(reinterpret_cast<uintptr_t>(fh));
            delete alive;
        }
        return nullptr;
    }
    w = lookupFloat(fh);
    if (!w) return nullptr;
    w->hwnd = hwnd;

    UINT actualDpi = GetDpiForWindow(w->hwnd);
    if (actualDpi && actualDpi != dpi && !w->rectKey.empty() && saved.dipW > 0.f) {
        // Created on a monitor of another DPI than the one the size was worked out for: size it again at the real one.
        RECT ar{ 0, 0, std::max(1, (int)std::lround(saved.dipW * actualDpi / 96.f)), std::max(1, (int)std::lround(saved.dipH * actualDpi / 96.f)) };
        AdjustWindowRectExForDpi(&ar, style, FALSE, exStyle, actualDpi);
        SetWindowPos(w->hwnd, nullptr, 0, 0, ar.right - ar.left, ar.bottom - ar.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        w = lookupFloat(fh);
        if (!w || !w->hwnd) return nullptr;
    }
    if (actualDpi) w->scale = actualDpi / 96.f;
    RECT crc{}; GetClientRect(w->hwnd, &crc);
    w->dipW = crc.right / w->scale;
    w->dipH = crc.bottom / w->scale;
    applyThemeToFloat(w->hwnd);
    applyCubaseIcon(w->hwnd, ownerRoot);
    QueryPerformanceCounter(&tf2);

    if (w->desc.canvas) {                      // the window's client area: one canvas of the mod's class
        auto b = std::make_shared<CanvasBinding>();
        b->owner = owner;
        b->title = w->desc.title ? w->desc.title : "";
        b->cls = *w->desc.canvas;
        auto* c = new Canvas(b, fh);           // `created` runs here; our reference
        w = lookupFloat(fh);
        if (!w) { c->removed(); c->clearWindow(); c->release(); return nullptr; }
        w->canvas = c;
        if (!c->attachWindow(w->hwnd)) {
            CU_LOGE("[%s] floatWindowCreate: the window canvas could not be created", owner.c_str());
            destroyFloatInternal(w, false, false);
            return nullptr;
        }
        w = lookupFloat(fh);
        if (!w) return nullptr;
    }
    QueryPerformanceCounter(&tf3);
    if (editor || taskbar) SetTimer(w->hwnd, kEditorTimer, editor ? kEditorTimerMs : kTaskbarTimerMs, nullptr);
    wchar_t ptitle[120]{};
    if (ownerRoot && IsWindow(ownerRoot)) GetWindowTextW(ownerRoot, ptitle, 120);
    QueryPerformanceCounter(&tf4);
    CU_LOGI("[%s] floatWindowCreate: %s window %p at (%d,%d) %dx%d px, %.2f scale%s%s, project window %p '%s' (perf: total=%.1fms win=%.1fms themeIcon=%.1fms canvas=%.1fms)",
            owner.c_str(), editor ? "editor" : taskbar ? "taskbar" : "owned", (void*)w->hwnd, x, y, winW, winH, w->scale, w->canvas ? ", with a canvas" : "",
            w->rectKey.empty() ? "" : (saved.dipW > 0.f ? ", rect restored" : ", rect remembered"), (void*)ownerRoot, narrow(ptitle).c_str(),
            msBetween(tf0, tf4), msBetween(tf0, tf1), msBetween(tf1, tf2), msBetween(tf2, tf3));
    return fh;
}

void floatDestroy(CuFloatWindow handle)
{
    if (!onUiThread()) { CU_LOGE("childview: floatWindowDestroy must run on the UI thread"); return; }
    FloatWinImpl* w = lookupFloatMod(handle);
    if (!w) return;
    destroyFloatInternal(w, false, false, kCloseByMod);
}

void floatShow(CuFloatWindow handle, int show)
{
    if (!onUiThread()) { CU_LOGE("childview: floatWindowShow must run on the UI thread"); return; }
    FloatWinImpl* w = lookupFloatMod(handle);
    if (!w || !w->hwnd || !IsWindow(w->hwnd)) return;
    if (guardOwner(w->owner)) return;       // nothing shown or hidden for a faulted mod (its cleanup destroys it)
    std::vector<std::pair<CuChildView, uint32_t>> attached;
    for (CuChildView vh : attachedViewsOf(handle))
        if (auto* v = lookupView(vh)) attached.push_back({ vh, v->focusSeq });
    LARGE_INTEGER fq{}, ts0{}, ts1{}, ts2{};
    QueryPerformanceFrequency(&fq);
    QueryPerformanceCounter(&ts0);
    auto msBetween = [&](LARGE_INTEGER a, LARGE_INTEGER b) { return (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)fq.QuadPart; };
    std::string ownerMod = w->owner;
    if (show && w->editor) {
        // Taken to the front only while Cubase has the foreground (the user's click opened it): a window a mod opens
        // by itself never pulls the user out of another application.
        DWORD fgPid = 0;
        if (HWND fg = GetForegroundWindow()) GetWindowThreadProcessId(fg, &fgPid);
        bool front = fgPid == GetCurrentProcessId();
        bool iconic = IsIconic(w->hwnd) != FALSE;
        if (w->wantMax && !iconic) {
            w->wantMax = false;
            if (front) ShowWindow(w->hwnd, SW_SHOWMAXIMIZED);
            else {
                // SW_SHOWMAXIMIZED and SW_MAXIMIZE (both 3) activate the window (Cubase's active window would change), whatever
                // is done to the flags of the position change. A placement that is minimised and restores to maximised, then
                // shown with SW_SHOWNOACTIVATE, ends up maximised and activates nothing (checked live: active window and foreground
                // unchanged).
                WINDOWPLACEMENT wp{ sizeof wp };
                if (GetWindowPlacement(w->hwnd, &wp)) {
                    wp.flags |= WPF_RESTORETOMAXIMIZED;
                    wp.showCmd = SW_SHOWMINNOACTIVE;
                    SetWindowPlacement(w->hwnd, &wp);
                    if ((w = lookupFloat(handle)) && w->hwnd && IsWindow(w->hwnd)) ShowWindow(w->hwnd, SW_SHOWNOACTIVATE);
                } else {
                    ShowWindow(w->hwnd, SW_SHOWNOACTIVATE);
                }
            }
        }
        else ShowWindow(w->hwnd, iconic ? (front ? SW_RESTORE : SW_SHOWMINNOACTIVE) : (front ? SW_SHOW : SW_SHOWNOACTIVATE));
        QueryPerformanceCounter(&ts1);
        w = lookupFloat(handle);
        if (front && w && w->hwnd && IsWindow(w->hwnd)) {
            SetForegroundWindow(w->hwnd);
            w = lookupFloat(handle);
            if (w && w->hwnd && IsWindow(w->hwnd)) SetActiveWindow(w->hwnd);
        }
        // Paint the window canvas right away so its content appears with the frame instead of waiting for deferred work.
        if (w = lookupFloat(handle); w && w->canvas && Canvas::isAlive(w->canvas) && w->canvas->hwnd() && IsWindow(w->canvas->hwnd()))
            UpdateWindow(w->canvas->hwnd());
        QueryPerformanceCounter(&ts2);
        CU_LOGI("[%s] perf floatWindowShow(1): total=%.1fms show=%.1fms fg+paint=%.1fms",
                ownerMod.c_str(), msBetween(ts0, ts2), msBetween(ts0, ts1), msBetween(ts1, ts2));
    } else if (show) {
        ShowWindow(w->hwnd, IsIconic(w->hwnd) ? SW_RESTORE : SW_SHOW);
        w = lookupFloat(handle);
        if (w && w->hwnd && IsWindow(w->hwnd)) {
            SetForegroundWindow(w->hwnd);
            w = lookupFloat(handle);
            if (w && w->hwnd && IsWindow(w->hwnd)) SetActiveWindow(w->hwnd);
        }
    } else {
        ShowWindow(w->hwnd, SW_HIDE);
    }
    for (auto& [vh, seq] : attached)
        if (auto* v = lookupView(vh)) syncView(v);
    if (show && lookupFloat(handle)) {
        for (auto& [vh, seq] : attached)
            if (auto* v = lookupView(vh); v && v->lastVisible == 1 && v->focusSeq == seq) requestFocus(v);
    }
}

void floatSetTitle(CuFloatWindow handle, const char* utf8Title)
{
    if (!onUiThread()) { CU_LOGE("childview: floatWindowSetTitle must run on the UI thread"); return; }
    FloatWinImpl* w = lookupFloatMod(handle);
    if (!w || !w->hwnd || !IsWindow(w->hwnd) || guardOwner(w->owner)) return;
    std::wstring t = (utf8Title && *utf8Title) ? widen(utf8Title) : L"";
    SetWindowTextW(w->hwnd, t.c_str());
}

int floatSetAlwaysOnTop(CuFloatWindow handle, int on)
{
    if (!onUiThread()) { CU_LOGE("childview: floatWindowSetAlwaysOnTop must run on the UI thread"); return -1; }
    FloatWinImpl* w = lookupFloatMod(handle);
    if (!w || !w->hwnd || !IsWindow(w->hwnd) || guardOwner(w->owner)) return -1;
    HWND h = w->hwnd;
    std::string ownerMod = w->owner;
    bool want = (on != 0);
    if (!w->editor && !want) {
        CU_LOGW("[%s] floatWindowSetAlwaysOnTop(0): refused on owned (non-editor) window %p", ownerMod.c_str(), (void*)h);
        return -1;
    }
    if (w->taskbar) return 0;               // it is above the project window already, and keeps its button
    HWND owner = nullptr;
    if (want) {
        owner = w->ownerHwnd;
        if (!owner || !IsWindow(owner) || owner == h) {
            CU_LOGW("[%s] floatWindowSetAlwaysOnTop(1): owner window %p is gone for %p", ownerMod.c_str(), (void*)owner, (void*)h);
            return -1;
        }
        ensureCbtHook();
    }
    LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    LONG_PTR newEx = want ? (ex & ~(LONG_PTR)(WS_EX_APPWINDOW | WS_EX_TOPMOST))
                          : ((ex | (LONG_PTR)WS_EX_APPWINDOW) & ~(LONG_PTR)WS_EX_TOPMOST);
    if (newEx != ex) SetWindowLongPtrW(h, GWL_EXSTYLE, newEx);
    setOwner(h, owner, SWP_FRAMECHANGED);
    w = lookupFloat(handle);
    if (!w || !w->hwnd || !IsWindow(w->hwnd)) return 0;
    if (IsWindowVisible(w->hwnd)) syncTaskbarTab(w->hwnd, !want);
    CU_LOGI("[%s] window %p always-on-top: %s (owner=%p)", ownerMod.c_str(), (void*)h,
            want ? "on" : "off", (void*)(want ? owner : nullptr));
    return 0;
}

CuCanvas floatCanvas(CuFloatWindow handle)
{
    if (!onUiThread()) return nullptr;
    FloatWinImpl* w = lookupFloatMod(handle);
    return (w && w->canvas && Canvas::isAlive(w->canvas)) ? reinterpret_cast<CuCanvas>(w->canvas) : nullptr;
}

CuFloatWindow canvasWindow(CuCanvas canvas)
{
    if (!onUiThread()) return nullptr;
    Canvas* c = reinterpret_cast<Canvas*>(canvas);
    if (!c || !Canvas::isAlive(c) || !c->isWindowCanvas()) return nullptr;
    FloatWinImpl* w = lookupFloatMod(c->window());     // known from `created` on, before floatWindowCreate returned
    return w ? w->handle : nullptr;
}

int canvasInActiveProject(CuCanvas canvas)
{
    if (!onUiThread()) return -1;
    Canvas* c = reinterpret_cast<Canvas*>(canvas);
    if (!c || !Canvas::isAlive(c) || !c->hwnd() || c->isPopup()) return -1;
    HWND proj = projectOfRoot(GetAncestor(c->hwnd(), GA_ROOT));
    HWND act = activeProjectWindow();
    if (!proj || !act) return -1;
    return proj == act ? 1 : 0;
}

// The active project changed (switched or closed): an editor window belongs to the project it was opened in.
void setEmbedCloser(EmbedCloseFn fn) { g_embedCloser = fn; }
void setParkedReaper(ParkedReapFn fn) { g_parkedReaper = fn; }

void onProjectChanged()
{
    CU_LOGI("childview: active project changed: project window %p", (void*)activeProjectWindow());
    std::vector<CuFloatWindow> editors;
    for (auto& [id, w] : g_floats) if (w->editor && !w->destroying) editors.push_back(w->handle);
    for (CuFloatWindow fh : editors)
        if (auto* w = lookupFloat(fh)) {
            CU_LOGI("[%s] editor window %p: the active project changed, closing it", w->owner.c_str(), (void*)w->hwnd);
            destroyFloatInternal(w, false, true, CU_EMBED_CLOSED_PROJECT_CHANGED);
        }
}

// True while this window (or the one the HWND is in) waits for a dialog it owns before a core close (W2f): its embeds stay
// until then.
bool windowCloseDeferred(void* hwnd)
{
    HWND root = hwnd ? GetAncestor(static_cast<HWND>(hwnd), GA_ROOT) : nullptr;
    if (!root) return false;
    for (auto& [id, w] : g_floats) if (w->hwnd == root && w->closePending && !w->bareClose && !w->destroying) return true;
    return false;
}

// Cubase is shutting down: the editor and taskbar windows go while the mods and the model are still there.
void closeEditorWindows()
{
    std::vector<CuFloatWindow> editors;
    for (auto& [id, w] : g_floats) if ((w->editor || w->taskbar) && !w->destroying) editors.push_back(w->handle);
    for (CuFloatWindow fh : editors)
        if (auto* w = lookupFloat(fh)) {
            CU_LOGI("[%s] window %p closed: Cubase is shutting down", w->owner.c_str(), (void*)w->hwnd);
            destroyFloatInternal(w, false, true, CU_EMBED_CLOSED_SHUTDOWN);
        }
}

void* floatHwnd(CuFloatWindow handle)
{
    if (!onUiThread()) { CU_LOGE("childview: floatWindowHwnd must run on the UI thread"); return nullptr; }
    FloatWinImpl* w = lookupFloatMod(handle);
    if (!w || !w->hwnd || !IsWindow(w->hwnd)) return nullptr;
    return w->hwnd;
}

} // namespace cucu::childview
