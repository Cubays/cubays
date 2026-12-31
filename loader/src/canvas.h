#pragma once
#include <windows.h>
#include <d2d1_1.h>
#include <dwrite_3.h>
#include <functional>
#include <cwchar>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include <cubays/cubays.h>
#include "pluginterfaces/gui/iplugview.h"
#include "com.h"
#include "zonecheck.h"

namespace cucu {

inline bool isPopupClass(const wchar_t* cls) { return !std::wcsncmp(cls, L"CubaysPopup", 11); }     // of either kind

class Canvas;

// The mod-side class of a tab's canvases. Owned by the loader so a mod can be
// unloaded / reloaded while Cubase keeps the views: live canvases are re-pointed
// at the new class (or at a placeholder while the mod is gone).
struct CanvasBinding {
    CuCanvasClass cls{};
    std::string owner;              // mod id
    std::string title;
    uint32_t zone = 0;              // one CuZone bit, or 0
    std::string section;            // track Inspector section id (inspector.cpp), "" for zone tabs
    // Replaces Canvas::setHostedViewHook's function for this binding's canvases (Inspector sections fit their own way).
    void (*hostedCheck)(Canvas* c, bool afterAttach) = nullptr;
    // Cubase took the canvas out of its view tree (IPlugView::removed; `dying` from ~Canvas, which calls it also when
    // the window went first): must be idempotent. Cubase may attach the same canvas again later (a DPI change).
    void (*removed)(Canvas* c, bool dying) = nullptr;
    std::set<Canvas*> live;
    bool placeholder = false;       // cls is the loader's placeholder (zonetab.cpp), not the mod's code
    // Whose code cls runs, for callMod: the mod, or the loader while the placeholder is bound (so it still
    // paints after the mod faulted).
    const std::string& codeOwner() const;
};

// One frame of a picture at one of its sizes, for Canvas::image (service_image.cpp): premultiplied BGRA rows without
// padding. `id`, `frame` and `level` name the same pixels every time; `id` is never used for another picture.
struct CanvasImage {
    uint64_t id = 0;
    uint32_t frame = 0;
    int level = 0;
    const uint32_t* px = nullptr;
    uint32_t w = 0, h = 0;
    float srcW = 0, srcH = 0;       // the part of w x h the picture covers
};

// A VST3 IPlugView that Cubase hosts natively inside a Lower Zone tab
// (PlugZoneComponentIPlugView). Rendering: Direct2D + DirectWrite with the
// palette, Segoe UI faces and the Steinberg icon font from Cubase's skin.
class Canvas final : public Steinberg::IPlugView, public RefCounted {
public:
    // `win`: the floating window this is the canvas of (known to `created` already), else null.
    explicit Canvas(std::shared_ptr<CanvasBinding> binding, CuFloatWindow win = nullptr);

    // Mod unloaded: let the old class free per-canvas data (binding already
    // points at the placeholder), then repaint.
    void unbind(const CuCanvasClass& oldClass);
    // Mod (re)loaded: run created/resized on the new class and repaint.
    void rebind();

    // FUnknown
    Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID iid, void** obj) override;
    Steinberg::uint32 PLUGIN_API addRef() override { return addRefImpl(); }
    Steinberg::uint32 PLUGIN_API release() override { return releaseImpl(); }

    // IPlugView
    Steinberg::tresult PLUGIN_API isPlatformTypeSupported(Steinberg::FIDString type) override;
    Steinberg::tresult PLUGIN_API attached(void* parent, Steinberg::FIDString type) override;
    Steinberg::tresult PLUGIN_API removed() override;
    Steinberg::tresult PLUGIN_API onWheel(float distance) override;
    Steinberg::tresult PLUGIN_API onKeyDown(Steinberg::char16 key, Steinberg::int16 keyCode, Steinberg::int16 modifiers) override;
    Steinberg::tresult PLUGIN_API onKeyUp(Steinberg::char16 key, Steinberg::int16 keyCode, Steinberg::int16 modifiers) override;
    Steinberg::tresult PLUGIN_API getSize(Steinberg::ViewRect* size) override;
    Steinberg::tresult PLUGIN_API onSize(Steinberg::ViewRect* newSize) override;
    Steinberg::tresult PLUGIN_API onFocus(Steinberg::TBool state) override;
    Steinberg::tresult PLUGIN_API setFrame(Steinberg::IPlugFrame* frame) override;
    Steinberg::tresult PLUGIN_API canResize() override;
    Steinberg::tresult PLUGIN_API checkSizeConstraint(Steinberg::ViewRect* rect) override;

    // Logs the next IPlugView calls from the host (caller as module+RVA). Dev aid.
    void setTrace(int calls) { traceLeft_ = calls; }

    // ---- loader-side hosting (Cubays tab, popups) ----
    // Child of another canvas: attach with attachChild(parentHwnd, initialBounds)
    // (created hidden at initialBounds so visibility callbacks only fire once placed
    // and shown), then place() in the parent's DIPs. setVisible keeps the window
    // (and the mod's per-canvas state) while another sub-tab is shown.
    bool attachChild(HWND parent, CuRect initialBounds);
    // The canvas of a floating window (childview.cpp, created with its CuFloatWindow handle): a child of the window
    // that fills its client area, visible with the window (a minimised window counts as hidden).
    bool attachWindow(HWND parent);
    bool isWindowCanvas() const { return window_; }
    CuFloatWindow window() const { return floatWin_; }
    void clearWindow() { floatWin_ = nullptr; }
    // Its mod is being unloaded (CubaysModExit has run): the teardown that follows tells it `destroyed` only, as for a zone
    // canvas, not visibility 0 or `detached`; the canvases below it (the mod's own children) are muted the same way.
    void muteForUnload();
    void refreshVisibility();      // the window was shown, hidden, minimised or restored: tell the mod and the embeds now
    void place(CuRect r);
    void setVisible(bool on);
    void markZoneLeaving(bool leaving);
    void notifyHiddenPinned(bool going = false);   // going: the canvas is about to be destroyed (see setEmbedHooks)
    void setVisibilityCallback(CuCanvasVisibilityFn fn, void* user);
    HWND hwnd() const { return hwnd_; }
    bool visible() const;
    bool inInitialAttach() const;
    bool isDying() const { return inDtor_; }
    Steinberg::IPlugFrame* frame() const { return frame_; }
    float scale() const { return scale_; }
    CanvasBinding* binding() const { return b_.get(); }
    // onHidden: the canvas (or an ancestor) is hidden; `going` when its window is about to be destroyed (removed(),
    // WM_DESTROY, a Lower Zone saved and leaving): it still exists during the call.
    static void setEmbedHooks(void (*onHidden)(Canvas*, bool going), void (*onDpiChanged)(Canvas*, float, float));
    struct ChildViewHooks {
        void (*onAttached)(Canvas* c) = nullptr;
        void (*onVisibilityChanged)(Canvas* c, bool visible) = nullptr;
        void (*onDetaching)(Canvas* c) = nullptr;
        void (*onResized)(Canvas* c, float w, float h) = nullptr;
        void (*onDpiChanged)(Canvas* c, float oldScale, float newScale) = nullptr;
        void (*onFocus)(Canvas* c) = nullptr;
        // A key a window canvas's class did not consume (WM_KEYDOWN / KEYUP / SYSKEYDOWN / SYSKEYUP, as received): true
        // when it was handed to Cubase.
        bool (*forwardKey)(Canvas* c, UINT msg, WPARAM wp, LPARAM lp) = nullptr;
    };
    static void setChildViewHooks(const ChildViewHooks& hooks);
    // Canvases Cubase hosts (setFrame called): `fn` runs once, posted, after attached() and then on each timer tick
    // until it calls stopHostedChecks() (zonetab.cpp keeps a zone tab's view at its zone's size). afterAttach: the
    // posted call. The next attached() starts the checks again.
    static void setHostedViewHook(void (*fn)(Canvas* c, bool afterAttach));
    static void setLayoutBatchFlush(void (*fn)(Canvas*));
    bool        inLayoutBatch() const { return layoutBatchDepth_ > 0; }
    bool        flushingLayoutBatch() const { return flushingBatch_; }
    void        noteBatchChildDirty(const RECT& dirtyPx);
    // Scopes child-window layout batching (safe from outside wndProc). When paintOnInvalidate is true, any
    // invalidate() inside the scope also triggers one synchronous UpdateWindow on exit; default false keeps
    // ordinary invalidations (knob/param drags, hover, WM_SIZE without child moves) on async coalesced WM_PAINT.
    // No-op while flushLayoutBatchNow() is already on the stack so re-entrant callbacks cannot nest flushes.
    struct LayoutBatchScope {
        Canvas* c;
        bool pinned;
        bool paintOnInv;
        explicit LayoutBatchScope(Canvas* p, bool paintOnInvalidate = false)
            : c((p && !p->flushingBatch_) ? p : nullptr),
              pinned(c && !c->inDtor_),
              paintOnInv(c && paintOnInvalidate) {
            if (c) {
                if (pinned) c->addRef();
                ++c->layoutBatchDepth_;
                if (paintOnInv) ++c->batchPaintOnInvDepth_;
            }
        }
        ~LayoutBatchScope();
        LayoutBatchScope(const LayoutBatchScope&) = delete;
        LayoutBatchScope& operator=(const LayoutBatchScope&) = delete;
    };
    // The size the host gets from getSize before it sizes the view (DIPs, both a multiple of 8: see rect_). Before
    // the canvas is handed to Cubase only.
    void setInitialSize(int w, int h);
    void stopHostedChecks() { hostedChecks_ = false; }
    int ticksSinceAttach() const { return ticks_; }
    zone::CheckState& zoneCheck() { return zoneCheck_; }   // zonetab.cpp's checks since attached()
    // Top-level popup (menus, 设置标签): owned by `owner`'s root window, placed at
    // `screen` (physical pixels). onClose runs once when it loses activation or
    // closePopup() is called; the canvas is removed() then, the caller releases it.
    // passive: a notice, not a menu - shown without activation, never takes the keyboard focus and
    // stays open when the user works elsewhere (it only closes through closePopup()).
    // shadow: that of Windows, which Cubase's own popups over an editor do not have.
    bool attachPopup(HWND owner, RECT screen, std::function<void()> onClose, bool passive = false, bool shadow = true);
    void closePopup();
    // For a passive popup, both posted: a key press for its class, which has no focus to get one from Windows; closePopup().
    void postKey(uint32_t vk);
    void postClose();
    bool isPopup() const { return popup_; }

    // Snapshot (snapshot.cpp): paints the canvas once more into an offscreen bitmap, on the same Direct2D
    // device as its window when possible ("gpu"), else in software ("wic"). Fills BGRA rows (premultiplied,
    // opaque after the background clear), returns false when the canvas has no window or the render failed.
    bool renderOffscreen(std::vector<uint32_t>& px, UINT& w, UINT& h, const char*& how);
    static void    setSuppressPrintClient(bool suppress);
    static std::vector<Canvas*> all();   // every live canvas (UI thread)
    static bool    isAlive(Canvas* c);   // true while c is in the live canvas set (UI thread)
    static float   safeScale(Canvas* c); // c->scale(), clamped to 1.f when null or <= 0.1
    static float   monitorScaleForPoint(POINT pt); // DIP scale of monitor containing screen point `pt`
    static Canvas* topHost(Canvas* c);   // walks CubaysCanvas parents to the IPlugFrame-bearing host canvas

    // drawing API (inside paint)
    void fillRect(CuRect r, CuColor c, float radius);
    void strokeRect(CuRect r, CuColor c, float radius, float width);
    void line(CuPoint a, CuPoint b, CuColor c, float width);
    void arc(CuPoint center, float radius, float startDeg, float sweepDeg, CuColor c, float width);
    void circle(CuPoint center, float radius, CuColor c, bool filled, float width);
    void text(CuRect r, const char* utf8, CuFontRole f, CuColor c, CuAlign a);
    void textRotated(CuRect r, const char* utf8, CuFontRole f, CuColor c);
    void icon(CuRect r, uint32_t glyph, CuColor c, float size);
    float measure(const char* utf8, CuFontRole f);
    bool painting() const { return inPaint_ && rt_; }   // inside the class's paint: the only time drawing does anything
    bool image(const CanvasImage& im, CuRect dst, float opacity);   // false: Direct2D refused the bitmap
    uint32_t maxImageSide() const { return rt_ ? rt_->GetMaximumBitmapSize() : 0; }
    static void dropImage(uint64_t id);                 // the picture is gone: no canvas keeps its bitmaps
    void pushClip(CuRect r);
    void popClip();

    void invalidate();
    void captureMouse(bool on);
    void focus();                  // no-op while the canvas's text input holds the focus (textinput.h)
    // Text input (textinput.cpp): a WM_KEYDOWN / WM_KEYUP / WM_CHAR the sink got for this canvas's field, run like the
    // canvas's own (key callback, surrogate pairing): true when the class consumed it. textInputEnded: the core ended the
    // field's input, the class hears focus(c, 0) (not while the canvas is dying or muted for its mod's unload).
    bool textInputKey(UINT msg, WPARAM wp, LPARAM lp);
    void textInputEnded();
    void setCursor(int c) { cursor_ = c; }
    void setTooltip(const char* utf8, const CuRect* anchorDip);
    CuRect bounds() const { return { 0, 0, w_, h_ }; }
    void* user() const { return b_->cls.user; }
    void  setData(void* d) { data_ = d; }
    void* data() const { return data_; }

    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);

private:
    ~Canvas() override;
    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp);
    void paint();
    void printClient(HDC hdc);
    HRESULT drawFrame();               // BeginDraw is the caller's; clears, runs the mod's paint, EndDraw
    void ensureTarget();
    void releaseTarget();
    void trimImages();
    IDWriteTextFormat* format(CuFontRole f);
    IDWriteTextFormat* iconFormat(float size);
    ID2D1SolidColorBrush* brush(CuColor c);
    void mouse(CuMouseKind k, LPARAM lp, WPARAM wp, int button, float wheelY = 0, float wheelX = 0);
    void sendFocus(bool focused);
    bool sendKey(const CuKeyEvent& e);     // true: the class consumed it
    bool sendChar(wchar_t u);              // one WM_CHAR unit: true when the class consumed it, or a surrogate half was taken
    int modifiers() const;
    void notifyHidden(bool going = false);
    void notifyDetaching();
    void syncVisibility();
    void finishInitialShow();
    void flushPendingInitialShow();
    void flushLayoutBatchNow();

    const CuCanvasClass& cls() const { return b_->cls; }
    std::shared_ptr<CanvasBinding> b_;
    HWND hwnd_ = nullptr;
    Steinberg::IPlugFrame* frame_ = nullptr;
    // Size before the host sizes the view. Both sides a multiple of 8, so size * scale is whole at every 12.5 % step:
    // UPlugView::create takes getSize as DIPs, and at attach Win32PlugView asks the UPlugView for
    // floor(trunc(getSize * scale) / scale) DIPs; Cubase applies any difference to the main window (UPlugView resize
    // handler 0x36A52B0; a smaller request un-maximises it first). 350 at 125 % asked for 349: every zone tab view
    // creation made the main window 1 DIP shorter.
    Steinberg::ViewRect rect_{ 0, 0, 800, 352 };
    float w_ = 800, h_ = 352, scale_ = 1.f;
    ID2D1HwndRenderTarget* hwndRt_ = nullptr;   // the window's target
    ID2D1SolidColorBrush* hwndBrush_ = nullptr;
    // Bitmaps of hwndRt_ (gone with it, also on device loss) for the pictures drawn last, so that a still picture is
    // uploaded once. An offscreen target makes its own and drops them.
    struct ImageBitmap { uint64_t id; uint32_t frame; int level; ID2D1Bitmap* bmp; uint64_t bytes, lastPaint; };
    std::vector<ImageBitmap> images_;
    uint64_t paintNo_ = 0;
    ID2D1RenderTarget* rt_ = nullptr;           // what drawing goes to: hwndRt_, or an offscreen target in a snapshot
    ID2D1SolidColorBrush* brush_ = nullptr;
    IDWriteTextFormat* formats_[CU_FONT_COUNT]{};
    std::vector<std::pair<float, IDWriteTextFormat*>> iconFormats_;
    int clipDepth_ = 0;
    int cursor_ = 0;
    bool tracking_ = false;
    bool releasing_ = false;       // inside our own ReleaseCapture
    bool drawing_ = false;         // covers BeginDraw()..EndDraw()
    bool inPaint_ = false;         // covers only cls().paint()
    bool deferredPaint_ = false;
    bool firstPaintLogged_ = false;
    int  layoutBatchDepth_ = 0;
    int  batchPaintOnInvDepth_ = 0;
    bool flushingBatch_ = false;
    bool batchHasDirty_ = false;
    bool batchInvalidated_ = false;
    RECT batchDirtyRect_{};
    int64_t attachedQpc_ = 0;
    double lastPaintModMs_ = 0.0;
    double lastPaintEndMs_ = 0.0;
    struct SuspendLayoutBatchScope {
        Canvas* c;
        int saved;
        int savedPaintOnInv;
        explicit SuspendLayoutBatchScope(Canvas* p);
        ~SuspendLayoutBatchScope();
        SuspendLayoutBatchScope(const SuspendLayoutBatchScope&) = delete;
        SuspendLayoutBatchScope& operator=(const SuspendLayoutBatchScope&) = delete;
    };
    struct Pin {
        Canvas* c;
        bool pinned;
        explicit Pin(Canvas* p) : c(p), pinned(p && !p->inDtor_) { if (pinned) c->addRef(); }
        ~Pin() { if (pinned) c->release(); }
        Pin(const Pin&) = delete;
        Pin& operator=(const Pin&) = delete;
    };
    struct HideScope {
        Canvas* c;
        explicit HideScope(Canvas* p) : c(p) { ++c->hideDepth_; }
        ~HideScope() { --c->hideDepth_; }
        HideScope(const HideScope&) = delete;
        HideScope& operator=(const HideScope&) = delete;
    };

    int hideDepth_ = 0;            // >0 during hide / removed() / unbind() / WM_DESTROY so visible() is already false
    bool removing_ = false;        // re-entrancy guard inside removed()
    bool inDtor_ = false;          // true once ~Canvas() starts (never addRef/release at refcount 0)
    bool zoneLeaving_ = false;     // true once LowerZoneHeightPersistency::save fires on our Lower Zone
    bool pendingInitialShow_ = false; // true during IPlugView::attached() until post-attach WM_PAINT/WM_TIMER
    bool lastNotifiedVisible_ = false;
    CuCanvasVisibilityFn visFn_ = nullptr;
    void* visUser_ = nullptr;
    int traceLeft_ = 0;
    int ticks_ = 0;                    // timer ticks since attached()
    zone::CheckState zoneCheck_;
    bool hostedChecks_ = false;        // the hosted-view hook still runs on the timer (see stopHostedChecks)
    void* data_ = nullptr;
    wchar_t highSurrogate_ = 0;
    bool window_ = false;              // the canvas of a floating window (attachWindow)
    CuFloatWindow floatWin_ = nullptr;
    bool quiet_ = false;               // muteForUnload
    bool keyConsumed_[256]{};          // window canvas: the class consumed the key's last press, so its release is not forwarded
    bool popup_ = false;
    bool passive_ = false;             // popup shown without activation (notices)
    std::function<void()> onClose_;
};

} // namespace cucu
