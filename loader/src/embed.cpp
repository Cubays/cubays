#include <windows.h>
#include <dwmapi.h>
#include <intrin.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "pluginterfaces/base/funknown.h"
#include "pluginterfaces/base/iupdatehandler.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/gui/iplugviewcontentscalesupport.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "canvas.h"
#include "com.h"
#include "cubase.h"
#include "childview.h"
#include "embed.h"
#include "hooks.h"
#include "log.h"
#include "model.h"
#include "runtime.h"
#include "style.h"
#include "symbols.h"
#include "topbar.h"

#pragma comment(lib, "dwmapi.lib")

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace cucu::embed {

namespace {

constexpr wchar_t kClipClass[] = L"CubaysEmbedClip";
constexpr wchar_t kHostClass[] = L"CubaysEmbedHost";
constexpr wchar_t kCoverClass[] = L"CubaysEmbedCover";
constexpr wchar_t kParkClass[] = L"CubaysEmbedPark";
constexpr int32_t kMaxViewDim = 8192;
// Delay BRIGADE (JUCE) measured 17 ms after attached() returned (a posted callback); the park ends on the tick
// (WM_TIMER, after the posted messages), at least this long after attached() returned:
constexpr ULONGLONG kParkMaxMs = 150;      // a plug-in that does not ask for a size is shown at its place after this
constexpr ULONGLONG kParkSettleMs = 30;    // ... and one that asked after attached(), this long after its last request
constexpr ULONGLONG kTopSeenMs = 3000;     // how far back a measurement is matched against the window's old tops
// Reopen to re-measure (see requestRemeasure):
constexpr int       kReopenFailMax = 3;      // reopens that did not help, per embed: no more after that
constexpr ULONGLONG kReopenGapMs = 500;      // a new reopen waits this long after the last one was shown
constexpr int       kReopenBurstMax = 6;     // ... and at most this many run
constexpr ULONGLONG kReopenBurstMs = 15000;  // ... in this long
constexpr ULONGLONG kStickMs = 2000;         // cut again this soon after a reopen, with no other request between: it did not help
constexpr int       kReopenNoInputMax = 3;   // reopens in a row without user input on the card or the plug-in: no more until there is some
constexpr ULONGLONG kCoverHoldMaxMs = 500;   // a cut request held under the cover waits this long at most for its reopen
constexpr ULONGLONG kCoverMaxMs = 3000;      // safety net: no cover stays up longer
constexpr ULONGLONG kSettleMaxMs = 250;      // the cover waits this long at most for the zone's windows to stop moving
constexpr ULONGLONG kWaitWarnMs = 10000;     // a held (E2) or parked (E3) view that waits this long is logged once (WARN)

// Single core switch for VST2 embedding (VSTPlugManager.dll). Disabled by default per the
// approved design: VST2 plug-ins (e.g. FabFilter Pro-Q 3.dll) can walk GetParent() to GA_ROOT
// on DPI auto-resize and resize Cubase's main window. Flip on when implementing VST2 isolation.
constexpr bool kAllowVst2Embed = false;

struct Embed;
class HostPlugFrame;
class LifeDependent;

// The address ranges of a plug-in's modules (the module of its IPlugView vtable and of its IEditController vtable): a
// return address inside one of them on the UI thread's stack is busy(P) (see pluginBusy). Cubase's exe and CubaysCore never
// count (always on the stack: an E3 would never be reaped).
struct PlugMods {
    uintptr_t lo[2]{}, hi[2]{};
    char name[2][64]{};
    int n = 0;
};

struct Embed {
    CuEmbed handle = nullptr;
    std::string owner;
    Canvas* canvas = nullptr;
    void* lowerZone = nullptr;         // TabZoneView* if canvas lives inside Lower Zone
    void* slot = nullptr;              // APluginSlot*
    void* effect = nullptr;            // VstCtrlInternalEffect*
    CuInsert insert = nullptr;         // opaque CuInsert handle from model
    IEditController* ec = nullptr;
    IPlugView* view = nullptr;
    IPlugViewContentScaleSupport* scaleSupport = nullptr;
    HostPlugFrame* frame = nullptr;
    LifeDependent* slotDep = nullptr;
    LifeDependent* effDep = nullptr;

    HWND clipHwnd = nullptr;           // visible viewport child of Canvas::hwnd_
    HWND hostHwnd = nullptr;           // plug-in host child of clipHwnd (true unstretched size)

    int32_t plugW = 0;                 // physical pixels
    int32_t plugH = 0;
    CuRect  viewport{};                // canvas DIPs
    float   scrollX = 0.f;             // canvas DIPs
    float   scrollY = 0.f;
    bool    explicitVisible = false;
    bool    currentlyShown = false;
    int     lastClipX = 0, lastClipY = 0, lastClipW = 0, lastClipH = 0;
    int     lastHostX = 0, lastHostY = 0, lastHostW = 0, lastHostH = 0;
    bool    hasAppliedLayout = false;
    bool    batchPending = false;      // queued setBounds waiting for Canvas::LayoutBatchScope flush

    bool    canResize = false;
    bool    cubaseWindowWasOpen = false;
    bool    inOpening = false;
    bool    inHostResize = false;
    bool    suppressResizeEvent = false;
    bool    inResizeView = false;
    bool    inResizeNotify = false;    // inside resizeView's CU_EMBED_RESIZED + LayoutBatchScope notify
    bool    resizeNotifyAgain = false; // plug-in called resizeView again while inResizeNotify was set
    bool    resizeNotifyPosted = false;// a deferred CU_EMBED_RESIZED is already queued for this handle
    bool    reaskPending = false;      // the plug-in sized itself against the monitor's bottom edge: ask again once the zone made room
    ULONGLONG reaskAtMs = 0;
    int     reaskTries = 0;
    bool    inReask = false;
    bool    closing = false;
    // E2 (held): its canvas went hidden while busy(P): kept as it is (no event) until the plug-in's code is off the stack.
    bool    hiddenHold = false;
    ULONGLONG holdSinceMs = 0;
    bool    holdWarned = false;
    // E3 (deferred): closed for the mod, its clip parked in g_park; it is in g_deferred and its dependents route the
    // instance's end there (LifeDependent::update).
    bool    deferred = false;
    // An embedOpen of P was refused while this view held it (E1 / E2 busy, or E3): CU_EVENT_INSERTS_CHANGED once the view
    // is gone (destroyEmbedView; contract section 9 (5)).
    bool    announceOnGone = false;
    PlugMods mods;                     // busy(P): set at open (and at a reopen)
    // Right after attached() the clip is parked hidden at the top-left of its monitor's work area, so a plug-in that
    // sizes itself to the room under its window measures the whole screen (see parkClip); shown at its place later.
    bool    parked = false;
    ULONGLONG parkedAtMs = 0;
    bool    parkOnCard = false;        // parked on the monitor of the viewport (else the canvas's)
    ULONGLONG attachedAtMs = 0;        // when attached() returned (0 while it runs): the park ends counted from there
    ULONGLONG unparkAtMs = 0;
    int     parkResizes = 0;
    bool    viewAttached = false;      // attached() has been called on `view` (a reopen has a host window before that)
    // The host window's recent screen tops (newest first): a plug-in that measured the room under it and asks later
    // is matched against where its window was then, not only where it is now (edge-clamp detection).
    LONG    topSeen[6]{};
    ULONGLONG topSeenMs[6]{};
    int     topSeenN = 0;
    // Reopen to re-measure (remeasureReopen). Bounded per embed by the reopens that did not help (the plug-in still cut
    // itself after), spaced and capped per burst by deferring, never by dropping a clamp (see requestRemeasure).
    int     remeasureFails = 0;
    bool    remeasureGaveUp = false;   // logged once
    ULONGLONG reopenRunsMs[kReopenBurstMax]{};   // when the last reopens ran, newest first (burst cap)
    ULONGLONG remeasureDueMs = 0;      // a reopen is wanted at or after this time (0: none)
    int32_t remeasureFromH = 0;        // the cut height the reopen answers ("helped" = taller after)
    bool    reopenPark = false;        // the park is a reopen's: its end tells the mod and takes the cover away
    ULONGLONG clampAtMs = 0;           // the plug-in's cut request the pending / running reopen answers
    ULONGLONG revealedAtMs = 0;        // the last reopen's view shown at its place
    bool    otherSinceReveal = false;  // a request of the plug-in's own that was not cut came after it
    bool    revealCounted = false;     // the last reopen is already counted as one that did not help (once per reopen)
    // Reopens can also cycle without anyone asking (a plug-in that cuts itself again on its own, between other requests):
    // only kReopenNoInputMax of them in a row without mouse / keyboard input on the card or the plug-in (noteUserInput).
    bool    inputSinceReopen = true;
    int     reopensNoInput = 0;
    bool    noInputLogged = false;
    // From a cut request to its reopen's end the mod is not told sizes (the card keeps what it shows); it is told the
    // final size once, when the new view is shown. heldW / heldH = what the mod was last told.
    bool    holdResized = false;
    int32_t heldW = 0, heldH = 0;
    // The plug-in's last picture, shown over its place while it is closed and opened again (see coverUp).
    HWND    coverHwnd = nullptr;
    ULONGLONG coverAtMs = 0;
    bool    coverSettle = false;       // the new view is shown: the cover goes once its place has settled (settleCover)
    RECT    settleRect{};              // the clip's screen rect at the last look
    ULONGLONG waitLogMs = 0;           // "waits" log throttle

    CuEmbedEventFn onEvent = nullptr;
    void* user = nullptr;
};

struct HeightReq {
    int token = 0;
    std::string owner;
    Canvas* canvas = nullptr;
    void* lowerZone = nullptr;
    float minCanvasH = 0.f;            // legacy requests (zoneHeightRequest): max(base, min)
    double lastChromeDip = 0.0;
    bool dragSuppressed = false;       // legacy only: a manual drag ends the request's effect
    // Flex requests (zoneHeightRequestFlex): the zone never goes below `floorH`; `pushed` is our own,
    // revocable lift to `pushH` (canvas DIP) because `needH` did not fit. The user's height is baseLowerH.
    bool  flex = false;
    float needH = 0.f;
    float floorH = 0.f;
    bool  pushed = false;
    float pushH = 0.f;
};

struct ZoneState {
    cb::LowerZoneLayout lz{};
    double baseLowerH = 0.0;           // the user's height; changed only by the user's divider drag
    double lastAppliedLowerH = 0.0;
    bool   restoredForSave = false;
    bool   manualDragged = false;
    bool   inManualDrag = false;
    bool   dragging = false;           // a divider drag is under way (left button down): no changes of ours
    bool   recomputePending = false;   // Cubase changed the height while the button was down: settled after the release
    ULONGLONG lastCubaseLogMs = 0;
    bool   releasePending = false;     // a request was released: the zone is settled on the next tick, so a
                                       // release followed by new requests (track switch) does not bounce it
    ULONGLONG lastDragLogMs = 0;
    std::vector<int> tokens;
};

std::map<CuEmbed, Embed*> g_embeds;
uintptr_t g_nextEmbedId = 1;

// E3 (embed-modal-contract.md): an embed closed for its mod (handle dead, no events, no pointer into the mod) while
// busy(P), its view kept attached, its clip moved into the park window (g_park: no canvas, window, mod unload or fault can
// destroy it), both dependents kept. Torn down when P's code is off the stack (reapDeferred, from the tick), at once on
// the instance's end (LifeDependent::update) or a replaced device, at an embedOpen of P that is not busy, and at shutdown.
struct Deferred {
    Embed* e = nullptr;
    HWND root = nullptr;               // the top-level window its canvas was in (the fallback test; null: unknown)
    bool reopenCubaseWindow = false;   // embedClose(.., 1): Cubase's own window opens when the view is gone
    CuInsert insert = nullptr;
    void* slot = nullptr;
    void* effect = nullptr;
    ULONGLONG sinceMs = 0;
    bool warned = false;               // the 10 s WARN is out
    bool waitLogged = false;           // the first "waits" line is out
};
std::vector<Deferred> g_deferred;
bool g_reaping = false;
// The park window: hidden, top-level, never shown; the parent of every E3 clip. Created on the UI thread at the first
// park, destroyed in cleanupAll after the last reap.
HWND g_park = nullptr;
bool g_busyPerRoot = false;            // emergency switch embed-busy-per-root.txt (read once at start): the fallback decides busy(P)

std::map<void*, ZoneState> g_zones;    // keyed by TabZoneView*
std::map<void*, double> g_goodStrip;   // per zone: last plausible tab bar height (ZoneState only lives while there are requests)
std::map<int, HeightReq> g_reqs;       // keyed by positive token
int g_nextReqToken = 1;

// > 0 while we are inside a callback a plug-in or Cubase made into us (IPlugFrame::resizeView, the slot's
// IDependent::update): no synchronous repaint (RDW_UPDATENOW) from there, only an invalidation.
int g_cbDepth = 0;
struct CbScope {
    CbScope() { ++g_cbDepth; }
    ~CbScope() { --g_cbDepth; }
    CbScope(const CbScope&) = delete;
    CbScope& operator=(const CbScope&) = delete;
};

std::once_flag g_classOnce;
bool g_started = false;
bool g_embedReady = false;
bool g_zoneHeightReady = false;
bool g_inHeightSave = false;
bool g_reopenOff = false;              // emergency switch for the reopen to re-measure (see remeasureReopen)

struct RefGuard {
    FUnknown* u;
    explicit RefGuard(FUnknown* p) : u(p) { if (u) u->addRef(); }
    ~RefGuard() { if (u) u->release(); }
    RefGuard(const RefGuard&) = delete;
    RefGuard& operator=(const RefGuard&) = delete;
};

bool isFiniteRect(CuRect r)
{
    return std::isfinite(r.x) && std::isfinite(r.y) && std::isfinite(r.w) && std::isfinite(r.h);
}

Embed* findLive(CuEmbed h)
{
    auto it = g_embeds.find(h);
    return (it != g_embeds.end() && it->second && !it->second->closing) ? it->second : nullptr;
}

bool isDescendantCanvas(Canvas* child, Canvas* anc)
{
    if (!child || !anc || child == anc) return false;
    HWND ch = child->hwnd(), ah = anc->hwnd();
    return ch && ah && IsChild(ah, ch) != FALSE;
}

// ---------------------------------------------------------------------------
// SEH wrappers for third-party plug-in COM calls and mod callbacks
// ---------------------------------------------------------------------------
IPlugView* sehCreateView(IEditController* ec)
{
    __try { return ec->createView(ViewType::kEditor); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

tresult sehIsPlatformSupported(IPlugView* v)
{
    __try { return v->isPlatformTypeSupported(kPlatformTypeHWND); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return kInternalError; }
}

tresult sehSetFrame(IPlugView* v, IPlugFrame* f)
{
    __try { return v->setFrame(f); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return kInternalError; }
}

tresult sehQueryScale(IPlugView* v, IPlugViewContentScaleSupport** out)
{
    __try { return v->queryInterface(IPlugViewContentScaleSupport_iid, (void**)out); }
    __except (EXCEPTION_EXECUTE_HANDLER) { *out = nullptr; return kInternalError; }
}

tresult sehSetScale(IPlugViewContentScaleSupport* s, float scale)
{
    __try { return s->setContentScaleFactor(scale); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return kInternalError; }
}

tresult sehGetSize(IPlugView* v, ViewRect* rc)
{
    __try { return v->getSize(rc); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return kInternalError; }
}

tresult sehAttached(IPlugView* v, HWND host)
{
    __try { return v->attached((void*)host, kPlatformTypeHWND); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return kInternalError; }
}

tresult sehRemoved(IPlugView* v)
{
    __try { return v->removed(); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return kInternalError; }
}

tresult sehCanResize(IPlugView* v)
{
    __try { return v->canResize(); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return kResultFalse; }
}

tresult sehCheckSize(IPlugView* v, ViewRect* rc)
{
    __try { return v->checkSizeConstraint(rc); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return kInternalError; }
}

tresult sehOnSize(IPlugView* v, ViewRect* rc)
{
    __try { return v->onSize(rc); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return kInternalError; }
}

void sehOnFocus(IPlugView* v, TBool state)
{
    __try { v->onFocus(state); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}

uint32 sehAddRef(FUnknown* u)
{
    __try { return u->addRef(); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

uint32 sehRelease(FUnknown* u)
{
    __try { return u->release(); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

void callModEvent(const std::string& owner, CuEmbedEventFn fn, void* user, CuEmbed handle, CuEmbedEvent ev, const CuEmbedInfo* info)
{
    callMod(owner, "embed event", [&] { fn(user, handle, ev, info); });
}

// ---------------------------------------------------------------------------
// Helpers (shared Canvas helpers live on Canvas::isAlive / safeScale / topHost)
// ---------------------------------------------------------------------------
bool canvasAlive(Canvas* c) { return Canvas::isAlive(c); }
float safeScale(Canvas* c)  { return Canvas::safeScale(c); }

double probeNowMs()
{
    LARGE_INTEGER c{}, fq{};
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&fq);
    return c.QuadPart * 1000.0 / (double)fq.QuadPart;
}

CuEmbedInfo makeInfo(const Embed& e, bool hostInitiated = false)
{
    float s = safeScale(e.canvas);
    CuEmbedInfo info{};
    info.insert = e.insert;
    info.canvas = (CuCanvas)e.canvas;
    // Held for a reopen: the mod still has the size it was told (the cut is not shown, see holdResized).
    info.width = (e.holdResized ? e.heldW : e.plugW) / s;
    info.height = (e.holdResized ? e.heldH : e.plugH) / s;
    info.canResize = e.canResize ? 1 : 0;
    info.cubaseWindowWasOpen = e.cubaseWindowWasOpen ? 1 : 0;
    info.visible = e.currentlyShown ? 1 : 0;
    info.hostInitiated = hostInitiated ? 1 : 0;
    return info;
}

COLORREF panelBrushColor()
{
    CuColor c = style::color(CU_COL_PANEL);
    return RGB((c >> 16) & 0xFFu, (c >> 8) & 0xFFu, c & 0xFFu);
}

void paintPanelBg(HWND h)
{
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(h, &ps);
    if (dc) {
        HBRUSH br = CreateSolidBrush(panelBrushColor());
        if (br) {
            FillRect(dc, &ps.rcPaint, br);
            DeleteObject(br);
        }
        EndPaint(h, &ps);
    }
}

// A plug-in that resizes itself (its own corner, Advanced) moves the host window under the clip at once; the part of the clip the host
// leaves still shows the old picture until the clip's own WM_PAINT, which waits behind the plug-in's repaints (trails while dragging).
// The clip alone is painted now (panel colour, no children: no plug-in code runs, so it is safe inside the plug-in's call).
void paintClipNow(const Embed* e)
{
    if (e && e->clipHwnd && IsWindow(e->clipHwnd))
        RedrawWindow(e->clipHwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_NOCHILDREN | RDW_UPDATENOW);
}

// WM_SETCURSOR a plug-in window passes up (DefWindowProc asks the parent first): the plug-in's own cursor stays. Our
// class cursor (and the canvas's) would win on every move, and JUCE plug-ins set theirs only when it changes.
LRESULT CALLBACK clipWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paintPanelBg(h); return 0;
    case WM_SETCURSOR: if ((HWND)wp != h) return FALSE; break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT CALLBACK hostWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto* e = reinterpret_cast<Embed*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paintPanelBg(h); return 0;
    case WM_SETFOCUS:
        if (e && !e->closing && e->view) sehOnFocus(e->view, 1);
        return 0;
    case WM_KILLFOCUS:
        if (e && !e->closing && e->view) sehOnFocus(e->view, 0);
        return 0;
    case WM_SETCURSOR:
        if ((HWND)wp != h) return FALSE;   // the plug-in's window: its cursor (see clipWndProc)
        break;
    case WM_NCDESTROY:
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// The cover: a child of the canvas above the clip that shows a picture of the plug-in taken from the screen while its view
// is closed and opened again; it covers only where the picture is (placeCover). It owns its bitmap. While a live view is under it
// (from the cut until the old view is closed, and once the new view is shown) the mouse goes through it to the plug-in
// (HTTRANSPARENT: same thread); while the view is closed or parked, clicks on it do nothing.
struct CoverPic {
    HBITMAP bmp = nullptr;
    int  w = 0, h = 0;
    int  sx0 = 0, sy0 = 0;             // the embed's scroll (px) when it was taken: the picture moves with the content
    int  dx = 0, dy = 0;               // where the picture's top-left is in the cover (<= 0 when the place shrank)
    bool passThrough = true;
};

LRESULT CALLBACK coverWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    auto* pic = reinterpret_cast<CoverPic*>(GetWindowLongPtrW(h, GWLP_USERDATA));   // set by coverUp after creation
    switch (msg) {
    case WM_NCHITTEST:
        if (pic && pic->passThrough) return HTTRANSPARENT;
        break;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(h, &ps);
        if (dc) {
            if (pic && pic->bmp) {
                if (HDC mem = CreateCompatibleDC(dc)) {
                    HGDIOBJ old = SelectObject(mem, pic->bmp);
                    BitBlt(dc, pic->dx, pic->dy, pic->w, pic->h, mem, 0, 0, SRCCOPY);
                    SelectObject(mem, old);
                    DeleteDC(mem);
                }
            }
            EndPaint(h, &ps);
        }
        return 0;
    }
    case WM_NCDESTROY:
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        if (pic) { if (pic->bmp) DeleteObject(pic->bmp); delete pic; }
        break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT CALLBACK parkWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_ERASEBKGND) return 1;
    return DefWindowProcW(h, msg, wp, lp);
}

void ensureWindowClasses()
{
    std::call_once(g_classOnce, [] {
        WNDCLASSEXW wc{ sizeof wc };
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = &clipWndProc;
        wc.hInstance = selfModule();
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.lpszClassName = kClipClass;
        RegisterClassExW(&wc);

        wc.lpfnWndProc = &hostWndProc;
        wc.lpszClassName = kHostClass;
        RegisterClassExW(&wc);

        wc.lpfnWndProc = &coverWndProc;
        wc.lpszClassName = kCoverClass;
        RegisterClassExW(&wc);

        wc.style = 0;
        wc.lpfnWndProc = &parkWndProc;
        wc.lpszClassName = kParkClass;
        RegisterClassExW(&wc);
    });
}

// User input on a card or its plug-in (mouse buttons, wheel, keys), seen by a thread hook on the UI thread (WH_GETMESSAGE:
// real input is posted). It tells the user's own toggles from a plug-in that keeps cutting itself (kReopenNoInputMax).
// Installed when an embed opens (tried again on the next open when it failed), removed when the last one closes.
HHOOK g_getMsgHook = nullptr;
bool  g_inputHooks = false;            // in place: without it the cap is not applied

bool isUserInputMsg(UINT m)
{
    return (m >= WM_LBUTTONDOWN && m <= WM_MOUSEHWHEEL && m != WM_LBUTTONUP && m != WM_RBUTTONUP && m != WM_MBUTTONUP &&
            m != WM_XBUTTONUP) || m == WM_KEYDOWN || m == WM_SYSKEYDOWN;
}

RECT viewportPx(const Embed* e);

// Input counts for one embed only: in its plug-in's windows (the clip and below), or a mouse message to its canvas (or a
// window in it, the cover's included) at a point inside its place (viewport); the other cards on that canvas do not count.
void noteUserInput(const MSG& m)
{
    HWND h = m.hwnd;
    if (!h) return;
    bool mouse = m.message >= WM_MOUSEFIRST && m.message <= WM_MOUSELAST;
    for (auto& [k, e] : g_embeds) {
        if (!e || e->closing || e->inputSinceReopen || !canvasAlive(e->canvas)) continue;
        if (e->clipHwnd && (h == e->clipHwnd || IsChild(e->clipHwnd, h))) {
            e->inputSinceReopen = true;
            continue;
        }
        HWND c = e->canvas->hwnd();
        if (!mouse || !c || (h != c && !IsChild(c, h))) continue;
        POINT p = m.pt;                // screen
        RECT v = viewportPx(e);
        if (ScreenToClient(c, &p) && PtInRect(&v, p)) e->inputSinceReopen = true;
    }
}

LRESULT CALLBACK getMsgHook(int code, WPARAM wp, LPARAM lp)
{
    // The message first: g_embeds is touched only for user input (not for what runs at exit, after statics are gone).
    if (code == HC_ACTION && wp == PM_REMOVE)
        if (const MSG* m = reinterpret_cast<const MSG*>(lp); m && isUserInputMsg(m->message) && !g_embeds.empty())
            noteUserInput(*m);
    return CallNextHookEx(nullptr, code, wp, lp);
}

void ensureInputHooks()
{
    if (g_getMsgHook) return;
    g_getMsgHook = SetWindowsHookExW(WH_GETMESSAGE, &getMsgHook, nullptr, GetCurrentThreadId());
    g_inputHooks = g_getMsgHook != nullptr;
    if (g_inputHooks) CU_LOGI("embed: input hook installed (WH_GETMESSAGE on the UI thread)");
    else CU_LOGW("embed: input hook not installed (err %lu): reopens are not capped by user input", GetLastError());
}

void dropInputHooks()
{
    if (!g_getMsgHook) return;
    UnhookWindowsHookEx(g_getMsgHook);
    g_getMsgHook = nullptr;
    g_inputHooks = false;
    CU_LOGI("embed: input hook removed (no embed open)");
}

// Records the host window's screen top when it differs from the last one seen.
void noteTop(Embed* e)
{
    RECT hr{};
    if (!e || !e->hostHwnd || !GetWindowRect(e->hostHwnd, &hr)) return;
    ULONGLONG now = GetTickCount64();
    if (e->topSeenN > 0 && e->topSeen[0] == hr.top) { e->topSeenMs[0] = now; return; }
    for (int i = (int)std::size(e->topSeen) - 1; i > 0; --i) { e->topSeen[i] = e->topSeen[i - 1]; e->topSeenMs[i] = e->topSeenMs[i - 1]; }
    e->topSeen[0] = hr.top;
    e->topSeenMs[0] = now;
    e->topSeenN = std::min(e->topSeenN + 1, (int)std::size(e->topSeen));
}

// A plug-in that sizes itself to the room under its window (JUCE editors do, against the bottom of the monitor's work
// area) asks for a height that ends exactly at that edge, measured from where its window was when it measured: now, or
// one of the recent tops (the window may have moved between the measurement and the request). `matchedTop` is the
// top that fits, `wasEarlier` whether it is an old one.
bool endsAtScreenEdge(Embed* e, int32_t nh, LONG* matchedTop, bool* wasEarlier)
{
    RECT hr{};
    if (!e || !e->hostHwnd || !GetWindowRect(e->hostHwnd, &hr)) return false;
    HMONITOR mon = MonitorFromWindow(e->hostHwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof mi };
    if (!mon || !GetMonitorInfoW(mon, &mi)) return false;
    auto closeTo = [&](LONG top, LONG edge) { return top + nh >= edge - 2 && top + nh <= edge + 2; };
    auto hits = [&](LONG top) { return closeTo(top, mi.rcMonitor.bottom) || closeTo(top, mi.rcWork.bottom); };
    if (hits(hr.top)) { if (matchedTop) *matchedTop = hr.top; if (wasEarlier) *wasEarlier = false; return true; }
    ULONGLONG now = GetTickCount64();
    for (int i = 0; i < e->topSeenN; ++i) {
        if (now - e->topSeenMs[i] > kTopSeenMs) break;
        if (e->topSeen[i] != hr.top && hits(e->topSeen[i])) {
            if (matchedTop) *matchedTop = e->topSeen[i];
            if (wasEarlier) *wasEarlier = true;
            return true;
        }
    }
    return false;
}

// Moves the (hidden) clip to the top-left of the work area of the monitor its card shows it on (the viewport's, else
// the canvas's), the host at its origin: the most room a plug-in can find under and right of its window. Nothing is
// shown: the clip stays hidden until unparked. Hiding can run focus callbacks into the plug-in: a registered embed is
// looked up again after it; returns false when it could not park or the embed went away (the caller re-validates).
bool parkClip(Embed* e, bool registered)
{
    if (!e || !e->clipHwnd || !e->hostHwnd || !e->canvas || !e->canvas->hwnd()) return false;
    CuEmbed handle = e->handle;
    HWND canvasHwnd = e->canvas->hwnd();
    HMONITOR mon = nullptr;
    if (e->viewport.w > 0.f && e->viewport.h > 0.f) {
        float s = safeScale(e->canvas);
        RECT vr{ (LONG)std::lround(e->viewport.x * s), (LONG)std::lround(e->viewport.y * s),
                 (LONG)std::lround((e->viewport.x + e->viewport.w) * s), (LONG)std::lround((e->viewport.y + e->viewport.h) * s) };
        MapWindowPoints(canvasHwnd, nullptr, reinterpret_cast<POINT*>(&vr), 2);
        mon = MonitorFromRect(&vr, MONITOR_DEFAULTTONULL);
    }
    e->parkOnCard = mon != nullptr;
    if (!mon) mon = MonitorFromWindow(canvasHwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof mi };
    if (!mon || !GetMonitorInfoW(mon, &mi)) return false;
    POINT p{ mi.rcWork.left, mi.rcWork.top };
    ScreenToClient(canvasHwnd, &p);
    int hw = std::max(1, (int)e->plugW), hh = std::max(1, (int)e->plugH);
    if (IsWindowVisible(e->clipHwnd)) {
        HWND clip = e->clipHwnd;
        ShowWindow(clip, SW_HIDE);
        if (registered && !(e = findLive(handle))) return false;
    }
    e->currentlyShown = false;
    e->lastClipX = p.x; e->lastClipY = p.y; e->lastClipW = hw; e->lastClipH = hh;
    e->lastHostX = 0; e->lastHostY = 0; e->lastHostW = hw; e->lastHostH = hh;
    HWND host = e->hostHwnd;
    SetWindowPos(e->clipHwnd, nullptr, p.x, p.y, hw, hh, SWP_NOZORDER | SWP_NOACTIVATE | SWP_HIDEWINDOW);
    SetWindowPos(host, nullptr, 0, 0, hw, hh, SWP_NOZORDER | SWP_NOACTIVATE);
    return !registered || findLive(handle) != nullptr;
}

// The embed's place in its canvas (client px): where the clip is shown.
RECT viewportPx(const Embed* e)
{
    float s = safeScale(e->canvas);
    LONG x0 = std::lround(e->viewport.x * s), y0 = std::lround(e->viewport.y * s);
    return { x0, y0, std::lround((e->viewport.x + e->viewport.w) * s), std::lround((e->viewport.y + e->viewport.h) * s) };
}

// Whether the screen shows `root` all over `r` (screen coordinates): `r` lies on monitors and no visible, uncloaked top-level
// window above `root` in the z-order overlaps it (its visible frame). Sends no message (it runs inside a plug-in's call);
// click-through overlays (WS_EX_TRANSPARENT) do not count.
bool shownOnScreen(HWND root, const RECT& r)
{
    if (!IsWindowVisible(root) || IsIconic(root)) return false;
    const POINT corners[4] = { { r.left, r.top }, { r.right - 1, r.top }, { r.left, r.bottom - 1 }, { r.right - 1, r.bottom - 1 } };
    for (POINT p : corners)
        if (!MonitorFromPoint(p, MONITOR_DEFAULTTONULL)) return false;
    for (HWND w = GetWindow(root, GW_HWNDPREV); w; w = GetWindow(w, GW_HWNDPREV)) {
        if (!IsWindowVisible(w) || IsIconic(w) || (GetWindowLongPtrW(w, GWL_EXSTYLE) & WS_EX_TRANSPARENT)) continue;
        BOOL cloaked = FALSE;
        if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) && cloaked) continue;
        RECT wr{}, x{};
        if (FAILED(DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &wr, sizeof wr)) && !GetWindowRect(w, &wr)) continue;
        if (IntersectRect(&x, &wr, &r)) return false;
    }
    return true;
}

// The screen pixels of `r` (screen coordinates) as a bitmap: from the screen when the window that holds `within` is on top
// there (what is shown, the plug-in's GPU content included), else, with `allowPrint`, PrintWindow(PW_RENDERFULLCONTENT) of
// that root window cut to `r` (never from inside a plug-in's call: it can send paint messages). nullptr when neither.
HBITMAP grabPicture(HWND within, RECT r, bool allowPrint, const char** how)
{
    *how = "none";
    int w = r.right - r.left, h = r.bottom - r.top;
    HWND root = GetAncestor(within, GA_ROOT);
    if (!root || w <= 0 || h <= 0 || w > kMaxViewDim || h > kMaxViewDim) return nullptr;
    bool onTop = shownOnScreen(root, r);
    if (!onTop && !allowPrint) { *how = "covered by another window or off screen"; return nullptr; }
    HDC screen = GetDC(nullptr);
    if (!screen) return nullptr;
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP bmp = mem ? CreateCompatibleBitmap(screen, w, h) : nullptr;
    bool ok = false;
    if (bmp) {
        HGDIOBJ old = SelectObject(mem, bmp);
        if (onTop) {
            ok = BitBlt(mem, 0, 0, w, h, screen, r.left, r.top, SRCCOPY) != FALSE;
            if (ok) *how = "screen";
        } else if (RECT rr{}; !IsIconic(root) && GetWindowRect(root, &rr)) {
            HDC full = CreateCompatibleDC(screen);
            HBITMAP fb = full ? CreateCompatibleBitmap(screen, rr.right - rr.left, rr.bottom - rr.top) : nullptr;
            if (fb) {
                HGDIOBJ o2 = SelectObject(full, fb);
                if (PrintWindow(root, full, 2 /*PW_RENDERFULLCONTENT*/))
                    ok = BitBlt(mem, 0, 0, w, h, full, r.left - rr.left, r.top - rr.top, SRCCOPY) != FALSE;
                if (ok) *how = "printwindow";
                SelectObject(full, o2);
                DeleteObject(fb);
            }
            if (full) DeleteDC(full);
        }
        SelectObject(mem, old);
    }
    if (mem) DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    if (!ok && bmp) { DeleteObject(bmp); bmp = nullptr; }
    return bmp;
}

// Puts the cover (see coverWndProc) over the clip with the picture the clip shows now. Only our own windows are touched
// (no plug-in callback), also from inside resizeView. False when there is no picture.
bool coverUp(Embed* e, bool allowPrint)
{
    if (!e || !e->clipHwnd || !e->canvas || !canvasAlive(e->canvas) || !e->canvas->hwnd()) return false;
    if (e->coverHwnd && IsWindow(e->coverHwnd)) return true;
    e->coverHwnd = nullptr;   // gone with its parent: a new one
    RECT r{};
    if (!e->currentlyShown || !IsWindowVisible(e->clipHwnd) || !GetWindowRect(e->clipHwnd, &r)) return false;
    double t0 = probeNowMs();
    const char* how = "none";
    HBITMAP bmp = grabPicture(e->clipHwnd, r, allowPrint, &how);
    if (!bmp) {
        CU_LOGI("embed: %p no picture for the cover (%s)", (void*)e->handle, how);
        return false;
    }
    HWND canvasHwnd = e->canvas->hwnd();
    POINT p{ r.left, r.top };
    ScreenToClient(canvasHwnd, &p);
    auto* pic = new CoverPic{};
    float s = safeScale(e->canvas);
    pic->bmp = bmp;
    pic->w = (int)(r.right - r.left);
    pic->h = (int)(r.bottom - r.top);
    pic->sx0 = (int)std::lround(e->scrollX * s);
    pic->sy0 = (int)std::lround(e->scrollY * s);
    HWND c = CreateWindowExW(WS_EX_NOPARENTNOTIFY, kCoverClass, L"", WS_CHILD | WS_CLIPSIBLINGS, p.x, p.y, pic->w, pic->h, canvasHwnd, nullptr,
                             selfModule(), nullptr);
    if (!c) { DeleteObject(bmp); delete pic; return false; }
    SetWindowLongPtrW(c, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(pic));   // the window owns it from here (WM_NCDESTROY)
    e->coverHwnd = c;
    e->coverAtMs = GetTickCount64();
    SetWindowPos(c, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    UpdateWindow(c);   // the cover's own paint only
    CU_LOGI("embed: %p covered with its last picture (%s, %.1f ms, %dx%d px at [%ld,%ld])", (void*)e->handle, how,
            probeNowMs() - t0, pic->w, pic->h, r.left, r.top);
    return true;
}

// Whether the mouse goes through the cover to the plug-in (see CoverPic).
void setCoverPass(Embed* e, bool pass)
{
    if (!e || !e->coverHwnd) return;
    if (auto* pic = reinterpret_cast<CoverPic*>(GetWindowLongPtrW(e->coverHwnd, GWLP_USERDATA))) pic->passThrough = pass;
}

// The cover follows the embed's place in the card (also while the clip is parked elsewhere), with the picture where the
// content it shows is now (scroll, a place cut from the top or the left), and only where both are: where the card grew,
// the plug-in's new view shows as soon as it is there (no blank).
void placeCover(Embed* e)
{
    if (!e || !e->coverHwnd || !e->canvas || !canvasAlive(e->canvas)) return;
    auto* pic = reinterpret_cast<CoverPic*>(GetWindowLongPtrW(e->coverHwnd, GWLP_USERDATA));
    if (!pic) return;
    RECT v = viewportPx(e);
    float s = safeScale(e->canvas);
    LONG px = v.left - std::lround(e->scrollX * s) + pic->sx0, py = v.top - std::lround(e->scrollY * s) + pic->sy0;
    RECT p{ px, py, px + pic->w, py + pic->h }, c{};
    if (!e->explicitVisible || !IntersectRect(&c, &v, &p)) {
        if (IsWindowVisible(e->coverHwnd)) ShowWindow(e->coverHwnd, SW_HIDE);
        return;
    }
    int dx = (int)(p.left - c.left), dy = (int)(p.top - c.top);
    bool moved = dx != pic->dx || dy != pic->dy;
    pic->dx = dx;
    pic->dy = dy;
    RECT cur{};
    GetWindowRect(e->coverHwnd, &cur);
    MapWindowPoints(nullptr, e->canvas->hwnd(), reinterpret_cast<POINT*>(&cur), 2);
    bool resized = cur.right - cur.left != c.right - c.left || cur.bottom - cur.top != c.bottom - c.top;
    if (!resized && !moved && cur.left == c.left && cur.top == c.top && IsWindowVisible(e->coverHwnd)) return;
    SetWindowPos(e->coverHwnd, nullptr, c.left, c.top, c.right - c.left, c.bottom - c.top,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (resized || moved) InvalidateRect(e->coverHwnd, nullptr, FALSE);
}

// Takes the cover away. `keepPixels`: hidden without a repaint of what it covered, so its picture stays on screen until
// what is under it paints (the caller has the clip shown there and invalidates it).
void dropCover(Embed* e, bool keepPixels)
{
    if (!e || !e->coverHwnd) return;
    HWND c = e->coverHwnd;
    e->coverHwnd = nullptr;
    if (keepPixels)
        SetWindowPos(c, nullptr, 0, 0, 0, 0, SWP_HIDEWINDOW | SWP_NOREDRAW | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (IsWindow(c)) DestroyWindow(c);
}

// When the next reopen may run (see requestRemeasure): kReopenGapMs after the last one was shown, and no more than
// kReopenBurstMax in kReopenBurstMs.
ULONGLONG earliestReopen(const Embed* e, ULONGLONG now)
{
    ULONGLONG at = now;
    if (e->revealedAtMs) at = std::max(at, e->revealedAtMs + kReopenGapMs);
    if (ULONGLONG oldest = e->reopenRunsMs[kReopenBurstMax - 1]) at = std::max(at, oldest + kReopenBurstMs);
    return at;
}

bool reopenAllowed(Embed* e)
{
    if (g_reopenOff || e->remeasureFails >= kReopenFailMax) return false;
    if (g_inputHooks && e->reopensNoInput >= kReopenNoInputMax && !e->inputSinceReopen) {
        if (!e->noInputLogged)
            CU_LOGI("embed: reopen %p not tried: %d reopens in a row without input on the card or the plug-in (again after"
                    " some)", (void*)e->handle, e->reopensNoInput);
        e->noInputLogged = true;
        return false;
    }
    return true;
}

// Sets the reopen due when its turn comes (at least the next tick); a later turn is logged.
void planReopen(Embed* e, ULONGLONG now)
{
    ULONGLONG at = earliestReopen(e, now);
    e->remeasureDueMs = std::max(at, now);
    if (at <= now) return;
    int recent = 0;
    for (ULONGLONG t : e->reopenRunsMs) recent += (t && now - t < kReopenBurstMs) ? 1 : 0;
    CU_LOGI("embed: reopen %p deferred %llu ms (the last one was shown %llu ms ago; %d ran in the last %llu s)", (void*)e->handle,
            (unsigned long long)(at - now), e->revealedAtMs ? (unsigned long long)(now - e->revealedAtMs) : 0ull, recent,
            (unsigned long long)(kReopenBurstMs / 1000));
}

// A size request of the plug-in's own, at its place. `cut`: it ends at the screen edge (a canResize=0 plug-in that cut
// itself). One that is not cut drops a reopen still waiting (and lets the card show the plug-in again); a cut that
// comes soon after a reopen was shown, with nothing between, means that reopen did not help.
void noteOwnRequest(Embed* e, bool cut, ULONGLONG now)
{
    if (!cut) {
        e->otherSinceReveal = true;
        if (e->remeasureDueMs || e->holdResized) {
            CU_LOGI("embed: reopen %p dropped: the plug-in asked a size that is not cut", (void*)e->handle);
            e->remeasureDueMs = 0;
            e->holdResized = false;   // the RESIZED of this request tells the mod
            dropCover(e, /*keepPixels=*/false);
        }
        return;
    }
    if (!e->holdResized) e->clampAtMs = now;   // the request the reopen answers (held: the first, its picture is shown)
    if (e->revealedAtMs && !e->otherSinceReveal && !e->revealCounted && now - e->revealedAtMs < kStickMs) {
        ++e->remeasureFails;
        e->revealCounted = true;      // once per reopen
        CU_LOGI("embed: reopen %p did not help: the plug-in cut itself again %llu ms after it was shown, nothing between"
                " (%d of %d)", (void*)e->handle, (unsigned long long)(now - e->revealedAtMs), e->remeasureFails, kReopenFailMax);
    }
}

bool applyWindowLayout(Embed* e, bool registered, bool force = false)
{
    if (!e || !e->clipHwnd || !e->hostHwnd || !e->canvas) return false;
    e->batchPending = false;
    placeCover(e);   // our own window only
    if (e->parked) {
        // Held hidden at the park position (see parkClip), also when the canvas moved under it (the zone push of the
        // open itself comes before the plug-in measures); the host follows the plug-in's size.
        CuEmbed ph = e->handle;
        parkClip(e, registered);
        if (registered && !(e = findLive(ph))) return false;
        noteTop(e);
        return true;
    }
    CuEmbed handle = e->handle;
    float s = safeScale(e->canvas);
    int cx = (int)std::lround(e->viewport.x * s);
    int cy = (int)std::lround(e->viewport.y * s);
    int cw = (int)std::lround((e->viewport.x + e->viewport.w) * s) - cx;
    int ch = (int)std::lround((e->viewport.y + e->viewport.h) * s) - cy;
    int sx = (int)std::lround(e->scrollX * s);
    int sy = (int)std::lround(e->scrollY * s);
    int hx = -sx;
    int hy = -sy;
    int hw = std::max(1, (int)e->plugW);
    int hh = std::max(1, (int)e->plugH);

    // Update cached layout fields BEFORE every ShowWindow/SetWindowPos and re-validate
    // `findLive(handle)` afterward: ShowWindow(SW_HIDE) synchronously sends WM_KILLFOCUS
    // -> IPlugView::onFocus(0), which may trigger teardown and delete `e`.
    bool wantShow = e->explicitVisible && cw > 0 && ch > 0;
    if (wantShow) {
        bool clipChanged = force || !e->hasAppliedLayout || !e->currentlyShown ||
                           cx != e->lastClipX || cy != e->lastClipY || cw != e->lastClipW || ch != e->lastClipH;
        bool hostResized = force || !e->hasAppliedLayout || hw != e->lastHostW || hh != e->lastHostH;
        bool hostChanged = hostResized || hx != e->lastHostX || hy != e->lastHostY;
        double t0 = probeNowMs(), tHost = 0, tClip = 0, tRdwClip = 0, tRdwCanvas = 0;
        if (hostChanged) {
            HWND hostHwnd = e->hostHwnd;
            e->lastHostX = hx; e->lastHostY = hy; e->lastHostW = hw; e->lastHostH = hh;
            SetWindowPos(hostHwnd, nullptr, hx, hy, hw, hh,
                         SWP_NOZORDER | SWP_NOACTIVATE | (hostResized ? SWP_NOCOPYBITS : 0u));
            tHost = probeNowMs() - t0;
            if (registered) { e = findLive(handle); if (!e) return false; }
        }
        if (clipChanged) {
            HWND clipHwnd = e->clipHwnd;
            HWND canvasHwnd = e->canvas->hwnd();
            bool wasShown = e->currentlyShown;
            bool pureTranslate = wasShown && !hostChanged && cw == e->lastClipW && ch == e->lastClipH;
            RECT dirty{ std::min(e->lastClipX, cx), std::min(e->lastClipY, cy),
                        std::max(e->lastClipX + e->lastClipW, cx + cw), std::max(e->lastClipY + e->lastClipH, cy + ch) };
            UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | (wasShown ? 0u : SWP_SHOWWINDOW) | (pureTranslate ? 0u : SWP_NOCOPYBITS);
            e->lastClipX = cx; e->lastClipY = cy; e->lastClipW = cw; e->lastClipH = ch;
            e->currentlyShown = true;
            e->hasAppliedLayout = true;
            double tc0 = probeNowMs();
            SetWindowPos(clipHwnd, nullptr, cx, cy, cw, ch, flags);
            tClip = probeNowMs() - tc0;
            if (registered) { e = findLive(handle); if (!e) return false; }
            if (wasShown) {
                UINT now = g_cbDepth > 0 ? 0u : (UINT)RDW_UPDATENOW;
                double tr0 = probeNowMs();
                if (!pureTranslate && now && IsWindow(clipHwnd))
                    RedrawWindow(clipHwnd, nullptr, nullptr, RDW_ALLCHILDREN | now);
                tRdwClip = probeNowMs() - tr0;
                if (registered) { e = findLive(handle); if (!e) return false; }
                double tr1 = probeNowMs();
                if (canvasAlive(e->canvas) && IsWindow(canvasHwnd)) {
                    if (e->canvas->inLayoutBatch()) e->canvas->noteBatchChildDirty(dirty);
                    else RedrawWindow(canvasHwnd, &dirty, nullptr, RDW_INVALIDATE | now);
                }
                tRdwCanvas = probeNowMs() - tr1;
                if (registered) { e = findLive(handle); if (!e) return false; }
            }
            double tTot = probeNowMs() - t0;
            if (wasShown && tTot >= 4.0) {
                CU_LOGD("perf embed layout %p: total=%.1fms swpHost=%.1fms swpClip=%.1fms rdwClip=%.1fms rdwCanvas=%.1fms pure=%d",
                        (void*)handle, tTot, tHost, tClip, tRdwClip, tRdwCanvas, pureTranslate ? 1 : 0);
            }
        } else {
            if (hostChanged && e->currentlyShown && IsWindow(e->clipHwnd)) {
                UINT now = g_cbDepth > 0 ? 0u : (UINT)RDW_UPDATENOW;
                if (hostResized)
                    RedrawWindow(e->clipHwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | now);
                else if (now)
                    RedrawWindow(e->clipHwnd, nullptr, nullptr, RDW_ALLCHILDREN | now);
                if (registered) { e = findLive(handle); if (!e) return false; }
            }
            e->currentlyShown = true;
            e->hasAppliedLayout = true;
        }
    } else {
        if (e->currentlyShown || force || !e->hasAppliedLayout) {
            HWND clipHwnd = e->clipHwnd;
            e->currentlyShown = false;
            ShowWindow(clipHwnd, SW_HIDE);
            if (registered) { e = findLive(handle); if (!e) return false; }
        }
        bool hostChanged = force || !e->hasAppliedLayout || hw != e->lastHostW || hh != e->lastHostH;
        e->hasAppliedLayout = true;
        if (hostChanged) {
            HWND hostHwnd = e->hostHwnd;
            e->lastHostX = hx; e->lastHostY = hy; e->lastHostW = hw; e->lastHostH = hh;
            SetWindowPos(hostHwnd, nullptr, hx, hy, hw, hh, SWP_NOZORDER | SWP_NOACTIVATE);
            if (registered) { e = findLive(handle); if (!e) return false; }
        }
    }
    noteTop(e);   // shown or hidden, the plug-in may measure at this place before the next tick (edge-clamp detection)
    return true;
}

// Batched flush for embeds on `c` whose setBounds ran inside a Canvas input/resize dispatch:
// moves all changed sibling clipHwnds in one DeferWindowPos transaction, repaints only non-pure-translation clips,
// and hands the union dirty rect to `c` for one single UpdateWindow.
void flushLayoutBatch(Canvas* c)
{
    if (!c || !canvasAlive(c) || !c->hwnd()) return;
    std::vector<CuEmbed> batch;
    for (auto& [h, e] : g_embeds) {
        if (e && !e->closing && e->canvas == c && e->batchPending) {
            e->batchPending = false;
            batch.push_back(h);
        }
    }
    if (batch.empty()) return;

    double t0 = probeNowMs(), tHost = 0.0;
    struct ClipOp {
        CuEmbed handle;
        HWND clipHwnd;
        int cx, cy, cw, ch;
        bool wasShown;
        bool pureTranslate;
        RECT dirty;
    };
    std::vector<ClipOp> clipOps;
    clipOps.reserve(batch.size());
    struct HostOnlyRedraw {
        HWND clipHwnd;
        bool resized;
    };
    std::vector<HostOnlyRedraw> hostOnlyRedrawClips;

    float s = safeScale(c);
    for (CuEmbed handle : batch) {
        Embed* e = findLive(handle);
        if (!e || !e->clipHwnd || !e->hostHwnd || e->canvas != c) continue;
        if (e->parked) { applyWindowLayout(e, true); continue; }
        placeCover(e);
        int cx = (int)std::lround(e->viewport.x * s);
        int cy = (int)std::lround(e->viewport.y * s);
        int cw = (int)std::lround((e->viewport.x + e->viewport.w) * s) - cx;
        int ch = (int)std::lround((e->viewport.y + e->viewport.h) * s) - cy;
        int hx = -(int)std::lround(e->scrollX * s);
        int hy = -(int)std::lround(e->scrollY * s);
        int hw = std::max(1, (int)e->plugW);
        int hh = std::max(1, (int)e->plugH);
        bool wantShow = e->explicitVisible && cw > 0 && ch > 0;
        if (!wantShow) {
            if (e->currentlyShown || !e->hasAppliedLayout) {
                RECT oldR{ e->lastClipX, e->lastClipY, e->lastClipX + e->lastClipW, e->lastClipY + e->lastClipH };
                bool wasShown = e->currentlyShown;
                HWND clipHwnd = e->clipHwnd;
                e->currentlyShown = false;
                ShowWindow(clipHwnd, SW_HIDE);
                if (wasShown && canvasAlive(c)) c->noteBatchChildDirty(oldR);
                if (!(e = findLive(handle))) continue;
            }
            bool hostChanged = !e->hasAppliedLayout || hw != e->lastHostW || hh != e->lastHostH;
            e->hasAppliedLayout = true;
            if (hostChanged) {
                HWND hostHwnd = e->hostHwnd;
                e->lastHostX = hx; e->lastHostY = hy; e->lastHostW = hw; e->lastHostH = hh;
                SetWindowPos(hostHwnd, nullptr, hx, hy, hw, hh, SWP_NOZORDER | SWP_NOACTIVATE);
            }
            continue;
        }
        bool hostResized = !e->hasAppliedLayout || hw != e->lastHostW || hh != e->lastHostH;
        bool hostChanged = hostResized || hx != e->lastHostX || hy != e->lastHostY;
        if (hostChanged) {
            double th0 = probeNowMs();
            HWND hostHwnd = e->hostHwnd;
            e->lastHostX = hx; e->lastHostY = hy; e->lastHostW = hw; e->lastHostH = hh;
            SetWindowPos(hostHwnd, nullptr, hx, hy, hw, hh,
                         SWP_NOZORDER | SWP_NOACTIVATE | (hostResized ? SWP_NOCOPYBITS : 0u));
            tHost += probeNowMs() - th0;
            if (!(e = findLive(handle))) continue;
        }
        bool clipChanged = !e->hasAppliedLayout || !e->currentlyShown ||
                           cx != e->lastClipX || cy != e->lastClipY || cw != e->lastClipW || ch != e->lastClipH;
        if (clipChanged) {
            bool wasShown = e->currentlyShown;
            bool pureTranslate = wasShown && !hostChanged && cw == e->lastClipW && ch == e->lastClipH;
            RECT dirty{ std::min(e->lastClipX, cx), std::min(e->lastClipY, cy),
                        std::max(e->lastClipX + e->lastClipW, cx + cw), std::max(e->lastClipY + e->lastClipH, cy + ch) };
            e->lastClipX = cx; e->lastClipY = cy; e->lastClipW = cw; e->lastClipH = ch;
            e->currentlyShown = true;
            e->hasAppliedLayout = true;
            clipOps.push_back({ handle, e->clipHwnd, cx, cy, cw, ch, wasShown, pureTranslate, dirty });
        } else {
            if (hostChanged && e->currentlyShown && IsWindow(e->clipHwnd))
                hostOnlyRedrawClips.push_back({ e->clipHwnd, hostResized });
            e->currentlyShown = true;
            e->hasAppliedLayout = true;
        }
    }

    double tDwp0 = probeNowMs();
    if (!clipOps.empty()) {
        HDWP hdwp = clipOps.size() > 1 ? BeginDeferWindowPos((int)clipOps.size()) : nullptr;
        if (hdwp) {
            for (const ClipOp& op : clipOps) {
                if (!IsWindow(op.clipHwnd)) continue;
                UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | (op.wasShown ? 0u : SWP_SHOWWINDOW) | (op.pureTranslate ? 0u : SWP_NOCOPYBITS);
                hdwp = DeferWindowPos(hdwp, op.clipHwnd, nullptr, op.cx, op.cy, op.cw, op.ch, flags);
                if (!hdwp) break;
            }
            if (hdwp) {
                EndDeferWindowPos(hdwp);
            } else {
                for (const ClipOp& op : clipOps) {
                    if (!IsWindow(op.clipHwnd)) continue;
                    UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | (op.wasShown ? 0u : SWP_SHOWWINDOW) | (op.pureTranslate ? 0u : SWP_NOCOPYBITS);
                    SetWindowPos(op.clipHwnd, nullptr, op.cx, op.cy, op.cw, op.ch, flags);
                }
            }
        } else {
            const ClipOp& op = clipOps[0];
            if (IsWindow(op.clipHwnd)) {
                UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | (op.wasShown ? 0u : SWP_SHOWWINDOW) | (op.pureTranslate ? 0u : SWP_NOCOPYBITS);
                SetWindowPos(op.clipHwnd, nullptr, op.cx, op.cy, op.cw, op.ch, flags);
            }
        }
    }
    double tDwp = probeNowMs() - tDwp0;

    double tRdw0 = probeNowMs();
    for (const ClipOp& op : clipOps)
        if (op.wasShown && canvasAlive(c)) c->noteBatchChildDirty(op.dirty);
    UINT now = g_cbDepth > 0 ? 0u : (UINT)RDW_UPDATENOW;
    for (const ClipOp& op : clipOps) {
        if (!op.pureTranslate && now && IsWindow(op.clipHwnd)) {
            // Repaint clipped / resized / newly entered clips synchronously so WM_PAINT-driven plug-ins (VSTGUI)
            // do not starve behind continuous mouse-drag input and leave stale pixels or trails; pure-translate
            // clips keep their blitted pixels and skip this entirely. SWP_NOCOPYBITS above already invalidated
            // these clips, so omit RDW_INVALIDATE and flush the existing update region.
            RedrawWindow(op.clipHwnd, nullptr, nullptr, RDW_ALLCHILDREN | now);
        }
    }
    for (const HostOnlyRedraw& hr : hostOnlyRedrawClips) {
        if (!IsWindow(hr.clipHwnd)) continue;
        if (hr.resized) {
            RedrawWindow(hr.clipHwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | now);
        } else if (now) {
            // Pure host move (inner scroll): SetWindowPos blitted the overlapping region and invalidated
            // only the newly exposed strip; flush that strip synchronously without invalidating the whole plug-in.
            RedrawWindow(hr.clipHwnd, nullptr, nullptr, RDW_ALLCHILDREN | now);
        }
    }
    double tRdw = probeNowMs() - tRdw0;

    for (CuEmbed handle : batch)
        if (Embed* e = findLive(handle)) noteTop(e);

    double tTot = probeNowMs() - t0;
    if ((!clipOps.empty() || !hostOnlyRedrawClips.empty()) && tTot >= 4.0) {
        CU_LOGD("perf embed batch (clips=%zu hostOnly=%zu/%zu): total=%.1fms host=%.1fms dwp=%.1fms rdwClips=%.1fms",
                clipOps.size(), hostOnlyRedrawClips.size(), batch.size(), tTot, tHost, tDwp, tRdw);
    }
}

// ---------------------------------------------------------------------------
// busy(P) (embed-modal-contract.md section 1): code of plug-in P is on the UI thread's stack right now. The current
// stack is walked to the thread start and each return address is checked against P's modules (PlugMods): it sees P's
// dialogs and message boxes whatever their owner, its popup menus, its own drag / capture loops and a call P is making
// into us; it ignores Cubase's prompts, other plug-ins' dialogs and P's modeless windows. When the walk does not reach the
// thread start (truncated, a frame without unwind data), or embed-busy-per-root.txt is there, the fallback decides: a menu
// is open on this thread, or P's root window is disabled. Pure: it tears nothing down and calls no plug-in or mod.
// ---------------------------------------------------------------------------
constexpr ULONG kMaxFrames = 1024;
struct StackSnap {
    void*  frames[kMaxFrames];
    USHORT n = 0;
    bool   complete = false;
};
StackSnap g_stack;                     // UI thread only; filled by captureStack (nothing it calls runs foreign code)
uintptr_t g_threadStart[2]{};          // RtlUserThreadStart, BaseThreadInitThunk
bool g_threadStartKnown = false;

// File name of a module path as UTF-8, always terminated (a name that does not fit is cut).
void moduleFileName(const wchar_t* path, char* out, int cap)
{
    const wchar_t* slash = wcsrchr(path, L'\\');
    const wchar_t* name = slash ? slash + 1 : path;
    if (WideCharToMultiByte(CP_UTF8, 0, name, -1, out, cap, nullptr, nullptr) > 0) return;
    int i = 0;                         // too long for `out` (or not convertible): ASCII, cut
    for (; name[i] && i < cap - 1; ++i) out[i] = name[i] < 0x80 ? (char)name[i] : '?';
    out[i] = 0;
}

void addModuleOf(PlugMods& m, const void* addr)
{
    HMODULE mod = nullptr;
    if (!addr || m.n >= 2 ||
        !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(addr), &mod) || !mod ||
        mod == GetModuleHandleW(nullptr) || mod == selfModule())   // never Cubase's exe or CubaysCore
        return;
    uintptr_t base = reinterpret_cast<uintptr_t>(mod);
    for (int i = 0; i < m.n; ++i)
        if (m.lo[i] == base) return;
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    m.lo[m.n] = base;
    m.hi[m.n] = base + nt->OptionalHeader.SizeOfImage;
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(mod, path, MAX_PATH);
    moduleFileName(path, m.name[m.n], (int)sizeof m.name[m.n]);
    ++m.n;
}

// The modules of P: of its view's vtable and of its controller's vtable (usually one .vst3).
PlugMods modulesOf(IPlugView* view, IEditController* ec)
{
    PlugMods m;
    if (view) addModuleOf(m, *reinterpret_cast<void* const*>(view));
    if (ec) addModuleOf(m, *reinterpret_cast<void* const*>(ec));
    return m;
}

bool isThreadStartFrame(const void* pc)
{
    uintptr_t a = reinterpret_cast<uintptr_t>(pc);
    for (uintptr_t ts : g_threadStart) {
        if (!ts) continue;
        if (a >= ts && a < ts + 0x200) return true;
        DWORD64 imageBase = 0;
        if (PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(a, &imageBase, nullptr); fe && imageBase + fe->BeginAddress == ts)
            return true;
    }
    return false;
}

void captureStack(StackSnap& s)
{
    if (!g_threadStartKnown) {
        g_threadStartKnown = true;
        if (HMODULE nt = GetModuleHandleW(L"ntdll.dll"))
            g_threadStart[0] = reinterpret_cast<uintptr_t>(GetProcAddress(nt, "RtlUserThreadStart"));
        if (HMODULE k32 = GetModuleHandleW(L"kernel32.dll"))
            g_threadStart[1] = reinterpret_cast<uintptr_t>(GetProcAddress(k32, "BaseThreadInitThunk"));
    }
    s.n = RtlCaptureStackBackTrace(0, kMaxFrames, s.frames, nullptr);
    s.complete = false;
    if (s.n == 0 || s.n >= kMaxFrames) return;              // nothing, or truncated
    for (int i = (int)s.n - 1; i >= 0 && i >= (int)s.n - 4; --i)
        if (isThreadStartFrame(s.frames[i])) { s.complete = true; return; }
}

std::string frameModule(const void* pc)
{
    HMODULE mod = nullptr;
    wchar_t path[MAX_PATH]{};
    if (pc && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                 reinterpret_cast<LPCWSTR>(pc), &mod) && mod)
        GetModuleFileNameW(mod, path, MAX_PATH);
    char out[96] = "(no module)";
    if (*path) moduleFileName(path, out, (int)sizeof out);
    return out;
}

// busy(P) on a captured stack: a frame of P's modules on it, or P's root window `root` disabled (a dialog over the window
// P sits in, the per-root test, always counted). When the walk does not reach the thread start (or embed-busy-per-root.txt
// is there) an open menu counts too. `why` gets the line the log uses.
bool pluginBusy(const PlugMods& m, HWND root, const StackSnap& s, char* why, size_t cap)
{
    const bool walk = !g_busyPerRoot && s.complete && m.n > 0;
    if (walk) {
        for (USHORT i = 0; i < s.n; ++i) {
            uintptr_t pc = reinterpret_cast<uintptr_t>(s.frames[i]);
            for (int k = 0; k < m.n; ++k)
                if (pc >= m.lo[k] && pc < m.hi[k]) {
                    snprintf(why, cap, "busy(P): frame in %s at %u of %u, walk complete", m.name[k], (unsigned)i, (unsigned)s.n);
                    return true;
                }
        }
        if (root && IsWindow(root) && !IsWindowEnabled(root)) {
            snprintf(why, cap, "busy(P): its window %p is disabled (no frame in %s%s%s among %u)", (void*)root, m.name[0],
                     m.n > 1 ? " / " : "", m.n > 1 ? m.name[1] : "", (unsigned)s.n);
            return true;
        }
        snprintf(why, cap, "not busy(P): no frame in %s%s%s among %u, walk complete, its window enabled", m.name[0],
                 m.n > 1 ? " / " : "", m.n > 1 ? m.name[1] : "", (unsigned)s.n);
        return false;
    }
    char cause[160];
    if (g_busyPerRoot) snprintf(cause, sizeof cause, "embed-busy-per-root.txt");
    else if (m.n == 0) snprintf(cause, sizeof cause, "the plug-in's module is not known");
    else snprintf(cause, sizeof cause, "walk incomplete: %u frames%s, the last in %s", (unsigned)s.n,
                  s.n >= kMaxFrames ? " (truncated)" : "", s.n ? frameModule(s.frames[s.n - 1]).c_str() : "-");
    GUITHREADINFO gi{ sizeof gi };
    if (GetGUIThreadInfo(GetCurrentThreadId(), &gi) && (gi.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE))) {
        snprintf(why, cap, "busy(P) by the fallback (%s): a menu is open", cause);
        return true;
    }
    if (root && IsWindow(root) && !IsWindowEnabled(root)) {
        snprintf(why, cap, "busy(P) by the fallback (%s): its window %p is disabled", cause, (void*)root);
        return true;
    }
    snprintf(why, cap, "not busy(P) by the fallback (%s)", cause);
    return false;
}

HWND embedRoot(const Embed* e)
{
    if (e && e->canvas && canvasAlive(e->canvas) && e->canvas->hwnd()) return GetAncestor(e->canvas->hwnd(), GA_ROOT);
    return nullptr;
}

// busy(P) of a live embed now (one stack walk).
bool embedBusy(const Embed* e, char* why, size_t cap)
{
    captureStack(g_stack);
    return pluginBusy(e->mods, embedRoot(e), g_stack, why, cap);
}

// How a teardown request waits for busy(P) (section 3 of the contract).
enum class Wait {
    None,   // a now reason (the instance ends, shutdown) or the caller knows: torn down at once
    Hold,   // the canvas is hidden: busy(P) keeps the embed as it is (E2, no event)
    Park,   // any other request, a canvas going: busy(P) closes it for the mod and parks the view (E3)
};
// `label`: the reason for the log when it is not the event's (a mod's embedClose, its unload: no event is sent).
void teardownByHandle(CuEmbed handle, CuEmbedEvent reason, bool notify, bool reopenCubaseWindow, bool holdModel = true,
                      Wait wait = Wait::Park, const char* label = nullptr);
void reapDeferredAt(size_t idx, const char* how);
void reapDeferred();
void reapAllDeferred(const char* why);
void reapOnEnd(Embed* e, bool isSlot, int32 message);

// ---------------------------------------------------------------------------
// Lower Zone discovery from any Canvas (sub-tab strip child or popped-out native tab)
// ---------------------------------------------------------------------------
Canvas* topHostCanvas(Canvas* c) { return Canvas::topHost(c); }

bool resolveCanvasLowerZone(Canvas* c, cb::LowerZoneLayout& lz, double& chromeDip)
{
    lz = cb::LowerZoneLayout{};
    chromeDip = 0.0;
    if (!c || !canvasAlive(c) || !c->hwnd()) return false;
    Canvas* top = topHostCanvas(c);
    if (!top || !top->frame()) return false;
    if (!cb::findLowerZone(static_cast<IPlugView*>(top), top->frame(), lz)) return false;

    int32_t frL[4]{}, frU[4]{};
    cb::SizeConstraints scL{}, scU{};
    if (!cb::readViewMetrics(lz.lowerZone, frL, scL) || !cb::readViewMetrics(lz.uplugView, frU, scU))
        return false;
    double lowerH = (double)(frL[3] - frL[1]);
    double uplugH = (double)(frU[3] - frU[1]);
    double childTopDip = 0.0;
    if (c != top && c->hwnd() && top->hwnd()) {
        POINT pt{ 0, 0 };
        MapWindowPoints(c->hwnd(), top->hwnd(), &pt, 1);
        childTopDip = pt.y / (double)safeScale(top);
    }
    // The plug view's frame can lag Cubase's relayout (right after a window resize it was seen taller than the
    // zone that holds it, which read as no chrome at all and under-pushed the zone by the whole chrome). A frame
    // that does not fit in the zone is not a measurement: the last good strip height is used instead.
    // (The strip under the plug view is the zone's tab bar: about 37 DIP.)
    double& goodStripDip = g_goodStrip.try_emplace(lz.lowerZone, 37.0).first->second;
    double stripDip = lowerH - uplugH;
    bool plausible = stripDip >= 20.0 && stripDip <= 60.0;
    if (plausible) goodStripDip = stripDip;
    else stripDip = goodStripDip;
    chromeDip = std::max(0.0, stripDip + childTopDip);
    static double lastLoggedChrome = -1.0;
    if (std::fabs(chromeDip - lastLoggedChrome) > 0.5) {
        CU_LOGI("embed: zone chrome %.1f DIP (zone %.1f, plug view %.1f, canvas top %.1f)%s", chromeDip, lowerH, uplugH,
                childTopDip, plausible ? "" : " (plug view frame stale: last good strip height used)");
        lastLoggedChrome = chromeDip;
    }
    return true;
}

// ---------------------------------------------------------------------------
// COM objects: IPlugFrame and IDependent
// ---------------------------------------------------------------------------
class HostPlugFrame final : public IPlugFrame, public RefCounted {
public:
    explicit HostPlugFrame(Embed* owner) : owner_(owner) {}
    void detachOwner() { owner_ = nullptr; }

    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override
    {
        if (iidEq(iid, FUnknown_iid) || iidEq(iid, IPlugFrame_iid)) {
            addRef(); *obj = static_cast<IPlugFrame*>(this); return kResultOk;
        }
        *obj = nullptr; return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return addRefImpl(); }
    uint32 PLUGIN_API release() override { return releaseImpl(); }

    tresult PLUGIN_API resizeView(IPlugView* view, ViewRect* newSize) override
    {
        RefGuard pin(this);
        CbScope cb;   // out here, not in the body: a fault unwinding the body must not leave g_cbDepth raised
        tresult r = kResultFalse;
        sehResizeView(this, view, newSize, &r);
        return r;
    }

private:
    // A fault in the loader's part unwinds this frame: inResizeView must not stay set. Plain frame (no C++ objects):
    // the __finally also runs when the guard passed the fault on (near the stack end, runtime.h) and an outer handler
    // (the plug-in's, Cubase's) unwinds past it.
    static void sehResizeView(HostPlugFrame* self, IPlugView* view, ViewRect* newSize, tresult* r)
    {
        bool ok = false;
        __try { ok = self->guardedResizeView(view, newSize, r); }
        __finally {
            if (!ok) if (Embed* e = self->owner_) {
                e->inResizeView = false;
                e->inResizeNotify = false;
                e->resizeNotifyAgain = false;
            }
        }
    }
    bool guardedResizeView(IPlugView* view, ViewRect* newSize, tresult* r)
    {
        return callCore("embed resizeView", [&] { *r = resizeViewBody(view, newSize); });
    }

    tresult resizeViewBody(IPlugView* view, ViewRect* newSize)
    {
        Embed* e = owner_;
        if (!e || e->closing || !view || view != e->view || !newSize) return kResultFalse;
        if (e->inResizeView) return kResultFalse;

        int32_t nw = newSize->getWidth();
        int32_t nh = newSize->getHeight();
        if (nw <= 0 || nh <= 0 || nw > kMaxViewDim || nh > kMaxViewDim) return kResultFalse;

        // Before attached() (no host window yet at open; a reopen keeps its host window), only record the plug-in's
        // requested size: never call onSize() on an unattached IPlugView.
        if (!e->hostHwnd || !e->viewAttached) {
            e->plugW = nw;
            e->plugH = nh;
            return kResultOk;
        }

        // During host-driven embed::resize, avoid re-entrant onSize(); the outer call
        // synchronizes final dimensions. (During DPI setContentScaleFactor only
        // suppressResizeEvent is set so the plug-in still receives its required onSize().)
        if (e->inHostResize) {
            e->plugW = nw;
            e->plugH = nh;
            HWND hostHwnd = e->hostHwnd;
            SetWindowPos(hostHwnd, nullptr, 0, 0, nw, nh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            e = owner_;
            if (!e || e->closing) return kResultFalse;
            paintClipNow(e);
            e->lastHostW = nw;
            e->lastHostH = nh;
            return kResultOk;
        }

        e->inResizeView = true;
        const int32_t prevW = e->plugW, prevH = e->plugH;   // what the mod was told last

        ViewRect oldSize{};
        sehGetSize(view, &oldSize);
        e = owner_;
        if (!e || e->closing) return kResultFalse;

        // A plug-in that sizes itself to the room under its window (JUCE editors do, against the bottom of the
        // monitor's work area) ends exactly at that edge when it was short of room: where its window is now, or
        // where it was when it measured (it can have moved since: the zone push, the park). Checked before the host
        // takes the size: a cut that a reopen answers at once is covered with the plug-in's last picture first, and
        // the mod is not told the cut size (the card stays as it is until the new view is shown, see remeasureReopen).
        LONG edgeTop = 0;
        bool earlier = false;
        noteTop(e);
        bool atEdge = endsAtScreenEdge(e, nh, &edgeTop, &earlier);
        ULONGLONG now = GetTickCount64();
        bool events = !e->inOpening && !e->inHostResize && !e->suppressResizeEvent && e->onEvent;
        bool cut = atEdge && !e->canResize && !e->inReask;
        const char* coverNote = "";
        if (events && !e->parked) {
            noteOwnRequest(e, cut, now);
            if (cut && !e->holdResized && reopenAllowed(e)) {
                // Answered by a reopen (runDueRemeasure) in any case; at once under the cover when it may run now (or
                // soon) and there is a picture, else when its turn comes, the cut shown meanwhile.
                e->remeasureFromH = nh;
                bool covered = earliestReopen(e, now) <= now + kCoverHoldMaxMs && e->currentlyShown &&
                               coverUp(e, /*allowPrint=*/false);
                e = owner_;
                if (!e || e->closing) return kResultFalse;
                if (covered) {
                    e->holdResized = true;
                    e->heldW = prevW;
                    e->heldH = prevH;
                    e->remeasureDueMs = earliestReopen(e, now);
                    coverNote = " (covered with its last picture: reopened on the next tick, the mod is told when it is shown)";
                } else {
                    planReopen(e, now);
                    coverNote = " (reopened when its turn comes, the cut shown meanwhile)";
                }
            }
        }

        e->plugW = nw;
        e->plugH = nh;
        HWND hostHwnd = e->hostHwnd;
        SetWindowPos(hostHwnd, nullptr, 0, 0, nw, nh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        e = owner_;
        if (!e || e->closing) return kResultFalse;
        paintClipNow(e);
        e->lastHostW = nw;
        e->lastHostH = nh;

        ViewRect applyRc(0, 0, nw, nh);
        if (oldSize.getWidth() != nw || oldSize.getHeight() != nh || !e->inOpening) {
            sehOnSize(view, &applyRc);
            e = owner_;
            if (!e || e->closing) return kResultFalse;
        }

        ViewRect verify{};
        tresult gr = sehGetSize(view, &verify);
        e = owner_;
        if (!e || e->closing) return kResultFalse;
        {
            static ULONGLONG lastMs = 0;
            bool burst = now - lastMs < 250;   // a grip drag asks many times a second: INFO only for the first
            lastMs = now;
            bool differs = gr == kResultOk && (verify.getWidth() != nw || verify.getHeight() != nh);
            char where[256] = "";
            if (atEdge && earlier)
                snprintf(where, sizeof where, " (its window ended at the bottom edge of the screen when its top was at y=%ld, before it moved:"
                         " a plug-in that fits itself to the room under it may have cut its own layout)", (long)edgeTop);
            else if (atEdge)
                snprintf(where, sizeof where, " (its window ends at the bottom edge of the screen: a plug-in that fits itself to the room"
                         " under it may have cut its own layout)");
            char parkNote[80] = "";
            if (e->parked)
                snprintf(parkNote, sizeof parkNote, " (parked, %llu ms after the park began)", (unsigned long long)(now - e->parkedAtMs));
            char tops[96] = "";   // where its window was lately (screen y, newest first): the room it may have measured
            for (int i = 0, n = 0; i < e->topSeenN && n < (int)sizeof tops - 12; ++i)
                n += snprintf(tops + n, sizeof tops - n, "%s%ld", i ? "," : "; window tops ", (long)e->topSeen[i]);
            if (!burst || differs || atEdge || e->parked)
                CU_LOGI("embed: plug-in resizeView %p asked %dx%d px (was %dx%d): getSize rc=%d -> %dx%d px%s%s%s%s%s", (void*)e->handle,
                        (int)nw, (int)nh, (int)oldSize.getWidth(), (int)oldSize.getHeight(), (int)gr,
                        (int)verify.getWidth(), (int)verify.getHeight(),
                        differs ? " (plug-in answered a different size, adopted)" : "", where, parkNote, tops, coverNote);
            if (e->parked) {
                ++e->parkResizes;
                if (e->attachedAtMs)   // still inside attached(): the park end is set when it returns
                    e->unparkAtMs = std::min(e->attachedAtMs + kParkMaxMs, now + kParkSettleMs);
            }
        }

        if (gr == kResultOk && verify.getWidth() > 0 && verify.getHeight() > 0 &&
            verify.getWidth() <= kMaxViewDim && verify.getHeight() <= kMaxViewDim) {
            if (verify.getWidth() != nw || verify.getHeight() != nh) {
                int32_t vw = verify.getWidth();
                int32_t vh = verify.getHeight();
                e->plugW = vw;
                e->plugH = vh;
                if (e->hostHwnd) {
                    SetWindowPos(e->hostHwnd, nullptr, 0, 0, vw, vh,
                                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
                    e = owner_;
                    if (!e || e->closing) return kResultFalse;
                    paintClipNow(e);
                    e->lastHostW = vw;
                    e->lastHostH = vh;
                }
            }
        }

        e->inResizeView = false;

        if (events && !e->holdResized) {   // held: the mod is told once the reopen's view is shown
            if (e->inResizeNotify) {
                // Plug-in called resizeView again from inside the mod callback or batch repaint: let the outer
                // resizeView finish its current flush and pick up the final size cleanly on a follow-up pass.
                e->resizeNotifyAgain = true;
                return kResultOk;
            }
            CuEmbed handle = e->handle;
            CuEmbedEventFn fn = e->onEvent;
            void* user = e->user;
            std::string modOwner = e->owner;
            double tr0 = probeNowMs();
            int32_t finalW = e->plugW, finalH = e->plugH;
            for (int pass = 0; pass < 2; ++pass) {
                Embed* cur = findLive(handle);
                if (!cur) break;
                cur->inResizeNotify = true;
                cur->resizeNotifyAgain = false;
                CuEmbedInfo info = makeInfo(*cur);
                finalW = cur->plugW;
                finalH = cur->plugH;
                Canvas* batchCanvas = canvasAlive(cur->canvas) ? cur->canvas : nullptr;
                // Batch clip / panel moves and paint the canvas itself synchronously (UpdateWindow only sends WM_PAINT
                // to the WS_CLIPCHILDREN canvas, never into plug-in children) so the card / row border follows the
                // plug-in in the same frame instead of starving behind continuous corner-grip mouse moves.
                {
                    Canvas::LayoutBatchScope batch(batchCanvas, /*paintOnInvalidate=*/true);
                    callModEvent(modOwner, fn, user, handle, CU_EMBED_RESIZED, &info);
                }
                Embed* e2 = findLive(handle);
                if (!e2) break;
                if (!e2->resizeNotifyAgain) {
                    e2->inResizeNotify = false;
                    break;
                }
                if (pass == 1) {
                    e2->inResizeNotify = false;
                    e2->resizeNotifyAgain = false;
                    CU_LOGD("embed: resizeView %p re-entered more than once during notify; posting deferred CU_EMBED_RESIZED",
                            (void*)handle);
                    if (!e2->resizeNotifyPosted) {
                        e2->resizeNotifyPosted = true;
                        postToUi([handle] {
                            Embed* live = findLive(handle);
                            if (!live) return;
                            live->resizeNotifyPosted = false;
                            if (live->holdResized || !live->onEvent || live->inOpening ||
                                live->inHostResize || live->suppressResizeEvent)
                                return;
                            if (live->inResizeNotify) {
                                live->resizeNotifyAgain = true;
                                return;
                            }
                            live->inResizeNotify = true;
                            live->resizeNotifyAgain = false;
                            CuEmbedEventFn fn = live->onEvent;
                            void* user = live->user;
                            std::string modOwner = live->owner;
                            CuEmbedInfo fresh = makeInfo(*live);
                            Canvas* bc = canvasAlive(live->canvas) ? live->canvas : nullptr;
                            {
                                Canvas::LayoutBatchScope batch(bc, /*paintOnInvalidate=*/true);
                                callModEvent(modOwner, fn, user, handle, CU_EMBED_RESIZED, &fresh);
                            }
                            if (Embed* after = findLive(handle)) {
                                after->inResizeNotify = false;
                                if (after->resizeNotifyAgain) {
                                    after->resizeNotifyAgain = false;
                                    if (canvasAlive(after->canvas)) after->canvas->invalidate();
                                }
                            }
                        });
                    }
                }
            }
            double trMs = probeNowMs() - tr0;
            if (trMs >= 4.0) {
                CU_LOGD("perf embed resizeView %p -> %dx%d px: mod+flush=%.1fms",
                        (void*)handle, (int)finalW, (int)finalH, trMs);
            }
            if (Embed* e2 = findLive(handle); e2 && atEdge && !e2->canResize && !e2->inReask && !e2->remeasureDueMs) {
                e2->reaskPending = true;
                e2->reaskTries = 0;
                e2->reaskAtMs = GetTickCount64() + 200;
            }
        }
        return kResultOk;
    }

    Embed* owner_ = nullptr;
};

class LifeDependent final : public IDependent, public RefCounted {
public:
    LifeDependent(Embed* owner, bool isSlot) : owner_(owner), isSlot_(isSlot) {}
    void detachOwner() { owner_ = nullptr; }

    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override
    {
        if (iidEq(iid, FUnknown_iid) || iidEq(iid, IDependent_iid)) {
            addRef(); *obj = static_cast<IDependent*>(this); return kResultOk;
        }
        *obj = nullptr; return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return addRefImpl(); }
    uint32 PLUGIN_API release() override { return releaseImpl(); }

    void PLUGIN_API update(FUnknown*, int32 message) override
    {
        RefGuard pin(this);
        CbScope cb;
        Embed* e = owner_;
        if (!e) return;
        // Both APluginSlot (setFx) and VstCtrlInternalEffect (removeEffect: destroy, and unload while the
        // effect stays in its slot) broadcast 0x3EF BEFORE terminating IEditController.
        bool gone = (message == IDependent::kWillDestroy ||
                     message == IDependent::kDestroyed ||
                     message == cb::kMsgWillRemove);
        if (!gone) return;
        // The effect is ending (Cubase terminates its controller right after this message): the view cannot wait, also
        // when it is parked (E3) or the plug-in's code is on the stack (L1).
        if (e->deferred) { reapOnEnd(e, isSlot_, message); return; }
        if (e->closing) return;
        CU_LOGI("embed: synchronous teardown on %s message 0x%x (handle=%p)",
                isSlot_ ? "APluginSlot" : "Effect", (unsigned)message, (void*)e->handle);
        teardownByHandle(e->handle, CU_EMBED_CLOSED_INSERT_GONE, /*notify=*/true, /*reopen=*/false, /*holdModel=*/true, Wait::None);
    }

private:
    Embed* owner_ = nullptr;
    bool isSlot_ = false;
};

// ---------------------------------------------------------------------------
// Teardown implementation (strict VST3 order: vst3.md §4)
// ---------------------------------------------------------------------------
const char* reasonName(CuEmbedEvent r)
{
    switch (r) {
    case CU_EMBED_CLOSED_INSERT_GONE: return "INSERT_GONE";
    case CU_EMBED_CLOSED_CUBASE_EDITOR: return "CUBASE_EDITOR";
    case CU_EMBED_CLOSED_PROJECT_CHANGED: return "PROJECT_CHANGED";
    case CU_EMBED_CLOSED_CANVAS_HIDDEN: return "CANVAS_HIDDEN";
    case CU_EMBED_CLOSED_REPLACED: return "REPLACED";
    case CU_EMBED_CLOSED_SHUTDOWN: return "SHUTDOWN";
    default: return "?";
    }
}

// Tear down an embed that is out of the tables (E1 / E2 / E3, `state` for the log): removed() while hostHwnd is alive
// (only for a view that was attached) -> setFrame(nullptr) -> release() -> DestroyWindow(hostHwnd) -> DestroyWindow(clipHwnd)
// -> frame->release(); then both dependents are dropped (they stay attached until the view is released: an end message
// meanwhile finds their owner detached and does nothing) and the Embed is freed.
void destroyEmbedView(Embed* e, const char* state)
{
    CuEmbed handle = e->handle;
    e->closing = true;
    e->deferred = false;
    if (e->slotDep) e->slotDep->detachOwner();
    if (e->effDep) e->effDep->detachOwner();
    if (e->frame) e->frame->detachOwner();
    if (e->scaleSupport) {
        sehRelease(e->scaleSupport);
        e->scaleSupport = nullptr;
    }
    if (e->view) {
        if (e->viewAttached) {
            HWND host = e->hostHwnd;
            HWND parent = e->clipHwnd && IsWindow(e->clipHwnd) ? GetParent(e->clipHwnd) : nullptr;
            char pc[48] = "-";
            if (parent) GetClassNameA(parent, pc, (int)sizeof pc);
            CU_LOGI("embed: %p (%s) removed() with its host %p %s, clip parent %s %p", (void*)handle, state, (void*)host,
                    host && IsWindow(host) ? "alive" : "GONE (order broken)", pc, (void*)parent);
            sehRemoved(e->view);
        }
        sehSetFrame(e->view, nullptr);
        sehRelease(e->view);
        e->view = nullptr;
        e->viewAttached = false;
    }
    dropCover(e, /*keepPixels=*/false);
    if (e->hostHwnd) {
        SetWindowLongPtrW(e->hostHwnd, GWLP_USERDATA, 0);
        if (IsWindow(e->hostHwnd)) DestroyWindow(e->hostHwnd);
        e->hostHwnd = nullptr;
    }
    if (e->clipHwnd) {
        if (IsWindow(e->clipHwnd)) DestroyWindow(e->clipHwnd);
        e->clipHwnd = nullptr;
    }
    if (e->frame) {
        e->frame->release();
        e->frame = nullptr;
    }
    // Both objects are alive here (a dependent that has not fired means its object has not ended; inside the end message
    // the object is still there), so it is Cubase's own removeDependent(obj, dep): what was deferred for an object we were
    // the last dependent of is cancelled too, also on 0x3EF where the effect dies in the same setFx call.
    if (e->slotDep) {
        cb::dropDependent(e->slotDep, e->slot);
        e->slotDep = nullptr;
    }
    if (e->effDep) {
        cb::dropDependent(e->effDep, e->effect);
        e->effDep = nullptr;
    }
    if (e->announceOnGone) {
        CU_LOGI("embed: insert %p announced (CU_EVENT_INSERTS_CHANGED at the next refresh): an embedOpen of it was refused"
                " while the view %p (%s) held it", e->effect, (void*)handle, state);
        model::announceInsertsChanged();
    }
    delete e;
}

HWND ensurePark()
{
    if (g_park && IsWindow(g_park)) return g_park;
    ensureWindowClasses();
    g_park = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kParkClass, L"", WS_POPUP | WS_CLIPCHILDREN, 0, 0, 1, 1,
                             nullptr, nullptr, selfModule(), nullptr);
    if (g_park) CU_LOGI("embed: park window %p created (the parent of views closed for their mod while their plug-in is busy)", (void*)g_park);
    else CU_LOGE("embed: park window could not be created (err %lu)", GetLastError());
    return g_park;
}

// The E3 item of `handle` (nullptr: not in g_deferred).
Embed* findDeferred(CuEmbed handle)
{
    for (const Deferred& d : g_deferred)
        if (d.e->handle == handle) return d.e;
    return nullptr;
}

// Close for the mod (E1 / E2 -> E3): `e` is out of g_embeds already and its event snapshot taken. The frame refuses the
// plug-in's calls, the host window's focus calls stop, no pointer into the mod is kept, the clip goes into the park window
// (out of the canvas, the window and the mod's reach), both dependents stay attached and lead to the Deferred item.
// Entering E3 is atomic for re-entrancy (contract section 9 (2)): the item is in g_deferred, marked deferred, before any
// call that can run foreign code (the content-scale release, the hide, the reparent); an end message during them tears it
// down (reapOnEnd), an embedOpen of P during them sees it; after them it is looked up again. A clip that cannot be parked
// is torn down now (logged). Calls no mod. `label`: the reason for the log.
void parkEmbed(Embed* e, HWND root, bool reopenCubaseWindow, const char* label, const char* state, const char* why)
{
    CuEmbed handle = e->handle;
    if (e->frame) e->frame->detachOwner();
    e->onEvent = nullptr;
    e->user = nullptr;
    e->hiddenHold = false;
    e->canvas = nullptr;
    e->lowerZone = nullptr;
    e->parked = false;
    e->remeasureDueMs = 0;
    e->reaskPending = false;
    HWND clip = e->clipHwnd, host = e->hostHwnd;
    if (host && IsWindow(host)) SetWindowLongPtrW(host, GWLP_USERDATA, 0);
    e->deferred = true;
    g_deferred.push_back({ e, root, reopenCubaseWindow, e->insert, e->slot, e->effect, GetTickCount64() });
    auto gone = [&](const char* during) {
        if (findDeferred(handle)) return false;
        CU_LOGW("embed: %p (%s) was torn down during its %s into the park window (an end message or a reap ran inside it)",
                (void*)handle, state, during);
        return true;
    };
    if (e->scaleSupport) {
        IPlugViewContentScaleSupport* scale = e->scaleSupport;
        e->scaleSupport = nullptr;
        sehRelease(scale);
        if (gone("content-scale release")) return;
    }
    dropCover(e, /*keepPixels=*/false);
    if (clip && IsWindow(clip)) {
        ShowWindow(clip, SW_HIDE);
        if (gone("hide")) return;
    }
    bool parked = false;
    DWORD err = 0;
    HWND park = clip && IsWindow(clip) ? ensurePark() : nullptr;
    if (park) {
        // The park window goes where the clip is first: same monitor, so the plug-in's windows see no DPI change.
        RECT cr{};
        if (GetWindowRect(clip, &cr))
            SetWindowPos(park, nullptr, cr.left, cr.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        SetLastError(0);
        SetParent(clip, park);
        err = GetLastError();
        if (gone("reparent")) return;
        parked = IsWindow(clip) && GetParent(clip) == park;
    }
    if (!parked) {
        CU_LOGE("embed: %p could not be moved into the park window (err %lu): torn down now, under the plug-in's code (%s)",
                (void*)handle, err, why);
        for (size_t i = 0; i < g_deferred.size(); ++i)
            if (g_deferred[i].e == e) { reapDeferredAt(i, "it could not be parked"); break; }
        return;
    }
    CU_LOGI("embed: %p (%s) closed for the mod (reason %s), its view parked (E3, clip parent CubaysEmbedPark %p) until the"
            " plug-in's code is off the stack: %s", (void*)handle, state, label, (void*)park, why);
}

void teardownByHandle(CuEmbed handle, CuEmbedEvent reason, bool notify, bool reopenCubaseWindow, bool holdModel, Wait wait,
                      const char* label)
{
    auto it = g_embeds.find(handle);
    if (it == g_embeds.end()) return;
    Embed* e = it->second;
    if (e->closing) return;
    char why[320] = "";
    bool busy = false;
    if (wait != Wait::None) {
        busy = embedBusy(e, why, sizeof why);
        if (busy && wait == Wait::Hold && canvasAlive(e->canvas)) {
            // E2: a hidden canvas is a state, not a command: the embed stays as it is, the tick asks again.
            if (!e->hiddenHold) {
                e->hiddenHold = true;
                e->holdSinceMs = GetTickCount64();
                e->holdWarned = false;
                CU_LOGI("embed: %p held (E2) while its canvas is hidden: %s", (void*)handle, why);
            }
            return;
        }
    } else if (reason == CU_EMBED_CLOSED_INSERT_GONE || reason == CU_EMBED_CLOSED_SHUTDOWN) {
        busy = embedBusy(e, why, sizeof why);   // for the log only: the instance's end and shutdown do not wait (L1 / L2)
    }
    const char* state = e->hiddenHold ? "E2" : "E1";
    const char* lbl = label ? label : reasonName(reason);
    if (reason == CU_EMBED_CLOSED_INSERT_GONE) e->announceOnGone = false;   // the insert ends or moves: the model announces it
    e->closing = true;
    g_embeds.erase(it);
    HWND root = embedRoot(e);

    // Snapshot info and callback state before freeing `e`.
    CuEmbedInfo info = makeInfo(*e);
    info.visible = 0;
    CuEmbedEventFn fn = notify ? e->onEvent : nullptr;
    void* user = e->user;
    std::string modOwner = e->owner;
    void* effect = e->effect;
    CuInsert insertHandle = e->insert;
    bool effectMayReopen = reopenCubaseWindow && !notify && effect != nullptr;
    // The change is announced before it happens: until the next model refresh live calls on the insert, the callback's
    // included, must not act on it. tick() finds the change already made: nothing to hold back then.
    if (reason == CU_EMBED_CLOSED_INSERT_GONE && holdModel) model::insertEnding(insertHandle);

    if (busy && wait != Wait::None) {
        parkEmbed(e, root, effectMayReopen, lbl, state, why);
    } else {
        if (busy)
            CU_LOGW("embed: %p (%s) torn down now under the plug-in's code (reason %s: %s): %s", (void*)handle, state,
                    lbl, reason == CU_EMBED_CLOSED_SHUTDOWN ? "L2" : "L1", why);
        else
            CU_LOGI("embed: %p (%s) torn down (reason %s)%s%s", (void*)handle, state, lbl, *why ? ": " : "", why);
        destroyEmbedView(e, state);
    }

    if (fn) {
        callModEvent(modOwner, fn, user, handle, reason, &info);
    } else if (effectMayReopen && !busy) {
        if (model::slotOfInsert(insertHandle) != nullptr)
            cb::effectOpenEditor(effect);
        else
            CU_LOGW("embed: skipped reopening Cubase floating window for %p (insert no longer live)", effect);
    }
    if (g_embeds.empty()) dropInputHooks();   // the last one (the event may have opened another)
}

void teardownMatching(auto pred, CuEmbedEvent reason, bool notify, Wait wait = Wait::Park, const char* label = nullptr)
{
    std::vector<CuEmbed> targets;
    for (auto& [h, e] : g_embeds)
        if (e && !e->closing && pred(*e)) targets.push_back(h);
    for (CuEmbed h : targets) teardownByHandle(h, reason, notify, false, /*holdModel=*/true, wait, label);
}

// One E3 item out of the table and torn down (its slot's device changed, an embedOpen of P that is not busy, shutdown).
void reapDeferredAt(size_t idx, const char* how)
{
    Deferred d = g_deferred[idx];
    g_deferred.erase(g_deferred.begin() + (std::ptrdiff_t)idx);
    CU_LOGI("embed: deferred view %p torn down after %llu ms: %s", (void*)d.e->handle,
            (unsigned long long)(GetTickCount64() - d.sinceMs), how);
    destroyEmbedView(d.e, "E3");
}

// The instance of an E3 view ends (0x3EF / kWillDestroy / kDestroyed on its slot or effect): torn down here, inside the
// callback, before Cubase terminates the controller. No event (the handle is dead), no reopen.
void reapOnEnd(Embed* e, bool isSlot, int32 message)
{
    auto it = std::find_if(g_deferred.begin(), g_deferred.end(), [e](const Deferred& d) { return d.e == e; });
    if (it == g_deferred.end()) return;   // already being torn down
    Deferred d = *it;
    g_deferred.erase(it);
    e->announceOnGone = false;         // nothing after the instance's end (invariant 5): the model announces the change
    char why[320] = "";
    captureStack(g_stack);
    bool busy = pluginBusy(e->mods, d.root, g_stack, why, sizeof why);
    if (busy)
        CU_LOGW("embed: deferred view %p torn down on %s message 0x%x under the plug-in's code (L1), before Cubase terminates"
                " the controller (parked %llu ms): %s", (void*)e->handle, isSlot ? "APluginSlot" : "Effect", (unsigned)message,
                (unsigned long long)(GetTickCount64() - d.sinceMs), why);
    else
        CU_LOGI("embed: deferred view %p torn down on %s message 0x%x, before Cubase terminates the controller (parked %llu ms; %s)",
                (void*)e->handle, isSlot ? "APluginSlot" : "Effect", (unsigned)message,
                (unsigned long long)(GetTickCount64() - d.sinceMs), why);
    destroyEmbedView(e, "E3");
}

// Right before float window `root` is destroyed (W1 close, W2 end): its parked views (E3 items whose root was that window)
// are reaped when their plug-in is not busy, so the window's death does not destroy the plug-in's owned windows before its
// removed(). One whose plug-in is busy stays parked (its clip is in the park window, not in `root`). Runs foreign code
// (teardown): the table is looked at again from the start after each reap.
void reapParkedUnder(HWND root)
{
    if (!root || g_deferred.empty()) return;
    captureStack(g_stack);
    for (size_t i = 0; i < g_deferred.size();) {
        Deferred& d = g_deferred[i];
        char why[320] = "";
        if (d.root != root || pluginBusy(d.e->mods, d.root, g_stack, why, sizeof why)) { ++i; continue; }
        CU_LOGI("embed: window %p goes: its parked view %p is reaped first: %s", (void*)root, (void*)d.e->handle, why);
        reapDeferredAt(i, "its window goes, the plug-in is not busy");
        i = 0;
        captureStack(g_stack);         // foreign code ran: look again from the start
    }
}

// ---------------------------------------------------------------------------
// Lower Zone height management
// ---------------------------------------------------------------------------
double refreshChrome(HeightReq& r)
{
    cb::LowerZoneLayout freshLz{};
    double chrome = r.lastChromeDip;
    if (resolveCanvasLowerZone(r.canvas, freshLz, chrome)) r.lastChromeDip = chrome;
    return r.lastChromeDip;
}

// What one request asks of the Lower Zone height (not counting its own push when `withPush` is false).
double requestLower(HeightReq& r, double chrome, bool withPush)
{
    if (!r.flex) return r.dragSuppressed ? 0.0 : std::ceil((double)r.minCanvasH + chrome);
    double want = std::ceil((double)r.floorH + chrome);
    if (withPush && r.pushed) want = std::max(want, std::ceil((double)r.pushH + chrome));
    return want;
}

// A flex request lifts the zone only when its need does not fit in what the zone already has for other
// reasons: the user's height and the floors / pushes of the other requests. Called when the request is
// made or its need changes; the lift is ours and goes away with the request or when the user drags.
void evalPush(ZoneState& zs, HeightReq& r)
{
    double needL = std::ceil((double)r.needH + refreshChrome(r));
    double other = zs.baseLowerH;
    if (zs.restoredForSave) {   // the base is stale until the next recompute adopts the tab's own height
        int32_t frL[4]{};
        cb::SizeConstraints scL{};
        if (cb::readViewMetrics(zs.lz.lowerZone, frL, scL)) other = (double)(frL[3] - frL[1]);
    }
    for (int tok : zs.tokens) {
        if (tok == r.token) continue;
        auto oit = g_reqs.find(tok);
        if (oit == g_reqs.end()) continue;
        other = std::max(other, requestLower(oit->second, oit->second.lastChromeDip, /*withPush=*/true));
    }
    r.pushed = needL > other + 0.5;
    r.pushH = r.needH;
    CU_LOGI("embed: request %d %s (need %.1f floor %.1f canvas DIP = %.1f zone DIP; user %.1f, others %.1f zone DIP)",
            r.token, r.pushed ? "pushes the zone" : "fits, no push", r.needH, r.floorH, needL, zs.baseLowerH, other);
}

// Where the pointer is when the divider handler starts a drag: over one of our embeds, and how far from its
// bottom-right corner (a plug-in's grip lives there). A press meant for a grip that Cubase's divider takes
// instead shows up here.
std::string cursorVsEmbeds()
{
    POINT pt{};
    if (!GetCursorPos(&pt)) return "";
    for (auto& [h, e] : g_embeds) {
        RECT r{};
        if (!e || e->closing || !e->hostHwnd || !GetWindowRect(e->hostHwnd, &r)) continue;
        RECT c{};
        if (e->clipHwnd && GetWindowRect(e->clipHwnd, &c)) { r.left = std::max(r.left, c.left); r.top = std::max(r.top, c.top);
                                                             r.right = std::min(r.right, c.right); r.bottom = std::min(r.bottom, c.bottom); }
        if (PtInRect(&r, pt)) {
            char b[160];
            snprintf(b, sizeof b, "; pointer is over embed %p, %ld px left of and %ld px above its visible bottom-right corner",
                     (void*)h, r.right - pt.x, r.bottom - pt.y);
            return b;
        }
    }
    return "; pointer is not over an embed";
}

// A push was taken back (release, or a need that shrank): the other flex requests are evaluated again, so an embed
// that would now be cut keeps the zone at its need instead of letting it fall to the user's height (rule 6).
void reevalOthers(ZoneState& zs, int exceptToken)
{
    std::vector<int> toks = zs.tokens;
    for (int tok : toks) {
        if (tok == exceptToken) continue;
        if (auto rit = g_reqs.find(tok); rit != g_reqs.end() && rit->second.flex) evalPush(zs, rit->second);
    }
}

// The user dragged the divider (hkInnerMouseMove): that height is theirs now. Our pushes end; the floors still hold.
void adoptUserHeight(ZoneState& zs, double newH, bool down)
{
    zs.baseLowerH = newH;
    zs.lastAppliedLowerH = newH;
    zs.restoredForSave = false;
    int dropped = 0;
    for (int tok : zs.tokens) {
        auto rit = g_reqs.find(tok);
        if (rit == g_reqs.end()) continue;
        if (rit->second.flex) { if (rit->second.pushed) ++dropped; rit->second.pushed = false; }
        else rit->second.dragSuppressed = true;
    }
    ULONGLONG now = GetTickCount64();
    if (!zs.manualDragged || now - zs.lastDragLogMs > 200) {
        CU_LOGI("embed: manual divider drag -> new base height %.1f DIP (%d push(es) dropped)%s", newH, dropped,
                (down && !zs.manualDragged) || (down && !zs.dragging) ? cursorVsEmbeds().c_str() : "");
        zs.lastDragLogMs = now;
    }
    zs.manualDragged = true;
    if (down) zs.dragging = true;
}

void recomputeZone(void* lzKey, bool isRelease)
{
    auto zit = g_zones.find(lzKey);
    if (zit == g_zones.end()) return;
    ZoneState& zs = zit->second;
    if (zs.inManualDrag || zs.dragging) return;   // the user holds the divider; settled on release (tick)

    if (zs.tokens.empty()) {
        bool restore = !zs.restoredForSave;
        cb::LowerZoneLayout lz = zs.lz;
        double baseH = zs.baseLowerH;
        g_zones.erase(zit);
        if (restore) {
            int32_t frL[4]{};
            cb::SizeConstraints scL{};
            if (cb::readViewMetrics(lz.lowerZone, frL, scL)) {
                double curH = (double)(frL[3] - frL[1]);
                if (std::fabs(curH - baseH) > 0.5) {
                    double applied = 0;
                    cb::applyLowerZoneHeight(lz, baseH, &applied);
                    CU_LOGI("embed: zone height restored %.1f -> %.1f DIP (base %.1f)", curH, applied, baseH);
                }
            }
        }
        return;
    }

    int32_t frL[4]{};
    cb::SizeConstraints scL{};
    if (!cb::readViewMetrics(zs.lz.lowerZone, frL, scL)) return;
    double curH = (double)(frL[3] - frL[1]);

    if (zs.restoredForSave) {
        if (isRelease) return;   // do not clobber the tab Cubase just switched to
        zs.restoredForSave = false;
        zs.baseLowerH = curH;
        zs.lastAppliedLowerH = curH;
    }

    // Zone height = max(user's height, every floor, every push of ours; legacy requests count as a push).
    double wantLower = zs.baseLowerH;
    bool anyFlex = false;
    for (int tok : zs.tokens) {
        auto rit = g_reqs.find(tok);
        if (rit == g_reqs.end()) continue;
        HeightReq& r = rit->second;
        anyFlex = anyFlex || r.flex;
        wantLower = std::max(wantLower, requestLower(r, refreshChrome(r), /*withPush=*/true));
    }

    // Legacy rule: if the user dragged the divider shorter than the remaining (legacy) requests, closing
    // another request should not grow the zone upward. Flex requests keep their floors instead.
    if (isRelease && !anyFlex && wantLower > curH) wantLower = curH;

    if (std::fabs(wantLower - curH) > 0.5) {
        double applied = 0;
        if (cb::applyLowerZoneHeight(zs.lz, wantLower, &applied)) {
            // What we compare against later is what the frame really is after the relayout.
            int32_t frA[4]{};
            cb::SizeConstraints scA{};
            zs.lastAppliedLowerH = cb::readViewMetrics(zs.lz.lowerZone, frA, scA) ? (double)(frA[3] - frA[1]) : applied;
            CU_LOGI("embed: zone height %.1f -> %.1f DIP (want %.1f, user %.1f, reqs=%zu)",
                    curH, applied, wantLower, zs.baseLowerH, zs.tokens.size());
        }
    } else {
        zs.lastAppliedLowerH = curH;
    }
}

// Settles zones whose requests were released (see ZoneState::releasePending).
void flushPendingZones()
{
    std::vector<void*> keys;
    for (auto& [k, zs] : g_zones)
        if (zs.releasePending) keys.push_back(k);
    for (void* k : keys) {
        auto it = g_zones.find(k);
        if (it == g_zones.end() || !it->second.releasePending) continue;
        it->second.releasePending = false;
        recomputeZone(k, /*isRelease=*/true);
    }
}

// Safety net / drag end, run from tick(): a divider drag that has ended is settled here (floors bounce the
// zone back; the dragged height stays the user's). A height change Cubase made on its own is not the user's: the
// zone is set again from the user's height and the requests.
void tickZones()
{
    if (g_zones.empty()) return;
    flushPendingZones();
    bool down = (GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) & 0x8000) != 0;
    std::vector<void*> keys;
    for (auto& [k, zs] : g_zones) keys.push_back(k);
    for (void* k : keys) {
        auto it = g_zones.find(k);
        if (it == g_zones.end()) continue;
        ZoneState& zs = it->second;
        if (zs.inManualDrag) continue;
        if (zs.recomputePending && !down) {
            zs.recomputePending = false;
            recomputeZone(k, /*isRelease=*/false);
            if (g_zones.find(k) == g_zones.end()) continue;
        }
        if (zs.dragging) {
            if (down) continue;
            zs.dragging = false;
            CU_LOGI("embed: divider drag ended: user height %.1f DIP", zs.baseLowerH);
            recomputeZone(k, /*isRelease=*/false);
            continue;
        }
        if (zs.restoredForSave || zs.tokens.empty()) continue;
        int32_t frL[4]{};
        cb::SizeConstraints scL{};
        if (!cb::readViewMetrics(zs.lz.lowerZone, frL, scL)) continue;
        double curH = (double)(frL[3] - frL[1]);
        if (curH > 0.0 && std::fabs(curH - zs.lastAppliedLowerH) > 0.5) {
            // Only the divider makes a user height (hkInnerMouseMove). A change Cubase made on its own (the zone's
            // maximum falling or rising with the window, a relayout) must not turn our push into the user's height:
            // rule 6 could no longer take it back. The user's height and the requests stay; the zone is set again.
            cb::LowerZoneBounds b{};
            bool haveB = cb::readLowerZoneBounds(zs.lz, b);
            ULONGLONG nowMs = GetTickCount64();
            if (nowMs - zs.lastCubaseLogMs > 300)   // a window drag changes it many times a second
                CU_LOGI("embed: zone height %.1f -> %.1f DIP by Cubase, not the divider%s: user height %.1f and requests kept",
                        zs.lastAppliedLowerH, curH, haveB && curH >= b.maxLower - 1.0 ? " (its maximum)" : "", zs.baseLowerH);
            zs.lastCubaseLogMs = nowMs;
            zs.lastAppliedLowerH = curH;
            if (!down) recomputeZone(k, /*isRelease=*/false);
            else zs.recomputePending = true;   // the button is down: set again after the release
        }
    }
}

void releaseRequestsMatching(auto pred)
{
    std::vector<int> toks;
    for (auto& [tok, r] : g_reqs)
        if (pred(r)) toks.push_back(tok);
    for (int tok : toks) zoneHeightRelease(tok);
}

// ---------------------------------------------------------------------------
// Canvas lifecycle hooks (registered with Canvas::setEmbedHooks)
// ---------------------------------------------------------------------------
// `going`: the canvas is about to be destroyed (Canvas::removed, WM_DESTROY, a Lower Zone saved and leaving) and still
// exists: a view whose plug-in is busy is closed for the mod and parked (E3) now, out of the window. Otherwise it is only
// hidden: such a view is held as it is (E2).
void onCanvasHidden(Canvas* c, bool going)
{
    if (!c) return;
    topbar::onCanvasHidden(c);   // a Modulations drawer on it goes with it
    teardownMatching([c](const Embed& e) {
        return e.canvas == c || isDescendantCanvas(e.canvas, c);
    }, CU_EMBED_CLOSED_CANVAS_HIDDEN, /*notify=*/true, going ? Wait::Park : Wait::Hold);
    releaseRequestsMatching([c](const HeightReq& r) {
        return r.canvas == c || isDescendantCanvas(r.canvas, c);
    });
    // A hidden canvas can mean its Lower Zone is going away (project close): settle now, while the zone view is
    // still alive, not on the next tick.
    flushPendingZones();
}

void onCanvasDpiChanged(Canvas* c, float oldScale, float newScale)
{
    if (!c || newScale <= 0.1f) return;
    if (oldScale <= 0.1f) oldScale = 1.f;
    topbar::onCanvasDpiChanged(c);
    std::vector<CuEmbed> handles;
    for (auto& [h, e] : g_embeds)
        if (e && !e->closing && e->canvas == c) handles.push_back(h);

    for (CuEmbed h : handles) {
        Embed* e = findLive(h);
        if (!e) continue;
        // What the mod was told (makeInfo: the held size during a hold), in the old scale.
        float oldDipW = (e->holdResized ? e->heldW : e->plugW) / oldScale;
        float oldDipH = (e->holdResized ? e->heldH : e->plugH) / oldScale;
        if (e->holdResized && !e->reopenPark) {
            // The held size is in the old scale's pixels: the hold and the cover end here (the reopen stays due), the
            // mod is told the size in the new scale below.
            e->holdResized = false;
            dropCover(e, /*keepPixels=*/false);
            CU_LOGI("embed: %p shows its cut size meanwhile: the display scale changed", (void*)h);
        }

        e->suppressResizeEvent = true;
        if (e->scaleSupport) {
            IPlugViewContentScaleSupport* ss = e->scaleSupport;
            sehAddRef(ss);
            sehSetScale(ss, newScale);
            sehRelease(ss);
            e = findLive(h);
            if (!e) continue;
        }
        e->suppressResizeEvent = false;

        ViewRect vr{};
        tresult gr = sehGetSize(e->view, &vr);
        e = findLive(h);
        if (!e) continue;
        if (gr == kResultOk && vr.getWidth() > 0 && vr.getHeight() > 0 &&
            vr.getWidth() <= kMaxViewDim && vr.getHeight() <= kMaxViewDim) {
            e->plugW = vr.getWidth();
            e->plugH = vr.getHeight();
        }
        if (!applyWindowLayout(e, /*registered=*/true, /*force=*/true)) continue;
        e = findLive(h);
        if (!e) continue;

        CuEmbedInfo after = makeInfo(*e);
        if (e->onEvent && !e->holdResized && (std::fabs(after.width - oldDipW) > 0.5f ||
                           std::fabs(after.height - oldDipH) > 0.5f)) {
            CuEmbedEventFn fn = e->onEvent;
            void* user = e->user;
            std::string modOwner = e->owner;
            callModEvent(modOwner, fn, user, h, CU_EMBED_RESIZED, &after);
        }
    }
}

// ---------------------------------------------------------------------------
// Core inline hooks in Cubase 16
// ---------------------------------------------------------------------------
using OpenEditorWindowFn = void* (__fastcall*)(void* effect, const void* title, int32_t a3, int32_t a4, bool a5);
using HeightSaveFn       = void  (__fastcall*)(void* persistency, const void* tabName);
using InnerMouseMoveFn   = bool  (__fastcall*)(void* handler, const void* mouseEvent);

OpenEditorWindowFn g_origOpenEditorWindow = nullptr;
HeightSaveFn       g_origHeightSave = nullptr;
InnerMouseMoveFn   g_origInnerMouseMove = nullptr;

void* __fastcall hkOpenEditorWindow(void* effect, const void* title, int32_t a3, int32_t a4, bool a5)
{
    {
        // Who opens Cubase's floating editor, and is one of our embeds on that effect at the time.
        uintptr_t base = (uintptr_t)GetModuleHandleW(nullptr);
        uintptr_t ret = (uintptr_t)_ReturnAddress();
        bool embedded = false;
        for (auto& [h, e] : g_embeds)
            if (e && !e->closing && e->effect == effect) { embedded = true; break; }
        HMODULE callerMod = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)ret, &callerMod);
        if (callerMod == (HMODULE)base)
            CU_LOGI("embed: Cubase opens the floating editor of %p (caller Cubase+0x%llx, embed on it: %s)",
                    effect, (unsigned long long)(ret - base), embedded ? "yes" : "no");
        else
            CU_LOGI("embed: Cubase opens the floating editor of %p (caller outside Cubase.exe at %p, embed on it: %s)",
                    effect, (void*)ret, embedded ? "yes" : "no");
    }
    if (effect) {
        // Loop so a pathological onEvent(CU_EMBED_CLOSED_CUBASE_EDITOR) cannot re-open
        // an embed before Cubase opens its own floating window.
        for (int pass = 0; pass < 4; ++pass) {
            bool had = false;
            for (auto& [h, e] : g_embeds)
                if (e && !e->closing && e->effect == effect) { had = true; break; }
            if (!had) break;
            if (pass == 0)
                CU_LOGI("embed: Cubase opening floating editor for %p - detaching embedded GUI first", effect);
            else
                CU_LOGW("embed: mod re-opened embed during CU_EMBED_CLOSED_CUBASE_EDITOR; forcing silent teardown");
            teardownMatching([effect](const Embed& e) { return e.effect == effect; },
                             CU_EMBED_CLOSED_CUBASE_EDITOR, /*notify=*/pass == 0);
        }
        // A view of it that waits for the plug-in's code to leave the stack (E3, or parked just now): Cubase's window opens
        // beside it until then (L3: Cubase's callers are not known to take a null window).
        for (const Deferred& d : g_deferred)
            if (d.effect == effect) {
                CU_LOGW("embed: Cubase opens the floating editor of %p while our view of it is still parked (E3, %llu ms):"
                        " two views of one controller until the plug-in's code is off the stack (L3)", effect,
                        (unsigned long long)(GetTickCount64() - d.sinceMs));
                break;
            }
    }
    return g_origOpenEditorWindow(effect, title, a3, a4, a5);
}

// Runs under callCore: a loader fault in here must not leave g_inHeightSave set (no more restores before a save).
static void restoreZoneForSave(void* persistency)
{
    if (void* lz = cb::lowerZoneOfPersistency(persistency)) {
        // 1. Collect and pin all canvases belonging to this Lower Zone, then mark ALL
        //    of them leaving FIRST (Phase 1) before firing any teardown or visibility
        //    callbacks (Phase 2). This eliminates pointer-order races between host and
        //    child canvases and keeps Canvas* alive if callbacks call zoneTabUnregister().
        std::vector<Canvas*> zoneCanvases;
        auto addCanvas = [&](Canvas* c) {
            if (c && !c->isDying() &&
                std::find(zoneCanvases.begin(), zoneCanvases.end(), c) == zoneCanvases.end()) {
                c->addRef();
                zoneCanvases.push_back(c);
            }
        };
        for (Canvas* c : Canvas::all()) {
            cb::LowerZoneLayout clz{};
            double chrome = 0.0;
            if (resolveCanvasLowerZone(c, clz, chrome) && clz.lowerZone == lz) addCanvas(c);
        }
        for (auto& [h, e] : g_embeds)
            if (e && !e->closing && e->lowerZone == lz && canvasAlive(e->canvas)) addCanvas(e->canvas);
        for (auto& [tok, r] : g_reqs)
            if (r.lowerZone == lz && canvasAlive(r.canvas)) addCanvas(r.canvas);
        for (Canvas* c : zoneCanvases) c->markZoneLeaving(true);
        for (Canvas* c : zoneCanvases)
            if (canvasAlive(c)) c->notifyHiddenPinned(/*going=*/true);   // the zone is saved and goes: a busy plug-in's view is parked
        for (Canvas* c : zoneCanvases) c->release();

        // Safety net for any remaining embeds tied to this Lower Zone (the same "going" rule).
        teardownMatching([lz](const Embed& e) { return e.lowerZone == lz; },
                         CU_EMBED_CLOSED_CANVAS_HIDDEN, /*notify=*/true, Wait::Park);

        flushPendingZones();

        // 2. If any height boost still remains on this Lower Zone, restore to base
        //    BEFORE Cubase persists the rects into TabStorage.
        if (auto it = g_zones.find(lz); it != g_zones.end()) {
            ZoneState& zs = it->second;
            int32_t frL[4]{};
            cb::SizeConstraints scL{};
            if (cb::readViewMetrics(zs.lz.lowerZone, frL, scL)) {
                double curH = (double)(frL[3] - frL[1]);
                if (std::fabs(curH - zs.baseLowerH) > 0.5) {
                    double applied = 0;
                    cb::applyLowerZoneHeight(zs.lz, zs.baseLowerH, &applied);
                    zs.lastAppliedLowerH = applied;
                    CU_LOGI("embed: restored Lower Zone %.1f -> %.1f DIP before Cubase height save", curH, applied);
                }
            }
            zs.restoredForSave = true;
        }
    }
}

void __fastcall hkHeightSave(void* persistency, const void* tabName)
{
    if (!g_inHeightSave && persistency) {
        g_inHeightSave = true;
        callCore("Lower Zone height save", [&] { restoreZoneForSave(persistency); });
        g_inHeightSave = false;
    }
    g_origHeightSave(persistency, tabName);
}

bool __fastcall hkInnerMouseMove(void* handler, const void* mouseEvent)
{
    // InnerResizeHandler::mouseMove (0x381C640) runs resize (0x381C3F0) AND THEN calls
    // 0x35D6430 to update UINode.frame when outResult[0] != 0. Snapshot pre-drag heights
    // while dragging is active (+0x58), then compare post-relayout UINode.frame after original.
    std::vector<std::pair<void*, double>> watched;
    if (handler && !g_zones.empty() && cb::isResizeHandlerDragging(handler)) {
        if (void* container = cb::containerOfResizeHandler(handler)) {
            for (auto& [lzKey, zs] : g_zones) {
                if (zs.lz.content != container) continue;
                int32_t frL[4]{};
                cb::SizeConstraints scL{};
                if (cb::readViewMetrics(zs.lz.lowerZone, frL, scL)) {
                    zs.inManualDrag = true;
                    watched.push_back({ lzKey, (double)(frL[3] - frL[1]) });
                }
            }
        }
    }

    bool r = g_origInnerMouseMove(handler, mouseEvent);

    for (auto& [lzKey, prevH] : watched) {
        auto it = g_zones.find(lzKey);
        if (it == g_zones.end()) continue;
        ZoneState& zs = it->second;
        zs.inManualDrag = false;
        int32_t frL[4]{};
        cb::SizeConstraints scL{};
        if (cb::readViewMetrics(zs.lz.lowerZone, frL, scL)) {
            double newH = (double)(frL[3] - frL[1]);
            // The divider actually moved UINode.frame: that height is the user's. Our pushes end, the
            // floors still hold (settled when the button is released, see tickZones).
            if (newH > 0.0 && std::fabs(newH - prevH) > 0.5) adoptUserHeight(zs, newH, /*down=*/true);
        }
        if (zs.tokens.empty()) {
            g_zones.erase(it);
        }
    }
    return r;
}

} // namespace

// ---------------------------------------------------------------------------
// Lifecycle entry points
// ---------------------------------------------------------------------------
void start()
{
    if (g_started) return;
    g_started = true;
    g_reopenOff = GetFileAttributesW((dataDir() + L"\\embed-no-reopen.txt").c_str()) != INVALID_FILE_ATTRIBUTES;
    if (g_reopenOff) CU_LOGI("embed: reopen to re-measure is off (embed-no-reopen.txt)");
    g_busyPerRoot = GetFileAttributesW((dataDir() + L"\\embed-busy-per-root.txt").c_str()) != INVALID_FILE_ATTRIBUTES;
    if (g_busyPerRoot) CU_LOGW("embed: busy(P) is decided by the fallback for every embed (embed-busy-per-root.txt): a menu, or the plug-in's root window disabled");
    ensureWindowClasses();
    Canvas::setEmbedHooks(&onCanvasHidden, &onCanvasDpiChanged);
    Canvas::setLayoutBatchFlush(&flushLayoutBatch);
    childview::setEmbedCloser([](void* hwnd, int reason) { closeUnderWindow(hwnd, (CuEmbedEvent)reason); });
    childview::setParkedReaper([](void* hwnd) { reapParkedUnder(static_cast<HWND>(hwnd)); });

    bool hOpen = false, hSave = false, hMove = false;
    if (sym::trusted()) {
        if (uintptr_t a = sym::get("VstCtrlEffect::openEditorWindow"))
            hOpen = hooks::install(a, (void*)&hkOpenEditorWindow, (void**)&g_origOpenEditorWindow,
                                   "VstCtrlEffect::openEditorWindow");
        else CU_LOGW("embed: VstCtrlEffect::openEditorWindow unresolved");

        if (uintptr_t a = sym::get("LowerZoneHeightPersistency::save"))
            hSave = hooks::install(a, (void*)&hkHeightSave, (void**)&g_origHeightSave,
                                   "LowerZoneHeightPersistency::save");
        else CU_LOGW("embed: LowerZoneHeightPersistency::save unresolved");

        if (uintptr_t a = sym::get("InnerResizeHandler::mouseMove"))
            hMove = hooks::install(a, (void*)&hkInnerMouseMove, (void**)&g_origInnerMouseMove,
                                   "InnerResizeHandler::mouseMove");
        else CU_LOGW("embed: InnerResizeHandler::mouseMove unresolved");
    }

    bool detachable = cb::dependentsDetachable();   // the one probe: runs here, before startMods() builds any host table
    g_embedReady = sym::trusted() && hOpen &&
                   sym::get("VstCtrlEffect::closeEditorWindow") != 0 &&
                   sym::get("UDesktop::findWindowByController") != 0 &&
                   sym::get("gDesktop") != 0 &&
                   sym::off("FObject.vslot.addDependent") > 0 &&
                   detachable;   // each embed adds two listeners and must be able to drop them
    g_zoneHeightReady = sym::trusted() && hSave && hMove &&
                        sym::get("UView::setSizeConstraints") != 0 &&
                        sym::off("UContainer.vslot.relayout") > 0 &&
                        cb::lowerZoneVtableReady();
    if (!g_embedReady)
        CU_LOGW("embed: embedding API disabled (missing symbols or hooks%s)",
                sym::trusted() && !detachable ? ", or listeners cannot be detached" : "");
    if (!g_zoneHeightReady) CU_LOGW("embed: Lower Zone height API disabled (missing symbols or hooks)");
}

bool available() { return g_embedReady; }
bool zoneHeightAvailable() { return g_zoneHeightReady; }

void shutdown()
{
    teardownMatching([](const Embed&) { return true; }, CU_EMBED_CLOSED_SHUTDOWN, /*notify=*/true, Wait::None);
    reapAllDeferred("Cubase shuts down");
    releaseRequestsMatching([](const HeightReq&) { return true; });
    flushPendingZones();
}

// Mod unload / fault: a request like any other (busy(P): closed for the mod, parked, reaped later; E3 items are the
// core's and stay as they are).
void cleanupOwner(const std::string& owner)
{
    teardownMatching([&](const Embed& e) { return e.owner == owner; }, CU_EMBED_CLOSED_SHUTDOWN, /*notify=*/false, Wait::Park,
                     "the mod's unload or fault");
    releaseRequestsMatching([&](const HeightReq& r) { return r.owner == owner; });
    flushPendingZones();
}

void cleanupAll()
{
    Canvas::setEmbedHooks(nullptr, nullptr);
    Canvas::setLayoutBatchFlush(nullptr);
    teardownMatching([](const Embed&) { return true; }, CU_EMBED_CLOSED_SHUTDOWN, /*notify=*/false, Wait::None);
    reapAllDeferred("final cleanup");
    releaseRequestsMatching([](const HeightReq&) { return true; });
    flushPendingZones();
    g_zones.clear();
    g_goodStrip.clear();
    g_reqs.clear();
    dropInputHooks();
    if (g_park) {                      // after the last reap: no E3 clip is left in it
        if (IsWindow(g_park)) DestroyWindow(g_park);
        g_park = nullptr;
        CU_LOGI("embed: park window destroyed");
    }
    CU_LOGI("embed: cleanup done: %zu embed(s), %zu deferred, input hook %s", g_embeds.size(), g_deferred.size(),
            g_getMsgHook ? "STILL INSTALLED" : "removed");
}

void closeUnderWindow(void* hwnd, CuEmbedEvent reason)
{
    HWND root = static_cast<HWND>(hwnd);
    if (!root) return;
    teardownMatching([&](const Embed& e) {
        return e.canvas && canvasAlive(e.canvas) && e.canvas->hwnd() && (e.canvas->hwnd() == root || IsChild(root, e.canvas->hwnd()));
    }, reason, /*notify=*/true, reason == CU_EMBED_CLOSED_SHUTDOWN ? Wait::None : Wait::Park);   // the window waited for its own dialog only: a busy plug-in's view is parked
}

void onProjectChanged()
{
    // An embed in a window that waits for a dialog it owns (W2f) stays as it is: it gets the reason when the window really
    // closes (closeUnderWindow).
    teardownMatching([](const Embed& e) {
        return !(e.canvas && canvasAlive(e.canvas) && e.canvas->hwnd() && childview::windowCloseDeferred(e.canvas->hwnd()));
    }, CU_EMBED_CLOSED_PROJECT_CHANGED, /*notify=*/true);
    releaseRequestsMatching([](const HeightReq&) { return true; });
    flushPendingZones();
}

// ---------------------------------------------------------------------------
// Re-measure (Advanced and the like): a plug-in that cut itself to the room under its window (canResize=0, refuses the
// re-ask) measures again when its view is closed and created again in place, parked like at open (Delay BRIGADE comes
// back at its full size with its state). A one-pixel onSize nudge was tried and dropped: it sends a size the plug-in
// never accepted and BRIGADE ignores it. Emergency off: the file %APPDATA%\Cubays\embed-no-reopen.txt, read once at start.
// One step for the user: the card shows the plug-in's last picture (the cover) from before the cut until the new view
// is shown, and the mod hears the new size only then (one zone change). Every cut is answered from its request
// (checkSizeConstraint first: a plug-in that would take more room when asked gets the re-ask instead): at once under a
// cover taken from the screen, or, when the reopen has to wait (spacing, burst cap, no picture), when its turn comes,
// the cut seen meanwhile and then covered with what it shows. Bounded per embed by the reopens that did not help;
// spacing and the burst cap defer a reopen, they never drop it.
// ---------------------------------------------------------------------------
void notifyResizedIfChanged(CuEmbed handle, int32_t oldW, int32_t oldH)
{
    Embed* e = findLive(handle);
    if (!e || !e->onEvent || (e->plugW == oldW && e->plugH == oldH)) return;
    CuEmbedInfo info = makeInfo(*e);
    CuEmbedEventFn fn = e->onEvent;
    void* user = e->user;
    std::string modOwner = e->owner;
    callModEvent(modOwner, fn, user, handle, CU_EMBED_RESIZED, &info);
}


// The tick also runs inside a modal loop the plug-in (or Cubase) is in: its native menu, a dialog, a window move/size.
// A reopen or re-ask waits for those; this says why, or nullptr.
namespace {

const char* modalBusy(const Embed* e)
{
    GUITHREADINFO gi{ sizeof gi };
    if (GetGUIThreadInfo(GetCurrentThreadId(), &gi)) {
        if (gi.flags & GUI_INMOVESIZE) return "a window is being moved or sized";
        if (gi.hwndCapture) return "a window holds the mouse capture";
    }
    static char why[320];
    return embedBusy(e, why, sizeof why) ? why : nullptr;
}

// E3 items whose plug-in's code is off the stack are torn down (then Cubase's window if embedClose(.., 1) asked for it and
// the insert is live, then CU_EVENT_INSERTS_CHANGED if an embedOpen of it was refused meanwhile); one whose slot holds
// another device is torn down at once. Runs from the tick (inside a loop too: the stack says whether P is in it).
void reapDeferred()
{
    if (g_deferred.empty() || g_reaping) return;
    g_reaping = true;
    captureStack(g_stack);             // the stack below this frame does not change while it runs
    ULONGLONG now = GetTickCount64();
    for (size_t i = 0; i < g_deferred.size();) {
        Deferred& d = g_deferred[i];
        char why[320] = "";
        if (d.slot && cb::slotDevice(d.slot) != d.effect) {
            d.e->announceOnGone = false;   // the instance is gone: nothing more of it (invariant 5), the model announces the change
            reapDeferredAt(i, "its slot holds another device");
            i = 0;                     // foreign code ran: look again from the start
            continue;
        }
        if (pluginBusy(d.e->mods, d.root, g_stack, why, sizeof why)) {
            if (!d.waitLogged) {
                d.waitLogged = true;
                CU_LOGI("embed: deferred view %p waits: %s", (void*)d.e->handle, why);
            }
            if (!d.warned && now - d.sinceMs >= kWaitWarnMs) {
                d.warned = true;
                CU_LOGW("embed: deferred view %p has waited %llu ms for its plug-in's code to leave the stack: %s", (void*)d.e->handle,
                        (unsigned long long)(now - d.sinceMs), why);
            }
            ++i;
            continue;
        }
        Deferred item = d;
        g_deferred.erase(g_deferred.begin() + (std::ptrdiff_t)i);
        CU_LOGI("embed: deferred view %p reaped after %llu ms: %s", (void*)item.e->handle,
                (unsigned long long)(now - item.sinceMs), why);
        destroyEmbedView(item.e, "E3");
        if (item.reopenCubaseWindow) {
            if (model::slotOfInsert(item.insert) != nullptr) cb::effectOpenEditor(item.effect);
            else CU_LOGW("embed: skipped reopening Cubase floating window for %p (insert no longer live)", item.effect);
        }
        i = 0;
    }
    g_reaping = false;
}

// Shutdown: no waiting (L2: the loop's stack goes with the process).
void reapAllDeferred(const char* why)
{
    if (g_deferred.empty()) return;
    captureStack(g_stack);
    while (!g_deferred.empty()) {
        char busy[320] = "";
        Deferred& d = g_deferred.front();
        bool b = pluginBusy(d.e->mods, d.root, g_stack, busy, sizeof busy);
        if (b) CU_LOGW("embed: deferred view %p torn down under the plug-in's code (%s, L2): %s", (void*)d.e->handle, why, busy);
        reapDeferredAt(0, why);
    }
}

} // namespace

// The view is closed and created again on the same host window, parked at the top of the work area (as at open):
// removed() -> setFrame(nullptr) -> release(), then createView -> setContentScaleFactor -> setFrame -> getSize ->
// attached(). The handle, the mod's card and the clip / host windows stay; the cover shows the plug-in's last picture
// in the card meanwhile, and the mod is told the new size when the park ends (finishReopen). When it cannot come back
// the embed is closed: as gone when the insert moved or went (the mod embeds it again where it is now), else as if
// Cubase's window took it (the mod forgets it) and Cubase's own window is opened for it, so the plug-in does not just
// vanish.
void remeasureReopen(CuEmbed handle)
{
    Embed* e = findLive(handle);
    if (!e || !e->view || !e->hostHwnd || !e->clipHwnd || !e->frame) return;
    double t0 = probeNowMs();
    int32_t oldW = e->plugW, oldH = e->plugH;
    void* effect = e->effect;
    void* slot = e->slot;
    CuInsert insert = e->insert;
    auto insertMoved = [&] { return model::slotOfInsert(insert) != slot || cb::slotDevice(slot) != effect; };
    auto fail = [&](const char* why) {
        if (insertMoved()) {
            CU_LOGW("embed: reopen %p failed: %s; embed closed as gone (the insert moved or went)", (void*)handle, why);
            teardownByHandle(handle, CU_EMBED_CLOSED_INSERT_GONE, /*notify=*/true, /*reopen=*/false, /*holdModel=*/false, Wait::None);
            return;
        }
        CU_LOGW("embed: reopen %p failed: %s; embed closed, Cubase's window opened for it", (void*)handle, why);
        teardownByHandle(handle, CU_EMBED_CLOSED_CUBASE_EDITOR, /*notify=*/true, /*reopen=*/false);
        if (!insertMoved() && !cb::effectHasEditorWindow(effect)) cb::effectOpenEditor(effect);
    };
    e->remeasureDueMs = 0;
    e->reopensNoInput = e->inputSinceReopen ? 1 : e->reopensNoInput + 1;
    e->inputSinceReopen = false;
    e->noInputLogged = false;
    for (int i = kReopenBurstMax - 1; i > 0; --i) e->reopenRunsMs[i] = e->reopenRunsMs[i - 1];
    e->reopenRunsMs[0] = GetTickCount64();
    if (!e->holdResized) {             // the mod was told the cut size (the re-ask came first): held from here
        e->holdResized = true;
        e->heldW = oldW;
        e->heldH = oldH;
        e->remeasureFromH = oldH;
    }
    if (!e->coverHwnd) {
        coverUp(e, /*allowPrint=*/true);   // the cut view it shows now (not inside a plug-in's call here)
        if (!(e = findLive(handle))) return;
    }
    IPlugView* old = e->view;
    bool oldAttached = e->viewAttached;
    e->view = nullptr;                 // late calls of the old view into the frame are refused (view != e->view)
    e->viewAttached = false;
    if (e->scaleSupport) { sehRelease(e->scaleSupport); e->scaleSupport = nullptr; }
    setCoverPass(e, false);            // no live view under it from here until the new one is shown
    if (oldAttached) sehRemoved(old);  // while its host window is alive
    sehSetFrame(old, nullptr);
    sehRelease(old);
    if (!(e = findLive(handle))) return;
    e->parked = true;                  // hidden from here on: the card shows the cover until it is shown again
    e->reopenPark = true;
    e->parkedAtMs = GetTickCount64();
    e->attachedAtMs = 0;
    e->unparkAtMs = e->parkedAtMs + kParkMaxMs;
    e->parkResizes = 0;
    parkClip(e, /*registered=*/true);
    if (!(e = findLive(handle))) return;
    double tClosed = probeNowMs();

    if (insertMoved()) { fail("insert changed"); return; }
    if (cb::effectHasEditorWindow(effect)) { fail("Cubase's own window is open"); return; }
    auto* ec = static_cast<IEditController*>(cb::effectEditController(effect));
    if (!ec) { fail("no IEditController"); return; }
    e->ec = ec;
    IPlugView* v = sehCreateView(ec);
    if (!(e = findLive(handle))) { if (v) sehRelease(v); return; }
    if (!v) { fail("createView returned null"); return; }
    if (sehIsPlatformSupported(v) != kResultTrue) { sehRelease(v); fail("no HWND support"); return; }
    e->view = v;
    e->mods = modulesOf(v, ec);
    e->inOpening = true;
    IPlugViewContentScaleSupport* ss = nullptr;
    if (sehQueryScale(v, &ss) == kResultOk && ss) {
        e->scaleSupport = ss;
        sehSetScale(ss, safeScale(e->canvas));
    }
    sehSetFrame(v, e->frame);
    if (!(e = findLive(handle))) return;
    ViewRect vr{};
    if (sehGetSize(v, &vr) == kResultOk && vr.getWidth() > 0 && vr.getHeight() > 0 &&
        vr.getWidth() <= kMaxViewDim && vr.getHeight() <= kMaxViewDim) {
        e->plugW = vr.getWidth();
        e->plugH = vr.getHeight();
    }
    int32_t preW = e->plugW, preH = e->plugH;
    parkClip(e, /*registered=*/true);
    if (!(e = findLive(handle))) return;
    e->viewAttached = true;
    tresult ar = sehAttached(v, e->hostHwnd);
    if (!(e = findLive(handle))) return;
    if (ar != kResultOk) {
        // Never attached: no removed(). Released here, the embed closed without a view.
        e->inOpening = false;
        e->viewAttached = false;
        e->view = nullptr;
        if (e->scaleSupport) { sehRelease(e->scaleSupport); e->scaleSupport = nullptr; }
        sehSetFrame(v, nullptr);
        sehRelease(v);
        fail("attached() failed");
        return;
    }
    e->attachedAtMs = GetTickCount64();
    e->unparkAtMs = e->attachedAtMs + kParkMaxMs;
    if (insertMoved() || cb::effectHasEditorWindow(effect)) {
        e->inOpening = false;
        fail(insertMoved() ? "the insert changed during attached()" : "Cubase's window opened during attached()");
        return;
    }
    ViewRect post{};
    if (sehGetSize(e->view, &post) == kResultOk && post.getWidth() > 0 && post.getHeight() > 0 &&
        post.getWidth() <= kMaxViewDim && post.getHeight() <= kMaxViewDim) {
        e->plugW = post.getWidth();
        e->plugH = post.getHeight();
    }
    if (!(e = findLive(handle))) return;
    e->canResize = (sehCanResize(e->view) == kResultTrue);
    e->inOpening = false;
    applyWindowLayout(e, /*registered=*/true, /*force=*/true);
    if (!(e = findLive(handle))) return;
    noteTop(e);
    double t1 = probeNowMs();
    CU_LOGI("embed: reopen %p to re-measure: closed in %.1f ms, created and attached in %.1f ms (getSize before attach %dx%d,"
            " after %dx%d px; was %dx%d); shown at its place when the park ends%s", (void*)handle, tClosed - t0, t1 - tClosed,
            (int)preW, (int)preH, (int)e->plugW, (int)e->plugH, (int)oldW, (int)oldH,
            e->coverHwnd ? " (the card shows its last picture meanwhile)" : " (no cover: the card shows no plug-in meanwhile)");
}

// The park of a reopen ends: the mod is told the new size (its card and the zone change once) while the clip is still
// parked, then the clip is shown at its (new) place under the cover; the cover goes when that place has settled
// (settleCover). A reopen after which the plug-in is no taller did not help.
void finishReopen(CuEmbed handle)
{
    Embed* e = findLive(handle);
    if (!e) return;
    double t0 = probeNowMs();
    ULONGLONG now = GetTickCount64();
    e->holdResized = false;
    notifyResizedIfChanged(handle, e->heldW, e->heldH);
    if (!(e = findLive(handle))) return;
    e->parked = false;
    bool wasHidden = !IsWindowVisible(e->clipHwnd);
    if (!applyWindowLayout(e, /*registered=*/true, /*force=*/true) || !(e = findLive(handle))) return;
    RECT cr{}, hr{};
    GetWindowRect(e->clipHwnd, &cr);
    GetWindowRect(e->hostHwnd, &hr);
    bool helped = e->plugH > e->remeasureFromH + 1;
    if (!helped) ++e->remeasureFails;
    e->revealedAtMs = now;
    e->otherSinceReveal = false;
    e->revealCounted = !helped;
    e->coverSettle = e->coverHwnd != nullptr;
    e->settleRect = cr;
    setCoverPass(e, true);
    CU_LOGI("embed: reopen %p shown at its place: %dx%d px (was cut to %d high: %s%s), %llu ms after the plug-in's cut request;"
            " parked %llu ms; clip [%ld,%ld %ldx%ld] (hidden until now: %d), plug-in at [%ld,%ld]; %.1f ms with the mod's relayout%s",
            (void*)handle, (int)e->plugW, (int)e->plugH, (int)e->remeasureFromH, helped ? "helped" : "did not help",
            helped ? "" : (e->remeasureFails >= kReopenFailMax ? ", no more reopens" : ""),
            (unsigned long long)(now - e->clampAtMs), (unsigned long long)(now - e->parkedAtMs), cr.left, cr.top,
            cr.right - cr.left, cr.bottom - cr.top, wasHidden ? 1 : 0, hr.left, hr.top, probeNowMs() - t0,
            e->coverSettle ? "; the cover stays until its place has settled" : " (no cover)");
}

// After a reopen's view was shown: Cubase moves the zone's windows for the new size a little later (seen one frame
// after our relayout). The cover goes on the first tick at which the clip did not move since the last look (at most
// kSettleMaxMs after it was shown), hidden without a repaint of what it covered, so its picture stays until the plug-in
// has painted over it (painted at once here).
void settleCover(CuEmbed handle)
{
    Embed* e = findLive(handle);
    if (!e || !e->coverSettle) return;
    ULONGLONG now = GetTickCount64();
    RECT cr{};
    GetWindowRect(e->clipHwnd, &cr);
    bool moved = !EqualRect(&cr, &e->settleRect);
    e->settleRect = cr;
    if (moved && now - e->revealedAtMs < kSettleMaxMs) return;
    e->coverSettle = false;
    if (!e->coverHwnd) return;
    if (!canvasAlive(e->canvas)) { dropCover(e, /*keepPixels=*/false); return; }
    RECT coverR{};
    GetWindowRect(e->coverHwnd, &coverR);
    MapWindowPoints(nullptr, e->canvas->hwnd(), reinterpret_cast<POINT*>(&coverR), 2);
    ULONGLONG coverMs = now - e->coverAtMs;
    double t0 = probeNowMs();
    dropCover(e, /*keepPixels=*/true);
    HWND clip = e->clipHwnd, canvasHwnd = e->canvas->hwnd();
    if (IsWindow(canvasHwnd)) RedrawWindow(canvasHwnd, &coverR, nullptr, RDW_INVALIDATE);   // outside the clip only
    if (IsWindow(clip)) RedrawWindow(clip, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    if (!(e = findLive(handle))) return;
    CU_LOGI("embed: reopen %p done: cover taken away %llu ms after the plug-in's cut request (up %llu ms, %llu ms after the new"
            " view was shown%s); plug-in painted in %.1f ms; clip [%ld,%ld %ldx%ld]", (void*)handle,
            (unsigned long long)(now - e->clampAtMs), (unsigned long long)coverMs, (unsigned long long)(now - e->revealedAtMs),
            moved ? ", its place still moving: given up waiting" : "", probeNowMs() - t0, cr.left, cr.top, cr.right - cr.left,
            cr.bottom - cr.top);
}

// Reopens (if not switched off) an embed whose plug-in cut itself and refused to take more room. Bounded per embed:
// after kReopenFailMax reopens that did not help none is tried. Spaced (kReopenGapMs after the last one was shown) and
// at most kReopenBurstMax in kReopenBurstMs: a cut that comes sooner waits for its turn (tick runs it), it is never
// dropped for that; a request of the plug-in's own that is not cut drops it (noteOwnRequest).
void requestRemeasure(CuEmbed handle)
{
    Embed* e = findLive(handle);
    if (!e || g_reopenOff) return;
    if (e->remeasureFails >= kReopenFailMax) {
        if (!e->remeasureGaveUp)
            CU_LOGI("embed: reopen %p not tried: %d reopens did not help", (void*)handle, e->remeasureFails);
        e->remeasureGaveUp = true;
        return;
    }
    if (!reopenAllowed(e)) return;
    ULONGLONG now = GetTickCount64();
    if (earliestReopen(e, now) > now) { planReopen(e, now); return; }
    remeasureReopen(handle);
}

// The mod is told the cut size after all (the reopen has to wait): the cover goes, the reopen stays due.
void releaseHold(CuEmbed handle, const char* why)
{
    Embed* e = findLive(handle);
    if (!e || !e->holdResized || e->reopenPark) return;
    e->holdResized = false;
    dropCover(e, /*keepPixels=*/false);
    CU_LOGI("embed: %p shows its cut size meanwhile: %s", (void*)handle, why);
    notifyResizedIfChanged(handle, e->heldW, e->heldH);
}

// Would the plug-in take more room when asked (checkSizeConstraint only: nothing goes to onSize)? Such a plug-in gets
// the re-ask (reaskForRoom) instead of a reopen.
bool takesMoreRoom(CuEmbed handle)
{
    Embed* e = findLive(handle);
    if (!e || !e->view || !e->hostHwnd) return false;
    HMONITOR mon = MonitorFromWindow(e->hostHwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof mi };
    if (!mon || !GetMonitorInfoW(mon, &mi)) return false;
    int32_t oh = e->plugH;
    int32_t room = std::min<int32_t>(kMaxViewDim, mi.rcWork.bottom - mi.rcWork.top);
    if (room <= oh + 1) return false;
    ViewRect rc(0, 0, e->plugW, room);
    e->inReask = true;
    e->inHostResize = true;
    tresult cr = sehCheckSize(e->view, &rc);
    if (!(e = findLive(handle))) return false;
    e->inHostResize = false;
    e->inReask = false;
    bool more = (cr == kResultOk || cr == kNotImplemented) && rc.getWidth() > 0 && rc.getHeight() > oh + 1 &&
                rc.getWidth() <= kMaxViewDim && rc.getHeight() <= kMaxViewDim;
    CU_LOGI("embed: %p asked whether it takes %dx%d px: answers %dx%d (rc=%d): %s", (void*)handle, (int)e->plugW, (int)room,
            (int)rc.getWidth(), (int)rc.getHeight(), (int)cr, more ? "it does, re-asked after the push" : "it does not, reopened");
    return more;
}

// A reopen that is due (requestRemeasure, or a cut held under the cover). Not while a modal loop or a press is under
// way: tried again shortly, and a cut held under the cover waits kCoverHoldMaxMs at most before the mod is told it.
void runDueRemeasure(CuEmbed handle)
{
    Embed* e = findLive(handle);
    if (!e || !e->remeasureDueMs) return;
    ULONGLONG now = GetTickCount64();
    const char* why = modalBusy(e);
    if (!why && (GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) & 0x8000))
        why = "the mouse button is down";
    if (why) {
        if (now - e->waitLogMs > 1000) CU_LOGI("embed: reopen %p waits: %s", (void*)handle, why);
        e->waitLogMs = now;
        e->remeasureDueMs = now + 100;
        if (e->holdResized && now - e->clampAtMs > kCoverHoldMaxMs) releaseHold(handle, why);
        return;
    }
    if (takesMoreRoom(handle)) {
        if (!(e = findLive(handle))) return;
        e->remeasureDueMs = 0;
        releaseHold(handle, "the plug-in takes more room when asked");
        if ((e = findLive(handle)) != nullptr) { e->reaskPending = true; e->reaskTries = 0; e->reaskAtMs = GetTickCount64() + 200; }
        return;
    }
    if (!(e = findLive(handle))) return;
    e->remeasureDueMs = 0;
    remeasureReopen(handle);
}

// A plug-in that sizes itself against the bottom edge of its screen (see resizeView) was short of room when it
// asked. Once the zone has given it room (its window moved up), ask it as the host does for any size:
// checkSizeConstraint with the height up to that edge, and only what it accepts goes to onSize. A plug-in that
// answers its current size is left alone. The mod gets a RESIZED marked hostInitiated (not the user's size).
// Returns kReaskLater when the push has not landed yet (the caller tries once more later), kReaskWait while a modal
// loop is running (tried again later without counting a try), else kReaskDone.
enum { kReaskDone, kReaskLater, kReaskWait };
int reaskForRoom(CuEmbed handle)
{
    Embed* e = findLive(handle);
    if (!e || e->closing || !e->hostHwnd || e->canResize || !e->view) return kReaskDone;
    if (const char* why = modalBusy(e)) {
        ULONGLONG now = GetTickCount64();
        if (now - e->waitLogMs > 1000) CU_LOGI("embed: re-ask %p waits: %s", (void*)handle, why);
        e->waitLogMs = now;
        return kReaskWait;
    }
    if (e->parked) return kReaskLater;   // not at its place yet: later
    if (GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) & 0x8000) return kReaskWait;   // under the mouse: later
    RECT hr{};
    if (!GetWindowRect(e->hostHwnd, &hr)) return kReaskDone;
    HMONITOR mon = MonitorFromWindow(e->hostHwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof mi };
    if (!mon || !GetMonitorInfoW(mon, &mi)) return kReaskDone;
    int32_t extra = mi.rcWork.bottom - hr.bottom;
    if (extra < 16 || e->plugH + extra > kMaxViewDim) return kReaskLater;

    int32_t oh = e->plugH;
    ViewRect rc(0, 0, e->plugW, oh + extra);
    e->inReask = true;
    e->inHostResize = true;
    tresult cr = sehCheckSize(e->view, &rc);
    e = findLive(handle);
    if (!e) return kReaskDone;
    int32_t nw = rc.getWidth(), nh = rc.getHeight();
    bool accepted = (cr == kResultOk || cr == kNotImplemented) && nw > 0 && nh > oh + 1 && nw <= kMaxViewDim && nh <= kMaxViewDim;
    if (!accepted) {
        e->inHostResize = false;
        e->inReask = false;
        CU_LOGI("embed: re-ask %p: room for %d px more, the plug-in answers %dx%d px (rc=%d): left as it is", (void*)handle,
                (int)extra, (int)nw, (int)nh, (int)cr);
        requestRemeasure(handle);
        return kReaskDone;
    }
    e->plugW = nw;
    e->plugH = nh;
    SetWindowPos(e->hostHwnd, nullptr, 0, 0, nw, nh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    e = findLive(handle);
    if (!e) return kReaskDone;
    e->lastHostW = nw;
    e->lastHostH = nh;
    ViewRect applyRc(0, 0, nw, nh);
    tresult r = sehOnSize(e->view, &applyRc);
    e = findLive(handle);
    if (!e) return kReaskDone;
    ViewRect after{};
    tresult gr = sehGetSize(e->view, &after);
    e = findLive(handle);
    if (!e) return kReaskDone;
    if (gr == kResultOk && after.getWidth() > 0 && after.getHeight() > 0 &&
        after.getWidth() <= kMaxViewDim && after.getHeight() <= kMaxViewDim) {
        e->plugW = after.getWidth();
        e->plugH = after.getHeight();
        SetWindowPos(e->hostHwnd, nullptr, 0, 0, e->plugW, e->plugH, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        e = findLive(handle);
        if (!e) return kReaskDone;
        e->lastHostW = e->plugW;
        e->lastHostH = e->plugH;
    }
    e->inHostResize = false;
    CU_LOGI("embed: re-ask %p: room %d px, the plug-in accepts %dx%d px (was %d high), onSize rc=%d, getSize rc=%d -> %dx%d px",
            (void*)handle, (int)extra, (int)nw, (int)nh, (int)oh, (int)r, (int)gr, (int)e->plugW, (int)e->plugH);
    if (e->onEvent) {
        CuEmbedInfo info = makeInfo(*e, /*hostInitiated=*/true);
        CuEmbedEventFn fn = e->onEvent;
        void* user = e->user;
        std::string modOwner = e->owner;
        callModEvent(modOwner, fn, user, handle, CU_EMBED_RESIZED, &info);
    }
    if (Embed* e3 = findLive(handle)) e3->inReask = false;
    return kReaskDone;
}

// A handle's tick work runs in its own guarded frame (callCore, runtime.h): it takes a fault in core code only, and the
// flags the work sets (inOpening / inHostResize / inReask) are cleared, as resize() does. A fault inside Cubase or
// plug-in code is passed on as before (callCore takes it only when nothing but system and core code lies between the
// fault and the guard). Left set the flags would swallow the plug-in's size events (and, with the next tick, hold the
// cut / re-ask logic off) for good.
template <class F>
bool guardedHandleWork(CuEmbed handle, const char* what, F&& fn)
{
    if (callCore(what, std::forward<F>(fn))) return true;
    if (Embed* e = findLive(handle)) { e->inOpening = false; e->inHostResize = false; e->inReask = false; }
    return false;
}

void tick()
{
    // E3 views whose plug-in's code left the stack; then the safety net: a slot swap, a hidden canvas (E2 is decided here
    // again: busy(P) ended -> torn down), a dead canvas (it should have been parked or torn down when it went).
    reapDeferred();
    struct Bad { CuEmbed h; CuEmbedEvent ev; Wait wait; };
    std::vector<Bad> bad;
    ULONGLONG holdNow = GetTickCount64();
    for (auto& [h, e] : g_embeds) {
        if (!e || e->closing) continue;
        if (!canvasAlive(e->canvas)) {
            CU_LOGE("embed: %p (%s) found with its canvas gone (invariant 3 broken): torn down now", (void*)h, e->hiddenHold ? "E2" : "E1");
            bad.push_back({ h, CU_EMBED_CLOSED_CANVAS_HIDDEN, Wait::None });
        } else if (e->slot && cb::slotDevice(e->slot) != e->effect) {
            bad.push_back({ h, CU_EMBED_CLOSED_INSERT_GONE, Wait::None });
        } else if (!e->canvas->visible()) {
            bad.push_back({ h, CU_EMBED_CLOSED_CANVAS_HIDDEN, Wait::Hold });
            if (e->hiddenHold && !e->holdWarned && holdNow - e->holdSinceMs >= kWaitWarnMs) {
                e->holdWarned = true;
                CU_LOGW("embed: %p has been held (E2, canvas hidden) for %llu ms: it waits for its plug-in's code to leave the stack",
                        (void*)h, (unsigned long long)(holdNow - e->holdSinceMs));
            }
        } else if (e->hiddenHold) {
            e->hiddenHold = false;     // the canvas is back before the loop ended: the embed was never closed
            CU_LOGI("embed: %p kept (E2 -> E1), its canvas is visible again after %llu ms", (void*)h,
                    (unsigned long long)(holdNow - e->holdSinceMs));
        }
    }
    for (const Bad& b : bad)
        teardownByHandle(b.h, b.ev, /*notify=*/true, false, /*holdModel=*/false, b.wait);

    // Prune height requests whose canvas died or became hidden without firing onCanvasHidden.
    releaseRequestsMatching([](const HeightReq& r) { return !canvasAlive(r.canvas) || !r.canvas->visible(); });

    tickZones();

    // Parked embeds (see parkClip) whose plug-in has settled are shown at their place; every live host's screen top is
    // sampled for the edge-clamp detection (endsAtScreenEdge).
    std::vector<CuEmbed> due;
    ULONGLONG tnow = GetTickCount64();
    std::vector<CuEmbed> drifted;
    for (auto& [h, e] : g_embeds) {
        if (!e || e->closing) continue;
        if (e->parked && tnow >= e->unparkAtMs) due.push_back(h);
        else if (e->parked) drifted.push_back(h);   // the canvas may have moved it: back to the park position
        else noteTop(e);
    }
    for (CuEmbed h : drifted)
        if (Embed* e = findLive(h); e && e->parked) applyWindowLayout(e, /*registered=*/true);
    // Covers of reopens shown on an earlier tick (see settleCover); before this tick's own park ends.
    std::vector<CuEmbed> settling;
    for (auto& [h, e] : g_embeds)
        if (e && !e->closing && e->coverSettle) settling.push_back(h);
    for (CuEmbed h : settling) settleCover(h);
    for (CuEmbed h : due) {
        Embed* e = findLive(h);
        if (!e || !e->parked) continue;
        if (e->reopenPark) {
            e->reopenPark = false;
            guardedHandleWork(h, "embed reopen finish", [&] { finishReopen(h); });
            continue;
        }
        e->parked = false;
        bool wasHidden = !IsWindowVisible(e->clipHwnd);
        if (!applyWindowLayout(e, /*registered=*/true, /*force=*/true)) continue;
        if ((e = findLive(h)) == nullptr) continue;
        RECT cr{}, hr{};
        GetWindowRect(e->clipHwnd, &cr);
        GetWindowRect(e->hostHwnd, &hr);
        CU_LOGI("embed: %p shown at its place after %llu ms parked (hidden until now: %d; %d request(s) from the plug-in meanwhile;"
                " %dx%d px; clip [%ld,%ld %ldx%ld] visible=%d, plug-in at [%ld,%ld])", (void*)h, (unsigned long long)(tnow - e->parkedAtMs),
                wasHidden ? 1 : 0, e->parkResizes, (int)e->plugW, (int)e->plugH, cr.left, cr.top, cr.right - cr.left,
                cr.bottom - cr.top, IsWindowVisible(e->clipHwnd) ? 1 : 0, hr.left, hr.top);
    }

    // Plug-ins asked to size again (see reaskForRoom), after the safety checks above; collected first, the call can
    // change the table. If the push has not landed (or the button is down) it is tried again, twice at most.
    std::vector<CuEmbed> asks;
    ULONGLONG now = GetTickCount64();
    for (auto& [h, e] : g_embeds)
        if (e && !e->closing && e->reaskPending && now >= e->reaskAtMs) { e->reaskPending = false; asks.push_back(h); }
    for (CuEmbed h : asks) {
        int r = kReaskDone;
        guardedHandleWork(h, "embed re-ask", [&] { r = reaskForRoom(h); });
        if (r == kReaskDone) continue;
        Embed* e = findLive(h);
        if (e && r == kReaskWait) {
            e->reaskPending = true;
            e->reaskAtMs = GetTickCount64() + 300;
            continue;
        }
        if (e && ++e->reaskTries <= 2) {
            e->reaskPending = true;
            e->reaskAtMs = GetTickCount64() + 400;
        } else if (e) {
            CU_LOGI("embed: re-ask %p given up: no room under the plug-in's window", (void*)h);
        }
    }

    // Reopens that are due (requestRemeasure, or a cut held under the cover), after the re-asks; and a cover that has
    // nothing to wait for any more, or stayed too long, goes (the mod is told what the plug-in has now).
    std::vector<CuEmbed> reopens, stale;
    now = GetTickCount64();
    for (auto& [h, e] : g_embeds) {
        if (!e || e->closing || e->parked) continue;
        if (e->remeasureDueMs && now >= e->remeasureDueMs) reopens.push_back(h);
        else if (e->coverHwnd && ((!e->remeasureDueMs && !e->reopenPark && !e->coverSettle) || now - e->coverAtMs > kCoverMaxMs))
            stale.push_back(h);
    }
    for (CuEmbed h : reopens) guardedHandleWork(h, "embed reopen", [&] { runDueRemeasure(h); });
    for (CuEmbed h : stale) {
        Embed* e = findLive(h);
        if (!e || !e->coverHwnd || e->parked) continue;
        CU_LOGW("embed: %p cover taken away after %llu ms (no reopen under way)", (void*)h, (unsigned long long)(now - e->coverAtMs));
        e->remeasureDueMs = 0;
        e->coverSettle = false;
        if (e->holdResized) releaseHold(h, "the cover stayed too long");
        if ((e = findLive(h)) != nullptr) dropCover(e, /*keepPixels=*/false);
    }
}

// ---------------------------------------------------------------------------
// Public API (wired into CuHost in api.cpp)
// ---------------------------------------------------------------------------
// *opening: the Embed while it is not registered yet (open() abandons it after a fault).
static CuEmbed openBody(const std::string& owner, CuCanvas canvasHandle, CuInsert insert,
                        const CuEmbedDesc* desc, CuEmbedInfo* outInfo, Embed** opening)
{
    if (!onUiThread() || !g_embedReady) return nullptr;
    if (desc && (!isFiniteRect(desc->viewport) || !std::isfinite(desc->scrollX) || !std::isfinite(desc->scrollY)))
        return nullptr;

    auto* canvas = reinterpret_cast<Canvas*>(canvasHandle);
    if (!canvas || !canvasAlive(canvas) || !canvas->visible()) {
        CU_LOGW("[%s] embedOpen: canvas invalid or hidden", owner.c_str());
        return nullptr;
    }

    void* slot = nullptr;
    void* effect = nullptr;
    if (!model::resolveInsert(insert, &slot, &effect)) {
        CU_LOGW("[%s] embedOpen: invalid/stale insert %p", owner.c_str(), (void*)insert);
        return nullptr;
    }

    auto* ec = static_cast<IEditController*>(cb::effectEditController(effect));
    if (!ec) {
        CU_LOGW("[%s] embedOpen: insert %p has no IEditController", owner.c_str(), effect);
        return nullptr;
    }
    if (!kAllowVst2Embed && cb::isVst2Controller(ec)) {
        CU_LOGI("[%s] embedOpen: refusing VST2 insert %p (VST2 embedding disabled)", owner.c_str(), effect);
        return nullptr;
    }

    // One core view per controller (invariant 7): a parked view of P (E3) is torn down first when P is not busy, else the
    // open is refused and CU_EVENT_INSERTS_CHANGED follows its reap; a live one (E1 / E2) is replaced, or the open refused
    // while P is busy (CU_EVENT_INSERTS_CHANGED follows that view's end).
    {
        captureStack(g_stack);
        char why[320] = "";
        for (size_t i = 0; i < g_deferred.size();) {
            Deferred& d = g_deferred[i];
            if (d.effect != effect) { ++i; continue; }
            if (pluginBusy(d.e->mods, d.root, g_stack, why, sizeof why)) {
                d.e->announceOnGone = true;
                CU_LOGW("[%s] embedOpen: refused, the previous view of insert %p is parked while its plug-in is busy (CU_EVENT_INSERTS_CHANGED"
                        " follows its reap): %s", owner.c_str(), effect, why);
                return nullptr;
            }
            reapDeferredAt(i, "an embedOpen of its insert, the plug-in is not busy");
            i = 0;
        }
        for (auto& [h, other] : g_embeds)
            if (other && !other->closing && other->effect == effect &&
                pluginBusy(other->mods, embedRoot(other), g_stack, why, sizeof why)) {
                other->announceOnGone = true;
                CU_LOGW("[%s] embedOpen: refused, the embed %p of insert %p is in use by its plug-in (CU_EVENT_INSERTS_CHANGED"
                        " follows its end): %s", owner.c_str(), (void*)h, effect, why);
                return nullptr;
            }
    }

    // Rule: single editor per plug-in instance. Detach any existing embed for this insert first.
    teardownMatching([effect](const Embed& e) { return e.effect == effect; },
                     CU_EMBED_CLOSED_REPLACED, /*notify=*/true);

    // Re-validate after synchronous CU_EMBED_CLOSED_REPLACED callback (may have hidden canvas or changed track/slot).
    if (!canvasAlive(canvas) || !canvas->visible() || model::slotOfInsert(insert) != slot ||
        cb::slotDevice(slot) != effect) {
        CU_LOGW("[%s] embedOpen: canvas or insert invalidated during replacement teardown", owner.c_str());
        return nullptr;
    }
    ec = static_cast<IEditController*>(cb::effectEditController(effect));
    if (!ec || (!kAllowVst2Embed && cb::isVst2Controller(ec))) return nullptr;

    // Close Cubase's own floating window (visible OR hidden) synchronously before createView().
    bool cubaseWasOpen = cb::effectHasEditorWindow(effect) || cb::effectEditorShown(effect);
    if (cubaseWasOpen) {
        cb::effectCloseEditor(effect);
        if (cb::effectHasEditorWindow(effect))
            CU_LOGW("[%s] embedOpen: Cubase floating window still present after close", owner.c_str());
    }
    auto restoreCubaseOnFail = [&]() {
        if (cubaseWasOpen && model::slotOfInsert(insert) == slot && cb::slotDevice(slot) == effect) {
            CU_LOGW("[%s] embedOpen: restoring Cubase floating window after embed failure", owner.c_str());
            cb::effectOpenEditor(effect);
        }
    };

    // Re-validate after synchronous floating-window close ("Before Close" / Win32 message pump).
    if (!canvasAlive(canvas) || !canvas->visible() || model::slotOfInsert(insert) != slot ||
        cb::slotDevice(slot) != effect) {
        CU_LOGW("[%s] embedOpen: canvas or insert invalidated while closing Cubase window", owner.c_str());
        restoreCubaseOnFail();
        return nullptr;
    }
    ec = static_cast<IEditController*>(cb::effectEditController(effect));
    if (!ec) { restoreCubaseOnFail(); return nullptr; }

    double tOpen0 = probeNowMs();
    IPlugView* view = sehCreateView(ec);
    double tCreateView = probeNowMs() - tOpen0;
    if (!view) {
        CU_LOGW("[%s] embedOpen: createView(\"editor\") returned null", owner.c_str());
        restoreCubaseOnFail();
        return nullptr;
    }
    if (sehIsPlatformSupported(view) != kResultTrue) {
        CU_LOGW("[%s] embedOpen: plug-in view does not support HWND", owner.c_str());
        sehRelease(view);
        restoreCubaseOnFail();
        return nullptr;
    }

    ensureWindowClasses();
    auto* e = new Embed();
    *opening = e;
    e->handle = reinterpret_cast<CuEmbed>(g_nextEmbedId++);
    e->owner = owner;
    e->canvas = canvas;
    e->slot = slot;
    e->effect = effect;
    e->insert = insert;
    e->ec = ec;
    e->view = view;
    e->mods = modulesOf(view, ec);
    e->cubaseWindowWasOpen = cubaseWasOpen;
    e->inOpening = true;
    if (desc) {
        e->viewport = desc->viewport;
        e->scrollX = desc->scrollX;
        e->scrollY = desc->scrollY;
        e->explicitVisible = desc->visible != 0;
        e->onEvent = desc->onEvent;
        e->user = desc->user;
    }

    cb::LowerZoneLayout lz{};
    double chromeDip = 0.0;
    if (resolveCanvasLowerZone(canvas, lz, chromeDip)) e->lowerZone = lz.lowerZone;

    // Exact VST3 host sequence: setContentScaleFactor BEFORE setFrame (prevents pre-attach
    // resizeView -> onSize), then setFrame -> getSize -> create HWND -> attached.
    float scale = safeScale(canvas);
    IPlugViewContentScaleSupport* scaleSup = nullptr;
    if (sehQueryScale(view, &scaleSup) == kResultOk && scaleSup) {
        e->scaleSupport = scaleSup;
        sehSetScale(scaleSup, scale);
    }

    e->frame = new HostPlugFrame(e);
    sehSetFrame(view, e->frame);

    ViewRect vr{};
    if (sehGetSize(view, &vr) == kResultOk && vr.getWidth() > 0 && vr.getHeight() > 0 &&
        vr.getWidth() <= kMaxViewDim && vr.getHeight() <= kMaxViewDim) {
        e->plugW = vr.getWidth();
        e->plugH = vr.getHeight();
    }
    if (e->plugW <= 0 || e->plugH <= 0) { e->plugW = 400; e->plugH = 300; }
    const int32_t preW = e->plugW, preH = e->plugH;

    // The clip is created hidden and parked (parkClip) before attached(): a plug-in that sizes itself to the room under
    // its window measures the whole work area there instead of what is left below the zone. It is shown at its place
    // once the plug-in has settled (tick). Never 0x0 during attached() in case a plug-in inspects ancestor size.
    e->clipHwnd = CreateWindowExW(0, kClipClass, L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                                  0, 0, e->plugW, e->plugH, canvas->hwnd(), nullptr, selfModule(), nullptr);
    if (e->clipHwnd) {
        e->hostHwnd = CreateWindowExW(0, kHostClass, L"",
                                      WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                                      0, 0, e->plugW, e->plugH,
                                      e->clipHwnd, nullptr, selfModule(), e);
    }
    e->lastClipX = 0; e->lastClipY = 0; e->lastClipW = e->plugW; e->lastClipH = e->plugH;
    e->lastHostX = 0; e->lastHostY = 0; e->lastHostW = e->plugW; e->lastHostH = e->plugH;
    if (e->hostHwnd && parkClip(e, /*registered=*/false)) {
        e->parked = true;
        e->parkedAtMs = GetTickCount64();
        e->unparkAtMs = e->parkedAtMs + kParkMaxMs;   // set again when attached() has returned
        noteTop(e);
    }

    auto cleanupUnregistered = [&](bool wasAttached) {
        e->closing = true;
        if (e->slotDep) {
            e->slotDep->detachOwner();
            cb::dropDependent(e->slotDep, e->slot);
            e->slotDep = nullptr;
        }
        if (e->effDep) {
            e->effDep->detachOwner();
            cb::dropDependent(e->effDep, e->effect);
            e->effDep = nullptr;
        }
        if (e->frame) e->frame->detachOwner();
        if (e->scaleSupport) { sehRelease(e->scaleSupport); e->scaleSupport = nullptr; }
        if (e->view) {
            if (wasAttached) sehRemoved(e->view);
            sehSetFrame(e->view, nullptr);
            sehRelease(e->view);
            e->view = nullptr;
        }
        if (e->hostHwnd) {
            if (IsWindow(e->hostHwnd)) { SetWindowLongPtrW(e->hostHwnd, GWLP_USERDATA, 0); DestroyWindow(e->hostHwnd); }
            e->hostHwnd = nullptr;
        }
        if (e->clipHwnd) {
            if (IsWindow(e->clipHwnd)) DestroyWindow(e->clipHwnd);
            e->clipHwnd = nullptr;
        }
        if (e->frame) { e->frame->release(); e->frame = nullptr; }
        delete e;
        *opening = nullptr;
    };

    auto stillValidAfterAttach = [&]() -> bool {
        if (!canvasAlive(canvas) || !canvas->visible()) return false;
        if (!e->clipHwnd || !e->hostHwnd || !IsWindow(e->clipHwnd) || !IsWindow(e->hostHwnd)) return false;
        if (model::slotOfInsert(insert) != slot || cb::slotDevice(slot) != effect) return false;
        if (cb::effectHasEditorWindow(effect)) return false;
        for (auto& [oh, oe] : g_embeds)
            if (oe && !oe->closing && oe->effect == effect) return false;
        for (const Deferred& d : g_deferred)
            if (d.effect == effect) return false;
        return true;
    };

    e->viewAttached = e->hostHwnd != nullptr;
    double tAttach0 = probeNowMs();
    tresult ar = e->hostHwnd ? sehAttached(view, e->hostHwnd) : kInternalError;
    double tAttach = probeNowMs() - tAttach0;
    if (ar != kResultOk) {
        CU_LOGE("[%s] embedOpen: attached() failed (rc=%d, clip=%p host=%p)",
                owner.c_str(), (int)ar, (void*)e->clipHwnd, (void*)e->hostHwnd);
        cleanupUnregistered(/*wasAttached=*/false);
        restoreCubaseOnFail();
        return nullptr;
    }

    if (!stillValidAfterAttach()) {
        CU_LOGW("[%s] embedOpen: canvas/insert/editor state changed during attached() - aborting", owner.c_str());
        bool alreadyOpen = (model::slotOfInsert(insert) == slot && cb::slotDevice(slot) == effect) &&
                           cb::effectHasEditorWindow(effect);
        cleanupUnregistered(/*wasAttached=*/true);
        if (!alreadyOpen) restoreCubaseOnFail();
        return nullptr;
    }

    e->attachedAtMs = GetTickCount64();
    if (e->parked) e->unparkAtMs = e->attachedAtMs + kParkMaxMs;

    // Sync to post-attach getSize() (plug-ins may adjust size inside attached()).
    ViewRect postVr{};
    if (sehGetSize(view, &postVr) == kResultOk && postVr.getWidth() > 0 && postVr.getHeight() > 0 &&
        postVr.getWidth() <= kMaxViewDim && postVr.getHeight() <= kMaxViewDim) {
        if (postVr.getWidth() != e->plugW || postVr.getHeight() != e->plugH) {
            e->plugW = postVr.getWidth();
            e->plugH = postVr.getHeight();
        }
    }
    e->canResize = (sehCanResize(view) == kResultTrue);
    applyWindowLayout(e, /*registered=*/false, /*force=*/true);   // parked: the host only

    if (!stillValidAfterAttach()) {
        CU_LOGW("[%s] embedOpen: canvas/insert/editor state changed before registration - aborting", owner.c_str());
        bool alreadyOpen = (model::slotOfInsert(insert) == slot && cb::slotDevice(slot) == effect) &&
                           cb::effectHasEditorWindow(effect);
        cleanupUnregistered(/*wasAttached=*/true);
        if (!alreadyOpen) restoreCubaseOnFail();
        return nullptr;
    }

    // Mandatory synchronous lifetime dependents on both APluginSlot and VstCtrlInternalEffect.
    e->slotDep = new LifeDependent(e, /*isSlot=*/true);
    e->effDep = new LifeDependent(e, /*isSlot=*/false);
    bool slotOk = cb::addDependent(slot, e->slotDep);
    bool effOk  = cb::addDependent(effect, e->effDep);
    if (!slotOk || !effOk) {
        CU_LOGE("[%s] embedOpen: failed to attach lifetime dependents (slot=%d eff=%d) - aborting",
                owner.c_str(), slotOk ? 1 : 0, effOk ? 1 : 0);
        if (!slotOk) { e->slotDep->detachOwner(); e->slotDep->release(); e->slotDep = nullptr; }
        if (!effOk)  { e->effDep->detachOwner();  e->effDep->release();  e->effDep = nullptr; }
        cleanupUnregistered(/*wasAttached=*/true);
        restoreCubaseOnFail();
        return nullptr;
    }

    e->inOpening = false;
    g_embeds[e->handle] = e;
    *opening = nullptr;
    ensureInputHooks();

    CuEmbedInfo info = makeInfo(*e);
    // Mod-owned buffer: copy only the fields every header version has (hostInitiated is event-only).
    if (outInfo) memcpy(outInfo, &info, offsetof(CuEmbedInfo, hostInitiated));
    char parkNote[160] = "";
    if (RECT pr{}; e->parked && GetWindowRect(e->hostHwnd, &pr))
        snprintf(parkNote, sizeof parkNote, ", parked hidden (visible=%d) at screen [%ld,%ld %ldx%ld], the top of the work area of the %s's monitor",
                 IsWindowVisible(e->clipHwnd) ? 1 : 0, pr.left, pr.top, pr.right - pr.left, pr.bottom - pr.top,
                 e->parkOnCard ? "card" : "canvas");
    CU_LOGI("[%s] embedOpen: handle=%p ins=%p px=%dx%d dip=%.1fx%.1f scale=%.2f canResize=%d wasOpen=%d scaleSup=%d "
            "(getSize before attach %dx%d px%s; perf: total=%.1fms createView=%.1fms attached=%.1fms)",
            owner.c_str(), (void*)e->handle, effect, e->plugW, e->plugH,
            info.width, info.height, scale, info.canResize, info.cubaseWindowWasOpen,
            e->scaleSupport ? 1 : 0, (int)preW, (int)preH, parkNote,
            probeNowMs() - tOpen0, tCreateView, tAttach);
    return e->handle;
}

CuEmbed open(const std::string& owner, CuCanvas canvasHandle, CuInsert insert,
             const CuEmbedDesc* desc, CuEmbedInfo* outInfo)
{
    if (outInfo) memset(outInfo, 0, sizeof *outInfo);
    CuEmbed r = nullptr;
    Embed* opening = nullptr;
    if (!callCore("embedOpen", [&] { r = openBody(owner, canvasHandle, insert, desc, outInfo, &opening); })) {
        // A loader fault mid-open: the half-built Embed is abandoned, not torn down (that would call into the
        // plug-in again). It stays allocated so its windows' pointers stay valid; the frame stops forwarding.
        if (opening) {
            opening->closing = true;
            opening->inOpening = false;
            if (opening->frame) opening->frame->detachOwner();
            if (opening->slotDep) opening->slotDep->detachOwner();
            if (opening->effDep) opening->effDep->detachOwner();
            CU_LOGW("[%s] embedOpen: abandoned the unregistered embed after a fault", owner.c_str());
        }
        if (outInfo) memset(outInfo, 0, sizeof *outInfo);
        return nullptr;
    }
    return r;
}

void close(CuEmbed e, int reopenCubaseWindow)
{
    if (!e || !onUiThread()) return;
    teardownByHandle(e, CU_EMBED_CLOSED_SHUTDOWN, /*notify=*/false, reopenCubaseWindow != 0, /*holdModel=*/true, Wait::Park,
                     "the mod's embedClose");
}

void setBounds(CuEmbed handle, CuRect viewport, float scrollX, float scrollY)
{
    if (!handle || !onUiThread()) return;
    if (!isFiniteRect(viewport) || !std::isfinite(scrollX) || !std::isfinite(scrollY)) return;
    Embed* e = findLive(handle);
    if (!e) return;
    e->viewport = viewport;
    e->scrollX = scrollX;
    e->scrollY = scrollY;
    if (e->canvas && e->canvas->inLayoutBatch() && !e->parked) {
        e->batchPending = true;
        return;
    }
    applyWindowLayout(e, /*registered=*/true);
}

void setVisible(CuEmbed handle, int visible)
{
    if (!handle || !onUiThread()) return;
    Embed* e = findLive(handle);
    if (!e) return;
    e->explicitVisible = visible != 0;
    applyWindowLayout(e, /*registered=*/true);
}

int getInfo(CuEmbed handle, CuEmbedInfo* out)
{
    if (!handle || !out || !onUiThread()) return -1;
    Embed* e = findLive(handle);
    if (!e) return -1;
    CuEmbedInfo info = makeInfo(*e);
    memcpy(out, &info, offsetof(CuEmbedInfo, hostInitiated));   // mod-owned buffer: legacy size only
    return 0;
}

int checkSize(CuEmbed handle, float* w, float* h)
{
    if (!handle || !w || !h || !onUiThread()) return -1;
    if (!std::isfinite(*w) || !std::isfinite(*h)) return -1;
    Embed* e = findLive(handle);
    if (!e) return -1;
    float s = safeScale(e->canvas);
    if (!e->canResize) {
        *w = (e->holdResized ? e->heldW : e->plugW) / s;   // held for a reopen: what the mod was told (makeInfo)
        *h = (e->holdResized ? e->heldH : e->plugH) / s;
        return 0;
    }
    int32_t pw = std::clamp((int32_t)std::lround(*w * s), 1, kMaxViewDim);
    int32_t ph = std::clamp((int32_t)std::lround(*h * s), 1, kMaxViewDim);
    int32_t fallbackW = e->plugW, fallbackH = e->plugH;
    ViewRect vr(0, 0, pw, ph);
    tresult r = sehCheckSize(e->view, &vr);
    if (r != kResultOk && r != kNotImplemented) return -1;
    if (vr.getWidth() > 0 && vr.getHeight() > 0 && vr.getWidth() <= kMaxViewDim && vr.getHeight() <= kMaxViewDim) {
        *w = vr.getWidth() / s;
        *h = vr.getHeight() / s;
    } else {
        if (Embed* cur = findLive(handle)) { fallbackW = cur->plugW; fallbackH = cur->plugH; }
        *w = fallbackW / s;
        *h = fallbackH / s;
    }
    return 0;
}

static int resizeBody(CuEmbed handle, float w, float h, float* actualW, float* actualH)
{
    if (!std::isfinite(w) || !std::isfinite(h) || w <= 0.f || h <= 0.f) return -1;
    Embed* e = findLive(handle);
    if (!e) return -1;
    if (!e->canResize) {
        CU_LOGI("embed: resize %p refused: plug-in view cannot resize", (void*)handle);
        return -1;
    }

    float s = safeScale(e->canvas);
    int32_t pw = std::clamp((int32_t)std::lround(w * s), 1, kMaxViewDim);
    int32_t ph = std::clamp((int32_t)std::lround(h * s), 1, kMaxViewDim);
    int32_t curW = e->plugW, curH = e->plugH;
    ViewRect vr(0, 0, pw, ph);

    e->inHostResize = true;
    tresult cr = sehCheckSize(e->view, &vr);
    e = findLive(handle);
    if (!e) return -1;
    if ((cr != kResultOk && cr != kNotImplemented) ||
        vr.getWidth() <= 0 || vr.getHeight() <= 0 || vr.getWidth() > kMaxViewDim || vr.getHeight() > kMaxViewDim) {
        e->inHostResize = false;
        // The plug-in did not accept this size: nothing was sent to onSize().
        CU_LOGW("embed: resize %p %dx%d px rejected by checkSizeConstraint (rc=%d, answered %dx%d); plug-in stays %dx%d",
                (void*)handle, (int)pw, (int)ph, (int)cr, (int)vr.getWidth(), (int)vr.getHeight(), (int)curW, (int)curH);
        return -1;
    }

    int32_t nw = vr.getWidth(), nh = vr.getHeight();
    e->plugW = nw;
    e->plugH = nh;
    HWND hostHwnd = e->hostHwnd;
    SetWindowPos(hostHwnd, nullptr, 0, 0, nw, nh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    e = findLive(handle);
    if (!e) return -1;
    e->lastHostW = nw;
    e->lastHostH = nh;

    ViewRect applyRc(0, 0, nw, nh);
    tresult r = sehOnSize(e->view, &applyRc);
    e = findLive(handle);
    if (!e) return -1;

    ViewRect after{};
    tresult gr = sehGetSize(e->view, &after);
    e = findLive(handle);
    if (!e) return -1;
    if (gr == kResultOk && after.getWidth() > 0 && after.getHeight() > 0 &&
        after.getWidth() <= kMaxViewDim && after.getHeight() <= kMaxViewDim) {
        if (after.getWidth() != e->plugW || after.getHeight() != e->plugH) {
            int32_t aw = after.getWidth(), ah = after.getHeight();
            e->plugW = aw;
            e->plugH = ah;
            SetWindowPos(e->hostHwnd, nullptr, 0, 0, aw, ah, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            e = findLive(handle);
            if (!e) return -1;
            e->lastHostW = aw;
            e->lastHostH = ah;
        }
    }
    e->inHostResize = false;

    bool ok = (r == kResultOk || r == kNotImplemented);
    CU_LOGI("embed: resize %p %dx%d px (asked %dx%d, was %dx%d): checkSizeConstraint rc=%d, onSize rc=%d, getSize rc=%d -> %dx%d px%s",
            (void*)handle, (int)nw, (int)nh, (int)pw, (int)ph, (int)curW, (int)curH, (int)cr, (int)r, (int)gr,
            (int)e->plugW, (int)e->plugH, ok ? "" : " (onSize failed)");
    if (actualW) *actualW = e->plugW / s;
    if (actualH) *actualH = e->plugH / s;
    return ok ? 0 : -1;
}

int resize(CuEmbed handle, float w, float h, float* actualW, float* actualH)
{
    if (!handle || !onUiThread()) return -1;
    int rc = -1;
    if (!callCore("embedResize", [&] { rc = resizeBody(handle, w, h, actualW, actualH); }))
        if (Embed* e = findLive(handle)) e->inHostResize = false;   // a fault unwound it with the flag set
    return rc;
}

// ---------------------------------------------------------------------------
// Lower Zone height API
// ---------------------------------------------------------------------------
namespace {

// Registers `req` (token not yet set) on the zone of `canvas`; returns the token or 0. `flex` requests are
// evaluated for a push before the zone is settled.
int addHeightRequest(const std::string& owner, CuCanvas canvasHandle, HeightReq req)
{
    auto* c = reinterpret_cast<Canvas*>(canvasHandle);
    if (!c || !canvasAlive(c) || !c->visible()) {
        CU_LOGW("[%s] zoneHeightRequest: canvas invalid or hidden", owner.c_str());
        return 0;
    }
    cb::LowerZoneLayout lz{};
    double chromeDip = 0.0;
    if (!resolveCanvasLowerZone(c, lz, chromeDip)) return 0;

    int32_t frL[4]{};
    cb::SizeConstraints scL{};
    if (!cb::readViewMetrics(lz.lowerZone, frL, scL)) return 0;
    double curLowerH = (double)(frL[3] - frL[1]);

    int tok = g_nextReqToken++;
    req.token = tok;
    req.owner = owner;
    req.canvas = c;
    req.lowerZone = lz.lowerZone;
    req.lastChromeDip = chromeDip;

    auto zit = g_zones.find(lz.lowerZone);
    if (zit == g_zones.end()) {
        ZoneState zs{};
        zs.lz = lz;
        zs.baseLowerH = curLowerH;
        zs.lastAppliedLowerH = curLowerH;
        zit = g_zones.emplace(lz.lowerZone, std::move(zs)).first;
    } else {
        zit->second.lz = lz;
    }
    ZoneState& zs = zit->second;
    if (req.flex) evalPush(zs, req);
    g_reqs[tok] = req;
    zs.tokens.push_back(tok);

    zs.releasePending = false;
    recomputeZone(lz.lowerZone, /*isRelease=*/false);
    return tok;
}

} // namespace

int zoneHeightRequest(const std::string& owner, CuCanvas canvasHandle, float minCanvasHeight)
{
    if (!onUiThread() || !g_zoneHeightReady || !std::isfinite(minCanvasHeight) || minCanvasHeight <= 0.f) return 0;
    HeightReq req{};
    req.minCanvasH = minCanvasHeight;
    return addHeightRequest(owner, canvasHandle, req);
}

int zoneHeightUpdate(int token, float minCanvasHeight)
{
    if (!onUiThread() || !g_zoneHeightReady || token <= 0 || !std::isfinite(minCanvasHeight) || minCanvasHeight <= 0.f)
        return -1;
    auto it = g_reqs.find(token);
    if (it == g_reqs.end() || it->second.flex) return -1;
    if (!canvasAlive(it->second.canvas) || !it->second.canvas->visible()) return -1;
    it->second.minCanvasH = minCanvasHeight;
    recomputeZone(it->second.lowerZone, /*isRelease=*/false);
    return 0;
}

int zoneHeightRequestFlex(const std::string& owner, CuCanvas canvasHandle, float need, float floor)
{
    if (!onUiThread() || !g_zoneHeightReady || !std::isfinite(need) || !std::isfinite(floor) ||
        need <= 0.f || floor <= 0.f) return 0;
    HeightReq req{};
    req.flex = true;
    req.needH = need;
    req.floorH = std::min(floor, need);
    return addHeightRequest(owner, canvasHandle, req);
}

int zoneHeightUpdateFlex(int token, float need, float floor)
{
    if (!onUiThread() || !g_zoneHeightReady || token <= 0 || !std::isfinite(need) || !std::isfinite(floor) ||
        need <= 0.f || floor <= 0.f) return -1;
    auto it = g_reqs.find(token);
    if (it == g_reqs.end() || !it->second.flex) return -1;
    HeightReq& r = it->second;
    if (!canvasAlive(r.canvas) || !r.canvas->visible()) return -1;
    floor = std::min(floor, need);
    if (std::fabs(r.needH - need) < 0.01f && std::fabs(r.floorH - floor) < 0.01f) return 0;
    bool hadPush = r.pushed;
    float oldNeed = r.needH;
    r.needH = need;
    r.floorH = floor;
    if (auto zit = g_zones.find(r.lowerZone); zit != g_zones.end()) {
        evalPush(zit->second, r);
        // Its push shrank or went: what the others see of it changed (rule 6)
        if (hadPush && (!r.pushed || need < oldNeed)) reevalOthers(zit->second, token);
    }
    recomputeZone(r.lowerZone, /*isRelease=*/false);
    return 0;
}

int insertEmbedded(CuInsert insert)
{
    if (!insert || !onUiThread()) return 0;
    for (auto& [h, e] : g_embeds)
        if (e && !e->closing && e->insert == insert) return 1;
    for (const Deferred& d : g_deferred)       // a parked view (E3) counts: embedOpen is refused until it is gone
        if (d.insert == insert) return 1;
    return 0;
}

void zoneHeightRelease(int token)
{
    if (!onUiThread() || token <= 0) return;
    auto it = g_reqs.find(token);
    if (it == g_reqs.end()) return;
    void* lzKey = it->second.lowerZone;
    bool tookPush = it->second.flex && it->second.pushed;
    g_reqs.erase(it);
    if (auto zit = g_zones.find(lzKey); zit != g_zones.end()) {
        auto& v = zit->second.tokens;
        v.erase(std::remove(v.begin(), v.end(), token), v.end());
        // Taking a push back: another embed that would be cut at the lower zone keeps it at its need (the zone
        // stops at that height instead of falling to the user's).
        if (tookPush) reevalOthers(zit->second, 0);
        zit->second.releasePending = true;   // settled by flushPendingZones() (tick), or by the next request
    }
}

int zoneHeightInfo(CuCanvas canvasHandle, CuZoneHeightInfo* out)
{
    if (!out || !onUiThread() || !g_zoneHeightReady) return -1;
    memset(out, 0, sizeof *out);
    auto* c = reinterpret_cast<Canvas*>(canvasHandle);
    cb::LowerZoneLayout lz{};
    double chromeDip = 0.0;
    if (!resolveCanvasLowerZone(c, lz, chromeDip)) return -1;

    cb::LowerZoneBounds b{};
    if (!cb::readLowerZoneBounds(lz, b)) return -1;

    double baseLower = b.curLower;
    bool boosted = false;
    if (auto zit = g_zones.find(lz.lowerZone); zit != g_zones.end() && !zit->second.tokens.empty()) {
        baseLower = zit->second.baseLowerH;
        for (int tok : zit->second.tokens) {
            auto rit = g_reqs.find(tok);
            if (rit == g_reqs.end()) continue;
            const HeightReq& r = rit->second;
            if (r.flex ? r.pushed : !r.dragSuppressed) { boosted = true; break; }
        }
    }

    out->currentCanvasHeight = (float)std::max(0.0, b.curLower - chromeDip);
    out->baseCanvasHeight    = (float)std::max(0.0, baseLower - chromeDip);
    out->minCanvasHeight     = (float)std::max(0.0, b.minLower - chromeDip);
    out->maxCanvasHeight     = (float)std::max(0.0, b.maxLower - chromeDip);
    out->boosted             = boosted ? 1 : 0;
    return 0;
}

} // namespace cucu::embed
