#include <windows.h>
#include <windowsx.h>
#include <intrin.h>
#include <algorithm>
#include <cmath>
#include <mutex>
#include <wincodec.h>
#include "canvas.h"
#include "cubase.h"
#include "log.h"
#include "mods.h"
#include "product.h"
#include "runtime.h"
#include "style.h"
#include "textinput.h"
#include "tooltip.h"
#include "watchdog.h"
#include "pluginterfaces/base/keycodes.h"

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "windowscodecs.lib")

using namespace Steinberg;

// Host call trace (Canvas::setTrace): "<method> <details> from <caller>".
#define CANVAS_TRACE(fmt, ...)                                                    \
    do {                                                                          \
        if (traceLeft_ > 0) {                                                     \
            --traceLeft_;                                                         \
            CU_LOGI("canvas %p: " fmt " <- %s", (void*)this, __VA_ARGS__,         \
                    watchdog::describe(_ReturnAddress()).c_str());                \
        }                                                                         \
    } while (0)

namespace cucu {

namespace {

constexpr wchar_t kClass[] = L"CubaysCanvas";
constexpr wchar_t kPopupClass[] = L"CubaysPopup";
constexpr wchar_t kFlatPopupClass[] = L"CubaysPopupFlat";
constexpr UINT_PTR kTimerId = 0xCC01;
constexpr UINT kMsgClosePopup = WM_APP + 0x31;
constexpr UINT kMsgHostedCheck = WM_APP + 0x32;
constexpr UINT kMsgPopupKey = WM_APP + 0x33;
constexpr uint64_t kImageBitmapBytes = 32ull << 20;   // a canvas keeps this much of pictures it did not draw in the last paint

ID2D1Factory* g_d2d = nullptr;
ID2D1StrokeStyle* g_roundStroke = nullptr;
IDWriteFactory5* g_dw = nullptr;
IDWriteFontCollection1* g_iconCollection = nullptr;
std::wstring g_iconFamily;
std::once_flag g_once;
std::set<Canvas*> g_all;                // every live canvas (UI thread): repainted when the style roles change
void (*g_onCanvasHidden)(Canvas*, bool) = nullptr;
void (*g_onCanvasDpiChanged)(Canvas*, float, float) = nullptr;
Canvas::ChildViewHooks g_childHooks{};
void (*g_hostedHook)(Canvas*, bool) = nullptr;
void (*g_layoutBatchFlush)(Canvas*) = nullptr;
bool g_suppressPrintClient = false;

void initFactories()
{
    std::call_once(g_once, [] {
        D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_d2d);
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory5), (IUnknown**)&g_dw);
        if (!g_d2d || !g_dw) { CU_LOGE("canvas: Direct2D/DirectWrite unavailable"); return; }
        g_d2d->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND),
                                 nullptr, 0, &g_roundStroke);
        tooltip::setFactories(g_d2d, g_dw);
        // Settings > Appearance changed: every canvas (host tab, sub-tabs, popups) repaints with the new roles.
        style::onRolesChanged([] { for (auto* c : g_all) c->invalidate(); });

        // Private collection holding Cubase's own icon font.
        IDWriteFontSetBuilder1* b = nullptr;
        IDWriteFontFile* file = nullptr;
        IDWriteFontSet* set = nullptr;
        std::wstring path = style::iconFontPath();
        if (SUCCEEDED(g_dw->CreateFontSetBuilder(&b)) &&
            SUCCEEDED(g_dw->CreateFontFileReference(path.c_str(), nullptr, &file)) &&
            SUCCEEDED(b->AddFontFile(file)) && SUCCEEDED(b->CreateFontSet(&set)) &&
            SUCCEEDED(g_dw->CreateFontCollectionFromFontSet(set, &g_iconCollection))) {
            IDWriteFontFamily1* fam = nullptr;
            IDWriteLocalizedStrings* names = nullptr;
            if (SUCCEEDED(g_iconCollection->GetFontFamily(0, &fam)) && SUCCEEDED(fam->GetFamilyNames(&names))) {
                wchar_t n[128]{}; names->GetString(0, n, 128); g_iconFamily = n;
            }
            if (names) names->Release();
            if (fam) fam->Release();
            CU_LOGI("canvas: icon font '%s' loaded", narrow(g_iconFamily).c_str());
        } else CU_LOGW("canvas: could not load %s", narrow(path).c_str());
        if (set) set->Release();
        if (file) file->Release();
        if (b) b->Release();

        WNDCLASSEXW wc{ sizeof wc };
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = &Canvas::wndProc;
        wc.hInstance = selfModule();
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        RegisterClassExW(&wc);
        wc.style = CS_DBLCLKS | CS_DROPSHADOW;      // popups: menus, 设置标签
        wc.lpszClassName = kPopupClass;
        RegisterClassExW(&wc);
        wc.style = CS_DBLCLKS;
        wc.lpszClassName = kFlatPopupClass;
        RegisterClassExW(&wc);
    });
}

D2D1_COLOR_F col(CuColor c)
{
    return D2D1::ColorF(((c >> 16) & 0xFF) / 255.f, ((c >> 8) & 0xFF) / 255.f, (c & 0xFF) / 255.f, ((c >> 24) & 0xFF) / 255.f);
}

D2D1_RECT_F rf(CuRect r) { return D2D1::RectF(r.x, r.y, r.x + r.w, r.y + r.h); }

std::wstring w8(const char* s)
{
    if (!s || !*s) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L' ');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s, -1, w.data(), n);
    return w;
}

std::wstring glyphString(uint32_t cp)
{
    std::wstring s;
    if (cp < 0x10000) s += (wchar_t)cp;
    else { cp -= 0x10000; s += (wchar_t)(0xD800 + (cp >> 10)); s += (wchar_t)(0xDC00 + (cp & 0x3FF)); }
    return s;
}

// VST3 VirtualKeyCodes -> Windows VK
UINT vkFromVst(int16 code)
{
    switch (code) {
    case KEY_BACK: return VK_BACK;       case KEY_TAB: return VK_TAB;
    case KEY_CLEAR: return VK_CLEAR;     case KEY_RETURN: return VK_RETURN;
    case KEY_PAUSE: return VK_PAUSE;     case KEY_ESCAPE: return VK_ESCAPE;
    case KEY_SPACE: return VK_SPACE;     case KEY_NEXT: return VK_NEXT;
    case KEY_END: return VK_END;         case KEY_HOME: return VK_HOME;
    case KEY_LEFT: return VK_LEFT;       case KEY_UP: return VK_UP;
    case KEY_RIGHT: return VK_RIGHT;     case KEY_DOWN: return VK_DOWN;
    case KEY_PAGEUP: return VK_PRIOR;    case KEY_PAGEDOWN: return VK_NEXT;
    case KEY_INSERT: return VK_INSERT;   case KEY_DELETE: return VK_DELETE;
    case KEY_ENTER: return VK_RETURN;
    default:
        if (code >= KEY_F1 && code <= KEY_F12) return VK_F1 + (code - KEY_F1);
        return 0;
    }
}

int modsFromVst(int16 m)
{
    return ((m & kShiftKey) ? CU_MOD_SHIFT : 0) | ((m & kCommandKey) ? CU_MOD_CTRL : 0) |
           ((m & kAlternateKey) ? CU_MOD_ALT : 0);
}

int buttonsFromWParam(WPARAM wp)
{
    return ((wp & MK_LBUTTON) ? CU_BUTTON_LEFT : 0) | ((wp & MK_RBUTTON) ? CU_BUTTON_RIGHT : 0) |
           ((wp & MK_MBUTTON) ? CU_BUTTON_MIDDLE : 0);
}

void disarmAndDestroyFaultedChildren(HWND canvasHwnd, const std::string& owner, HMODULE faultImg)
{
    if (!canvasHwnd || !IsWindow(canvasHwnd) || !faultImg) return;
    struct Ctx { HMODULE img; std::vector<HWND> hits; } ctx{ faultImg, {} };
    EnumChildWindows(canvasHwnd, [](HWND ch, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(lp);
        LONG_PTR proc = IsWindowUnicode(ch) ? GetWindowLongPtrW(ch, GWLP_WNDPROC) : GetWindowLongPtrA(ch, GWLP_WNDPROC);
        PVOID base = nullptr;
        if (proc && static_cast<HMODULE>(RtlPcToFileHeader(reinterpret_cast<PVOID>(proc), &base)) == c->img)
            c->hits.push_back(ch);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    if (ctx.hits.empty()) return;
    HWND focused = GetFocus();
    HWND root = GetAncestor(canvasHwnd, GA_ROOT);
    bool moveFocus = false;
    for (HWND ch : ctx.hits) {
        if (!IsWindow(ch)) continue;
        if (focused && (focused == ch || IsChild(ch, focused))) moveFocus = true;
        bool wide = IsWindowUnicode(ch) != FALSE;
        LONG_PTR clsProc = wide ? GetClassLongPtrW(ch, GCLP_WNDPROC) : GetClassLongPtrA(ch, GCLP_WNDPROC);
        PVOID base = nullptr;
        if (!clsProc || static_cast<HMODULE>(RtlPcToFileHeader(reinterpret_cast<PVOID>(clsProc), &base)) == faultImg)
            clsProc = wide ? reinterpret_cast<LONG_PTR>(&DefWindowProcW) : reinterpret_cast<LONG_PTR>(&DefWindowProcA);
        if (wide) SetWindowLongPtrW(ch, GWLP_WNDPROC, clsProc);
        else SetWindowLongPtrA(ch, GWLP_WNDPROC, clsProc);
    }
    if (moveFocus && root && IsWindowEnabled(root) && GetForegroundWindow() == root)
        SetFocus(canvasHwnd);
    int destroyed = 0;
    for (HWND ch : ctx.hits) {
        if (IsWindow(ch) && DestroyWindow(ch)) ++destroyed;
    }
    CU_LOGI("[%s] faulted: disarmed and destroyed %d orphaned canvas child window(s)", owner.c_str(), destroyed);
}

} // namespace

const std::string& CanvasBinding::codeOwner() const
{
    static const std::string loader = product::kId;
    return placeholder ? loader : owner;
}

// Every call into the class goes through callMod (runtime.h): a fault there stops that mod, not Cubase.
Canvas::Canvas(std::shared_ptr<CanvasBinding> binding, CuFloatWindow win) : b_(std::move(binding)), window_(win != nullptr), floatWin_(win)
{
    initFactories();
    b_->live.insert(this);
    g_all.insert(this);
    if (cls().created) callMod(b_->codeOwner(), "canvas created", [&] { cls().created(cls().user, (CuCanvas)this); });
}

Canvas::~Canvas()
{
    inDtor_ = true;
    tooltip::clearForCanvas(this);
    textinput::canvasGone(this);
    ModCall mc(&b_->owner);
    if (hwnd_) removed();
    else if (b_->removed) b_->removed(this, true);   // its window went first (WM_NCDESTROY), or removed() ran: heard again
    visFn_ = nullptr;
    visUser_ = nullptr;
    for (auto*& f : formats_) if (f) { f->Release(); f = nullptr; }
    for (auto& p : iconFormats_) p.second->Release();
    if (cls().destroyed) callMod(b_->codeOwner(), "canvas destroyed", [&] { cls().destroyed(cls().user, (CuCanvas)this); });
    b_->live.erase(this);
    g_all.erase(this);
}

void Canvas::unbind(const CuCanvasClass& old)
{
    Pin pin(this);
    tooltip::clearForCanvas(this);
    textinput::canvasUnbound(this);
    {
        HideScope hs(this);
        if (g_onCanvasHidden) g_onCanvasHidden(this, /*going=*/false);   // the canvas stays (a placeholder): hidden, not going
        if (g_childHooks.onVisibilityChanged) g_childHooks.onVisibilityChanged(this, false);
        if (g_childHooks.onDetaching) g_childHooks.onDetaching(this);
        visFn_ = nullptr;
        visUser_ = nullptr;
        lastNotifiedVisible_ = false;
    }
    ModCall mc(&b_->owner);
    captureMouse(false);
    if (old.destroyed) callMod(b_->owner, "canvas destroyed", [&] { old.destroyed(old.user, (CuCanvas)this); });   // the mod's old class
    if (HMODULE fi = faultedImage(b_->owner); fi && hwnd_)
        disarmAndDestroyFaultedChildren(hwnd_, b_->owner, fi);
    visFn_ = nullptr;
    visUser_ = nullptr;
    lastNotifiedVisible_ = false;
    data_ = nullptr;
    invalidate();
}

void Canvas::rebind()
{
    Pin pin(this);
    ModCall mc(&b_->owner);
    data_ = nullptr;
    visFn_ = nullptr;
    visUser_ = nullptr;
    lastNotifiedVisible_ = false;
    zoneLeaving_ = false;
    if (cls().created) callMod(b_->codeOwner(), "canvas created", [&] { cls().created(cls().user, (CuCanvas)this); });
    if (cls().resized) callMod(b_->codeOwner(), "canvas resized", [&] { cls().resized(cls().user, (CuCanvas)this, w_, h_); });
    syncVisibility();
    invalidate();
}

tresult PLUGIN_API Canvas::queryInterface(const TUID iid, void** obj)
{
    CANVAS_TRACE("queryInterface %08x-%08x-%08x-%08x", ((const uint32_t*)iid)[0], ((const uint32_t*)iid)[1],
                 ((const uint32_t*)iid)[2], ((const uint32_t*)iid)[3]);
    if (iidEq(iid, FUnknown_iid) || iidEq(iid, IPlugView_iid)) {
        addRef(); *obj = static_cast<IPlugView*>(this); return kResultOk;
    }
    *obj = nullptr; return kNoInterface;
}

tresult PLUGIN_API Canvas::isPlatformTypeSupported(FIDString type)
{
    return (type && !strcmp(type, kPlatformTypeHWND)) ? kResultTrue : kResultFalse;
}

tresult PLUGIN_API Canvas::attached(void* parent, FIDString type)
{
    CANVAS_TRACE("attached parent=%p type=%s thread=%lu", parent, type ? type : "(null)", GetCurrentThreadId());
    if (isPlatformTypeSupported(type) != kResultTrue || !parent) return kResultFalse;
    Pin pin(this);
    ModCall mc(&b_->owner);
    tracking_ = false;
    deferredPaint_ = false;
    hideDepth_ = 0;
    removing_ = false;
    zoneLeaving_ = false;
    pendingInitialShow_ = true;
    lastNotifiedVisible_ = false;
    hwnd_ = CreateWindowExW(0, kClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                            rect_.left, rect_.top, rect_.getWidth(), rect_.getHeight(),
                            (HWND)parent, nullptr, selfModule(), this);
    if (!hwnd_) { CU_LOGE("canvas: CreateWindow failed %lu", GetLastError()); return kResultFalse; }
    UINT dpi = GetDpiForWindow(hwnd_);
    scale_ = dpi ? dpi / 96.f : 1.f;
    RECT rc; GetClientRect(hwnd_, &rc);
    w_ = rc.right / scale_; h_ = rc.bottom / scale_;
    { LARGE_INTEGER q{}; QueryPerformanceCounter(&q); attachedQpc_ = q.QuadPart; }
    SetTimer(hwnd_, kTimerId, 33, nullptr);
    ticks_ = 0;
    zoneCheck_ = {};
    hostedChecks_ = frame_ != nullptr;
    if (hostedChecks_) PostMessageW(hwnd_, kMsgHostedCheck, 0, 0);
    {   // diagnostics: where the view lives (child of what, composition styles)
        HWND top = GetAncestor((HWND)parent, GA_ROOT);
        wchar_t pc[64]{}, tc[64]{};
        GetClassNameW((HWND)parent, pc, 64); GetClassNameW(top, tc, 64);
        CU_LOGI("[%s] canvas attached: %dx%d scale %.2f, parent '%s' ex=%08lx, top '%s' style=%08lx ex=%08lx",
                b_->owner.c_str(), (int)rc.right, (int)rc.bottom, scale_, narrow(pc).c_str(),
                (unsigned long)GetWindowLongW((HWND)parent, GWL_EXSTYLE), narrow(tc).c_str(),
                (unsigned long)GetWindowLongW(top, GWL_STYLE), (unsigned long)GetWindowLongW(top, GWL_EXSTYLE));
    }
    if (cls().resized) callMod(b_->codeOwner(), "canvas resized", [&] { cls().resized(cls().user, (CuCanvas)this, w_, h_); });
    // Defer g_childHooks.onAttached until finishInitialShow() clears pendingInitialShow_
    // so Cubase's initial UPlugView::onSize / DPI layout settles before creating child hosts.
    if (!inInitialAttach() && g_childHooks.onAttached) g_childHooks.onAttached(this);
    // pendingInitialShow_ stays true until post-attach WM_PAINT / WM_TIMER so neither
    // this canvas nor any strip child canvas fires visible=1 while Cubase's
    // UPlugView::attached() has yet to run UPlugView::onSize(&local_130) and UView::attached().
    return kResultOk;
}

bool Canvas::attachChild(HWND parent, CuRect r)
{
    if (!parent) return false;
    Pin pin(this);
    ModCall mc(&b_->owner);
    tracking_ = false;
    deferredPaint_ = false;
    hideDepth_ = 0;
    removing_ = false;
    zoneLeaving_ = false;
    pendingInitialShow_ = false;
    lastNotifiedVisible_ = false;
    UINT pdpi = GetDpiForWindow(parent);
    scale_ = pdpi ? pdpi / 96.f : 1.f;
    rect_ = ViewRect((int32)std::lround(r.x * scale_), (int32)std::lround(r.y * scale_),
                     (int32)std::lround((r.x + r.w) * scale_), (int32)std::lround((r.y + r.h) * scale_));
    // Created hidden at the exact placed rect so showSelected()'s setVisible(true)
    // fires CuCanvasVisibilityFn(1) once placement is final (never at default 800x352 / y=0).
    hwnd_ = CreateWindowExW(0, kClass, L"", WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                            rect_.left, rect_.top, rect_.getWidth(), rect_.getHeight(),
                            parent, nullptr, selfModule(), this);
    if (!hwnd_) { CU_LOGE("canvas: CreateWindow(child) failed %lu", GetLastError()); return false; }
    UINT dpi = GetDpiForWindow(hwnd_);
    scale_ = dpi ? dpi / 96.f : scale_;
    RECT rc; GetClientRect(hwnd_, &rc);
    w_ = rc.right / scale_; h_ = rc.bottom / scale_;
    { LARGE_INTEGER q{}; QueryPerformanceCounter(&q); attachedQpc_ = q.QuadPart; }
    SetTimer(hwnd_, kTimerId, 33, nullptr);
    {
        HWND top = GetAncestor(parent, GA_ROOT);
        wchar_t pc[64]{}, tc[64]{};
        GetClassNameW(parent, pc, 64); GetClassNameW(top, tc, 64);
        CU_LOGI("[%s] canvas attached (child): %dx%d at (%d,%d) scale %.2f, parent '%s', top '%s'",
                b_->owner.c_str(), (int)rc.right, (int)rc.bottom, rect_.left, rect_.top, scale_,
                narrow(pc).c_str(), narrow(tc).c_str());
    }
    if (cls().resized) callMod(b_->codeOwner(), "canvas resized", [&] { cls().resized(cls().user, (CuCanvas)this, w_, h_); });
    if (!inInitialAttach() && g_childHooks.onAttached) g_childHooks.onAttached(this);
    return hwnd_ != nullptr;
}

bool Canvas::attachWindow(HWND parent)
{
    if (!parent || hwnd_ || !window_) return false;
    Pin pin(this);
    ModCall mc(&b_->owner);
    tracking_ = false;
    deferredPaint_ = false;
    hideDepth_ = 0;
    removing_ = false;
    zoneLeaving_ = false;
    pendingInitialShow_ = false;
    lastNotifiedVisible_ = false;
    UINT pdpi = GetDpiForWindow(parent);
    scale_ = pdpi ? pdpi / 96.f : 1.f;
    RECT pr{};
    GetClientRect(parent, &pr);
    rect_ = ViewRect(0, 0, std::max<LONG>(1, pr.right), std::max<LONG>(1, pr.bottom));
    hwnd_ = CreateWindowExW(0, kClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                            0, 0, rect_.getWidth(), rect_.getHeight(), parent, nullptr, selfModule(), this);
    if (!hwnd_) { CU_LOGE("canvas: CreateWindow(window) failed %lu", GetLastError()); return false; }
    UINT dpi = GetDpiForWindow(hwnd_);
    scale_ = dpi ? dpi / 96.f : scale_;
    RECT rc; GetClientRect(hwnd_, &rc);
    w_ = rc.right / scale_; h_ = rc.bottom / scale_;
    { LARGE_INTEGER q{}; QueryPerformanceCounter(&q); attachedQpc_ = q.QuadPart; }
    SetTimer(hwnd_, kTimerId, 33, nullptr);
    CU_LOGI("[%s] canvas attached (window): %dx%d scale %.2f", b_->owner.c_str(), (int)rc.right, (int)rc.bottom, scale_);
    if (cls().resized) callMod(b_->codeOwner(), "canvas resized", [&] { cls().resized(cls().user, (CuCanvas)this, w_, h_); });
    if (g_childHooks.onAttached) g_childHooks.onAttached(this);
    return hwnd_ != nullptr;
}

void Canvas::muteForUnload()
{
    visFn_ = nullptr; visUser_ = nullptr; lastNotifiedVisible_ = false; quiet_ = true;
    if (!hwnd_) return;
    for (Canvas* other : g_all) {
        if (other != this && !other->inDtor_ && other->hwnd_ && IsChild(hwnd_, other->hwnd_)) {
            other->visFn_ = nullptr; other->visUser_ = nullptr; other->lastNotifiedVisible_ = false; other->quiet_ = true;
        }
    }
}

void Canvas::refreshVisibility()
{
    if (!hwnd_) return;
    Pin pin(this);
    syncVisibility();
}

tresult PLUGIN_API Canvas::removed()
{
    CANVAS_TRACE("removed hwnd=%p", (void*)hwnd_);
    if (removing_) return kResultOk;
    removing_ = true;
    Pin pin(this);
    {
        // Mark hidden FIRST so visible() is already false (including on child canvases
        // via ancestor walk) inside CU_EMBED_CLOSED_CANVAS_HIDDEN, visFn_(0), and detached().
        // The window goes below: the embed hook hears "going" while it still exists (a view it cannot tear down
        // yet is moved out of it first).
        HideScope hs(this);
        notifyHidden(/*going=*/true);
        notifyDetaching();
        ModCall mc(&b_->owner);
        if (cls().detached && !quiet_) callMod(b_->codeOwner(), "canvas detached", [&] { cls().detached(cls().user, (CuCanvas)this); });
        tracking_ = false;
        deferredPaint_ = false;
        if (hwnd_) {
            HWND h = hwnd_;
            KillTimer(h, kTimerId);
            SetWindowLongPtrW(h, GWLP_USERDATA, 0);
            hwnd_ = nullptr;
            DestroyWindow(h);
        }
        zoneLeaving_ = false;
        pendingInitialShow_ = false;
        releaseTarget();
    }
    if (b_->removed) b_->removed(this, inDtor_);   // before removing_ clears: a teardown it sets off cannot run removed() again
    removing_ = false;
    return kResultOk;
}

void Canvas::place(CuRect r)
{
    rect_ = ViewRect((int32)std::lround(r.x * scale_), (int32)std::lround(r.y * scale_),
                     (int32)std::lround((r.x + r.w) * scale_), (int32)std::lround((r.y + r.h) * scale_));
    if (hwnd_) SetWindowPos(hwnd_, nullptr, rect_.left, rect_.top, rect_.getWidth(), rect_.getHeight(),
                            SWP_NOZORDER | SWP_NOACTIVATE);
}

bool Canvas::visible() const
{
    if (!hwnd_ || hideDepth_ > 0 || zoneLeaving_ || pendingInitialShow_ || IsWindowVisible(hwnd_) == FALSE)
        return false;
    if (window_) {                 // a minimised window keeps WS_VISIBLE: the window canvas counts as hidden
        HWND root = GetAncestor(hwnd_, GA_ROOT);
        if (!root || IsIconic(root)) return false;
    }
    HWND p = GetParent(hwnd_);
    for (int hop = 0; hop < 8 && p; ++hop) {
        wchar_t cn[32]{};
        if (!GetClassNameW(p, cn, 32) || wcscmp(cn, kClass) != 0) break;
        auto* anc = reinterpret_cast<Canvas*>(GetWindowLongPtrW(p, GWLP_USERDATA));
        if (anc && (anc->hideDepth_ > 0 || anc->zoneLeaving_ || anc->pendingInitialShow_)) return false;
        p = GetParent(p);
    }
    return true;
}

bool Canvas::inInitialAttach() const
{
    if (pendingInitialShow_) return true;
    if (!hwnd_) return false;
    HWND p = GetParent(hwnd_);
    for (int hop = 0; hop < 8 && p; ++hop) {
        wchar_t cn[32]{};
        if (!GetClassNameW(p, cn, 32) || wcscmp(cn, kClass) != 0) break;
        auto* anc = reinterpret_cast<Canvas*>(GetWindowLongPtrW(p, GWLP_USERDATA));
        if (anc && anc->pendingInitialShow_) return true;
        p = GetParent(p);
    }
    return false;
}

void Canvas::finishInitialShow()
{
    if (!pendingInitialShow_ || !hwnd_ || drawing_ || inPaint_ || IsWindowVisible(hwnd_) == FALSE)
        return;
    Pin pin(this);
    pendingInitialShow_ = false;
    if (g_childHooks.onAttached) g_childHooks.onAttached(this);
    if (!hwnd_) return;
    syncVisibility();
    if (!hwnd_) return;
    HWND parentHwnd = hwnd_;
    std::vector<Canvas*> kids;
    for (Canvas* other : g_all) {
        if (other != this && !other->inDtor_ && other->hwnd_ && IsChild(parentHwnd, other->hwnd_)) {
            other->addRef();
            kids.push_back(other);
        }
    }
    for (Canvas* k : kids) {
        if (g_all.count(k) && k->hwnd_) {
            if (!k->inInitialAttach() && g_childHooks.onAttached) g_childHooks.onAttached(k);
            if (g_all.count(k) && k->hwnd_) k->syncVisibility();
        }
        k->release();
    }
}

void Canvas::flushPendingInitialShow()
{
    if (drawing_ || inPaint_ || !hwnd_) return;
    if (pendingInitialShow_) {
        finishInitialShow();
        return;
    }
    HWND p = GetParent(hwnd_);
    for (int hop = 0; hop < 8 && p; ++hop) {
        wchar_t cn[32]{};
        if (!GetClassNameW(p, cn, 32) || wcscmp(cn, kClass) != 0) break;
        auto* anc = reinterpret_cast<Canvas*>(GetWindowLongPtrW(p, GWLP_USERDATA));
        if (anc && anc->pendingInitialShow_ && !anc->inDtor_) {
            anc->finishInitialShow();
            return;
        }
        p = GetParent(p);
    }
}

void Canvas::notifyHidden(bool going)
{
    tooltip::clearForCanvas(this);
    textinput::canvasHidden(this, going);   // its text input ends; going: the sink leaves the window first
    // Notify live descendant canvases first (while our hideDepth_/zoneLeaving_ already
    // makes their visible() return false) so their embeds & visibility callbacks see
    // canvasVisible(child) == 0 before any parent teardown or DestroyWindow runs.
    if (hwnd_) {
        HWND parentHwnd = hwnd_;
        std::vector<Canvas*> kids;
        for (Canvas* other : g_all) {
            if (other != this && !other->inDtor_ && other->hwnd_ && IsChild(parentHwnd, other->hwnd_)) {
                other->addRef();
                kids.push_back(other);
            }
        }
        for (Canvas* k : kids) {
            if (g_all.count(k)) k->notifyHidden(going);
            k->release();
        }
    }
    if (g_onCanvasHidden) g_onCanvasHidden(this, going);
    if (g_childHooks.onVisibilityChanged) g_childHooks.onVisibilityChanged(this, false);
    if (lastNotifiedVisible_) {
        lastNotifiedVisible_ = false;
        if (visFn_) {
            CuCanvasVisibilityFn fn = visFn_;
            void* user = visUser_;
            callMod(b_->owner, "canvas visibility", [&] { fn(user, (CuCanvas)this, 0); });
        }
    }
}

void Canvas::notifyDetaching()
{
    // Park child views on descendant canvases first (bottom-up) before parent DestroyWindow.
    if (hwnd_) {
        HWND parentHwnd = hwnd_;
        std::vector<Canvas*> kids;
        for (Canvas* other : g_all) {
            if (other != this && !other->inDtor_ && other->hwnd_ && IsChild(parentHwnd, other->hwnd_)) {
                other->addRef();
                kids.push_back(other);
            }
        }
        for (Canvas* k : kids) {
            if (g_all.count(k)) k->notifyDetaching();
            k->release();
        }
    }
    if (g_childHooks.onDetaching) g_childHooks.onDetaching(this);
}

void Canvas::syncVisibility()
{
    if (drawing_ || inPaint_) return;
    bool vis = visible();
    if (vis == lastNotifiedVisible_) return;
    if (!vis) {
        notifyHidden();
        return;
    }
    lastNotifiedVisible_ = true;
    if (g_childHooks.onVisibilityChanged) g_childHooks.onVisibilityChanged(this, true);
    if (visFn_) {
        CuCanvasVisibilityFn fn = visFn_;
        void* user = visUser_;
        callMod(b_->owner, "canvas visibility", [&] { fn(user, (CuCanvas)this, 1); });
    }
}

void Canvas::setVisible(bool on)
{
    if (!hwnd_) return;
    Pin pin(this);
    bool styleVis = (GetWindowLongW(hwnd_, GWL_STYLE) & WS_VISIBLE) != 0;
    if (!on) {
        if (hideDepth_ > 0) return;
        bool wasVis = IsWindowVisible(hwnd_) != FALSE;
        HideScope hs(this);
        if (wasVis || lastNotifiedVisible_) notifyHidden();
        if (hwnd_ && (GetWindowLongW(hwnd_, GWL_STYLE) & WS_VISIBLE) != 0) ShowWindow(hwnd_, SW_HIDE);
    } else {
        zoneLeaving_ = false;
        if (!styleVis) ShowWindow(hwnd_, SW_SHOWNA);
        if (hwnd_) syncVisibility();
    }
}

void Canvas::markZoneLeaving(bool leaving)
{
    zoneLeaving_ = leaving;
}

void Canvas::notifyHiddenPinned(bool going)
{
    Pin pin(this);
    notifyHidden(going);
}

void Canvas::setVisibilityCallback(CuCanvasVisibilityFn fn, void* user)
{
    visFn_ = fn;
    visUser_ = user;
}

void Canvas::setEmbedHooks(void (*onHidden)(Canvas*, bool going), void (*onDpiChanged)(Canvas*, float, float))
{
    g_onCanvasHidden = onHidden;
    g_onCanvasDpiChanged = onDpiChanged;
}

void Canvas::setChildViewHooks(const ChildViewHooks& hooks)
{
    g_childHooks = hooks;
}

void Canvas::setHostedViewHook(void (*fn)(Canvas*, bool))
{
    g_hostedHook = fn;
}

void Canvas::setLayoutBatchFlush(void (*fn)(Canvas*))
{
    g_layoutBatchFlush = fn;
}

void Canvas::noteBatchChildDirty(const RECT& dirtyPx)
{
    if (dirtyPx.right <= dirtyPx.left || dirtyPx.bottom <= dirtyPx.top) return;
    if (!batchHasDirty_) {
        batchDirtyRect_ = dirtyPx;
        batchHasDirty_ = true;
    } else {
        UnionRect(&batchDirtyRect_, &batchDirtyRect_, &dirtyPx);
    }
}

void Canvas::flushLayoutBatchNow()
{
    if (flushingBatch_) return;
    Pin pin(this);
    flushingBatch_ = true;
    struct FlushGuard { bool& f; ~FlushGuard() { f = false; } } guard{ flushingBatch_ };
    if (g_layoutBatchFlush && Canvas::isAlive(this) && hwnd_) g_layoutBatchFlush(this);
    if (Canvas::isAlive(this) && (batchHasDirty_ || batchInvalidated_)) {
        bool hadRect = batchHasDirty_;
        RECT dirty = batchDirtyRect_;
        batchHasDirty_ = false;
        batchDirtyRect_ = {};
        batchInvalidated_ = false;
        if (hwnd_ && IsWindow(hwnd_)) {
            if (hadRect) InvalidateRect(hwnd_, &dirty, FALSE);
            if (!drawing_ && !inPaint_) UpdateWindow(hwnd_);
            else deferredPaint_ = true;
        }
    }
}

Canvas::LayoutBatchScope::~LayoutBatchScope()
{
    if (!c) return;
    if (paintOnInv && c->batchPaintOnInvDepth_ > 0) --c->batchPaintOnInvDepth_;
    if (c->layoutBatchDepth_ > 0 && --c->layoutBatchDepth_ == 0) {
        if (Canvas::isAlive(c)) c->flushLayoutBatchNow();
    }
    if (pinned) c->release();
}

Canvas::SuspendLayoutBatchScope::SuspendLayoutBatchScope(Canvas* p)
    : c(p), saved(p ? p->layoutBatchDepth_ : 0), savedPaintOnInv(p ? p->batchPaintOnInvDepth_ : 0)
{
    if (c && saved > 0) {
        c->layoutBatchDepth_ = 0;
        c->batchPaintOnInvDepth_ = 0;
        c->flushLayoutBatchNow();
    }
}

Canvas::SuspendLayoutBatchScope::~SuspendLayoutBatchScope()
{
    if (c && saved > 0 && Canvas::isAlive(c)) {
        c->layoutBatchDepth_ += saved;
        c->batchPaintOnInvDepth_ += savedPaintOnInv;
    }
}

void Canvas::setInitialSize(int w, int h)
{
    if (hwnd_ || frame_) return;
    rect_ = ViewRect(0, 0, w, h);
    w_ = (float)w;
    h_ = (float)h;
}

bool Canvas::attachPopup(HWND owner, RECT s, std::function<void()> onClose, bool passive, bool shadow)
{
    if (hwnd_) return false;
    ModCall mc(&b_->owner);
    popup_ = true;
    passive_ = passive;
    onClose_ = std::move(onClose);
    tracking_ = false;
    deferredPaint_ = false;
    rect_ = ViewRect(s.left, s.top, s.right, s.bottom);
    HWND root = owner ? GetAncestor(owner, GA_ROOT) : nullptr;
    hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW | (passive ? WS_EX_NOACTIVATE : 0), shadow ? kPopupClass : kFlatPopupClass, L"", WS_POPUP | WS_CLIPCHILDREN,
                            s.left, s.top, s.right - s.left, s.bottom - s.top, root, nullptr, selfModule(), this);
    if (!hwnd_) { popup_ = false; passive_ = false; CU_LOGE("canvas: popup CreateWindow failed %lu", GetLastError()); return false; }
    UINT dpi = GetDpiForWindow(hwnd_);
    scale_ = dpi ? dpi / 96.f : 1.f;
    RECT rc; GetClientRect(hwnd_, &rc);
    w_ = rc.right / scale_; h_ = rc.bottom / scale_;
    { LARGE_INTEGER q{}; QueryPerformanceCounter(&q); attachedQpc_ = q.QuadPart; }
    SetTimer(hwnd_, kTimerId, 33, nullptr);
    if (cls().resized) callMod(b_->codeOwner(), "canvas resized", [&] { cls().resized(cls().user, (CuCanvas)this, w_, h_); });
    if (passive) { ShowWindow(hwnd_, SW_SHOWNOACTIVATE); return true; }
    ShowWindow(hwnd_, SW_SHOW);                       // activates: losing activation closes it
    SetFocus(hwnd_);
    return true;
}

void Canvas::closePopup()
{
    if (!popup_) return;
    popup_ = false;
    passive_ = false;
    auto cb = std::move(onClose_);
    onClose_ = nullptr;
    removed();
    if (cb) cb();
}

void Canvas::postKey(uint32_t vk) { if (hwnd_) PostMessageW(hwnd_, kMsgPopupKey, vk, 0); }
void Canvas::postClose() { if (hwnd_) PostMessageW(hwnd_, kMsgClosePopup, 0, 0); }

tresult PLUGIN_API Canvas::onWheel(float distance)
{
    if (!cls().mouse || !hwnd_) return kResultFalse;
    POINT p; GetCursorPos(&p); ScreenToClient(hwnd_, &p);
    CuMouseEvent e{ CU_MOUSE_WHEEL, { p.x / scale_, p.y / scale_ }, 0, modifiers(), distance, 0 };
    callMod(b_->codeOwner(), "canvas mouse", [&] { cls().mouse(cls().user, (CuCanvas)this, &e); });
    return kResultTrue;
}

// Forwarded by Cubase while its own window has focus; when our HWND has focus the
// same key arrives as WM_KEYDOWN/WM_CHAR instead (never both). VST3 key codes and
// modifiers are translated to the SDK's Windows VK / CU_MOD_* convention.
tresult PLUGIN_API Canvas::onKeyDown(char16 key, int16 keyCode, int16 mods)
{
    // Its text input sink has the focus: the sink gave the key to the class already.
    if (!cls().key || GetFocus() == hwnd_ || textinput::holdsFocus(this)) return kResultFalse;
    UINT vk = vkFromVst(keyCode);
    uint32_t ch = (!vk && key >= 32) ? (uint32_t)key : 0;
    CuKeyEvent e{ 1, vk, ch, modsFromVst(mods) };
    return sendKey(e) ? kResultTrue : kResultFalse;
}

tresult PLUGIN_API Canvas::onKeyUp(char16, int16 keyCode, int16 mods)
{
    if (!cls().key || GetFocus() == hwnd_ || textinput::holdsFocus(this)) return kResultFalse;
    CuKeyEvent e{ 0, vkFromVst(keyCode), 0, modsFromVst(mods) };
    return sendKey(e) ? kResultTrue : kResultFalse;
}

tresult PLUGIN_API Canvas::getSize(ViewRect* size)
{
    CANVAS_TRACE("getSize -> %d,%d,%d,%d", rect_.left, rect_.top, rect_.right, rect_.bottom);
    if (!size) return kInvalidArgument;
    *size = rect_;
    return kResultOk;
}

tresult PLUGIN_API Canvas::onSize(ViewRect* r)
{
    if (!r) return kInvalidArgument;
    CANVAS_TRACE("onSize %d,%d,%d,%d", r->left, r->top, r->right, r->bottom);
    rect_ = *r;
    if (hwnd_) SetWindowPos(hwnd_, nullptr, r->left, r->top, r->getWidth(), r->getHeight(), SWP_NOZORDER | SWP_NOACTIVATE);
    return kResultOk;
}

tresult PLUGIN_API Canvas::onFocus(TBool state)
{
    if (!state && textinput::holdsFocus(this)) {          // the field's input ends (the class hears focus(c, 0) there)
        textinput::canvasUnfocused(this);
        return kResultOk;
    }
    if (state && g_childHooks.onFocus) g_childHooks.onFocus(this);
    sendFocus(state != 0);
    return kResultOk;
}

tresult PLUGIN_API Canvas::setFrame(IPlugFrame* frame)
{
    CANVAS_TRACE("setFrame %p", (void*)frame);
    frame_ = frame;
    return kResultOk;
}

tresult PLUGIN_API Canvas::canResize()
{
    CANVAS_TRACE("canResize%s", "");
    return kResultTrue;
}

tresult PLUGIN_API Canvas::checkSizeConstraint(ViewRect* r)
{
    if (r) CANVAS_TRACE("checkSizeConstraint %d,%d,%d,%d", r->left, r->top, r->right, r->bottom);
    return kResultTrue;
}

// ------------------------------------------------------------------ window
LRESULT CALLBACK Canvas::wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCCREATE) {
        auto cs = (CREATESTRUCTW*)lp;
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        ((Canvas*)cs->lpCreateParams)->hwnd_ = h;
    }
    auto* self = (Canvas*)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (!self) return DefWindowProcW(h, msg, wp, lp);
    if (msg == WM_DESTROY) {
        // Parent destroyed before removed(): Win32 dispatches WM_DESTROY top-down while
        // child HWNDs (embedded plug-ins, managed child views) are still alive — tear down / park here
        // (the embed hook hears "going": a view it cannot tear down yet is moved out of the window first).
        Canvas::Pin pin(self);
        Canvas::HideScope hs(self);
        self->notifyHidden(/*going=*/true);
        self->notifyDetaching();
        return DefWindowProcW(h, msg, wp, lp);
    }
    if (msg == WM_NCDESTROY) {
        KillTimer(h, kTimerId);
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        self->releaseTarget();
        self->hwnd_ = nullptr;
        self->zoneLeaving_ = false;
        self->pendingInitialShow_ = false;
        self->tracking_ = false;
        if (self->popup_) {                // owner window went away under an open popup
            self->popup_ = false;
            self->passive_ = false;
            auto cb = std::move(self->onClose_);
            self->onClose_ = nullptr;
            if (cb) cb();                  // may release self: nothing below touches it
        }
        return DefWindowProcW(h, msg, wp, lp);
    }
    Canvas::Pin pin(self);                // callbacks may drop the last host reference
    LRESULT r;
    {
        ModCall mc(&self->b_->owner);     // no unload while a mod callback is on the stack
        r = self->handle(msg, wp, lp);
    }
    return r;
}

int Canvas::modifiers() const
{
    int m = 0;
    if (GetKeyState(VK_SHIFT) & 0x8000) m |= CU_MOD_SHIFT;
    if (GetKeyState(VK_CONTROL) & 0x8000) m |= CU_MOD_CTRL;
    if (GetKeyState(VK_MENU) & 0x8000) m |= CU_MOD_ALT;
    return m;
}

void Canvas::mouse(CuMouseKind k, LPARAM lp, WPARAM wp, int button, float wy, float wx)
{
    if (!cls().mouse) return;
    if (k == CU_MOUSE_MOVE) button = buttonsFromWParam(wp);
    CuMouseEvent e{ k, { GET_X_LPARAM(lp) / scale_, GET_Y_LPARAM(lp) / scale_ }, button, modifiers(), wy, wx };
    callMod(b_->codeOwner(), "canvas mouse", [&] { cls().mouse(cls().user, (CuCanvas)this, &e); });
}

void Canvas::sendFocus(bool focused)
{
    if (cls().focus) callMod(b_->codeOwner(), "canvas focus", [&] { cls().focus(cls().user, (CuCanvas)this, focused ? 1 : 0); });
}

bool Canvas::sendKey(const CuKeyEvent& e)
{
    int used = 0;
    if (cls().key) callMod(b_->codeOwner(), "canvas key", [&] { used = cls().key(cls().user, (CuCanvas)this, &e); });
    return used != 0;
}

LRESULT Canvas::handle(UINT msg, WPARAM wp, LPARAM lp)
{
    HWND h = hwnd_;
    switch (msg) {
    case WM_PAINT:
        flushPendingInitialShow();
        if (hwnd_ && !lastNotifiedVisible_ && visible()) syncVisibility();
        if (hwnd_) paint();
        return 0;
    case WM_PRINTCLIENT:
        if (g_suppressPrintClient) break;
        printClient(reinterpret_cast<HDC>(wp));
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: {
        LayoutBatchScope batch(this);
        w_ = LOWORD(lp) / scale_; h_ = HIWORD(lp) / scale_;
        if (hwndRt_) hwndRt_->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp)));
        if (cls().resized) callMod(b_->codeOwner(), "canvas resized", [&] { cls().resized(cls().user, (CuCanvas)this, w_, h_); });
        if (g_childHooks.onResized) g_childHooks.onResized(this, w_, h_);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_SHOWWINDOW:
        if (!wp && lp == 0) {
            if (hideDepth_ == 0) {
                HideScope hs(this);
                notifyHidden();
            }
        } else if (wp && lp == 0) {
            zoneLeaving_ = false;
            syncVisibility();
        }
        break;
    case WM_DPICHANGED:                                  // a popup of its own moved to a monitor of another scale; who moved it sets the size
        if (!popup_) break;
        [[fallthrough]];
    case WM_DPICHANGED_AFTERPARENT: {
        LayoutBatchScope batch(this);
        float oldScale = scale_;
        UINT dpi = GetDpiForWindow(h);
        scale_ = dpi ? dpi / 96.f : 1.f;
        releaseTarget();
        RECT rc; GetClientRect(h, &rc);
        w_ = rc.right / scale_; h_ = rc.bottom / scale_;
        if (g_onCanvasDpiChanged) g_onCanvasDpiChanged(this, oldScale, scale_);
        if (cls().resized) callMod(b_->codeOwner(), "canvas resized", [&] { cls().resized(cls().user, (CuCanvas)this, w_, h_); });
        if (g_childHooks.onDpiChanged) g_childHooks.onDpiChanged(this, oldScale, scale_);
        textinput::canvasDpiChanged(this);   // a field's input stays on: the sink at the caret's new pixels
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_TIMER:
        if (wp == kTimerId) {
            // Nested modal loop (e.g. popup menu / dialog entered inside a batched message): flush and
            // suspend batching for this timer tick so embeds and canvas never freeze while it is open.
            SuspendLayoutBatchScope suspendBatch(this);
            flushPendingInitialShow();
            ++ticks_;
            if (auto hook = b_->hostedCheck ? b_->hostedCheck : g_hostedHook; hwnd_ && frame_ && hostedChecks_ && hook) hook(this, false);
            if (hwnd_) syncVisibility();
            if (hwnd_) tooltip::tick(this);
            if (hwnd_ && cls().timer) callMod(b_->codeOwner(), "canvas timer", [&] { cls().timer(cls().user, (CuCanvas)this); });
        }
        return 0;
    case WM_MOUSEMOVE: {
        LayoutBatchScope batch(this);
        if (!tracking_) {
            TRACKMOUSEEVENT t{ sizeof t, TME_LEAVE, h, 0 };
            tracking_ = TrackMouseEvent(&t) != FALSE;
        }
        mouse(CU_MOUSE_MOVE, lp, wp, 0);
        return 0;
    }
    case WM_MOUSELEAVE: tracking_ = false; tooltip::clearForCanvas(this); mouse(CU_MOUSE_LEAVE, lp, wp, 0); return 0;
    case WM_MOUSEACTIVATE: if (passive_) return MA_NOACTIVATE; break;
    // While the canvas's text input holds the focus, a press leaves it on the sink: the class keeps or ends input.
    case WM_LBUTTONDOWN: tooltip::dismiss(this); if (!passive_ && !textinput::holdsFocus(this)) SetFocus(h); mouse(CU_MOUSE_DOWN, lp, wp, CU_BUTTON_LEFT); return 0;
    case WM_RBUTTONDOWN: tooltip::dismiss(this); if (!passive_ && !textinput::holdsFocus(this)) SetFocus(h); mouse(CU_MOUSE_DOWN, lp, wp, CU_BUTTON_RIGHT); return 0;
    case WM_MBUTTONDOWN: tooltip::dismiss(this); mouse(CU_MOUSE_DOWN, lp, wp, CU_BUTTON_MIDDLE); return 0;
    case WM_LBUTTONUP: mouse(CU_MOUSE_UP, lp, wp, CU_BUTTON_LEFT); return 0;
    case WM_RBUTTONUP: mouse(CU_MOUSE_UP, lp, wp, CU_BUTTON_RIGHT); return 0;
    case WM_MBUTTONUP: mouse(CU_MOUSE_UP, lp, wp, CU_BUTTON_MIDDLE); return 0;
    case WM_LBUTTONDBLCLK: tooltip::dismiss(this); if (!passive_ && !textinput::holdsFocus(this)) SetFocus(h); mouse(CU_MOUSE_DOUBLE, lp, wp, CU_BUTTON_LEFT); return 0;
    case WM_RBUTTONDBLCLK: tooltip::dismiss(this); if (!passive_ && !textinput::holdsFocus(this)) SetFocus(h); mouse(CU_MOUSE_DOWN, lp, wp, CU_BUTTON_RIGHT); return 0;
    case WM_MBUTTONDBLCLK: tooltip::dismiss(this); mouse(CU_MOUSE_DOWN, lp, wp, CU_BUTTON_MIDDLE); return 0;
    case WM_CAPTURECHANGED:
        if ((HWND)lp != h && !releasing_) mouse(CU_MOUSE_CAPTURE_LOST, 0, 0, 0);
        return 0;
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
        LayoutBatchScope batch(this);
        tooltip::dismiss(this);
        POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(h, &p);
        float d = GET_WHEEL_DELTA_WPARAM(wp) / (float)WHEEL_DELTA;
        mouse(CU_MOUSE_WHEEL, MAKELPARAM(p.x, p.y), wp, 0, msg == WM_MOUSEWHEEL ? d : 0, msg == WM_MOUSEHWHEEL ? d : 0);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            // Passed up from a child window (an embedded plug-in): its own cursor, not ours.
            if ((HWND)wp != h) return FALSE;
            static const LPCWSTR ids[] = { IDC_ARROW, IDC_HAND, IDC_IBEAM, IDC_SIZENS, IDC_SIZEWE, IDC_SIZENWSE };
            SetCursor(LoadCursor(nullptr, ids[(cursor_ >= 0 && cursor_ < 6) ? cursor_ : 0]));
            return TRUE;
        }
        break;
    case WM_ACTIVATE:
        // a popup closes when the user clicks anywhere else (posted: never destroy
        // the window from inside the activation change itself)
        if (popup_ && LOWORD(wp) == WA_INACTIVE) {
            HWND to = (HWND)lp;
            if (to && GetWindow(to, GW_OWNER) == h) break;     // our own sub-popup (Preset menu): stay open
            PostMessageW(h, kMsgClosePopup, 0, 0);
            // a sub-popup losing to anything but its parent popup closes the parent too
            HWND own = GetWindow(h, GW_OWNER);
            wchar_t cn[32]{};
            if (own && own != to && GetClassNameW(own, cn, 32) && isPopupClass(cn))
                PostMessageW(own, kMsgClosePopup, 0, 0);
        }
        break;
    case kMsgClosePopup: closePopup(); return 0;
    case kMsgPopupKey: sendKey({ 1, (uint32_t)wp, 0, 0 }); return 0;
    case kMsgHostedCheck:
        if (auto hook = b_->hostedCheck ? b_->hostedCheck : g_hostedHook; hwnd_ && frame_ && hostedChecks_ && hook) hook(this, true);
        return 0;
    case WM_GETDLGCODE: return DLGC_WANTALLKEYS | DLGC_WANTCHARS;
    case WM_SETFOCUS:
        if (textinput::returning(this)) return 0;          // back from its own text input sink: the class never lost it
        if (inDtor_ || removing_ || quiet_) return 0;       // going (the sink left it): no focus news for its class
        if (g_childHooks.onFocus) g_childHooks.onFocus(this);
        sendFocus(true);
        return 0;
    case WM_KILLFOCUS:
        tooltip::dismiss(this);
        if (!textinput::isSinkOf(this, (HWND)wp)) sendFocus(false);   // to its text input sink: still the class's
        return 0;
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYDOWN:
    case WM_SYSKEYUP: {
        bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
        if (msg == WM_KEYDOWN) tooltip::dismiss(this);
        bool consumed = false;
        if ((msg == WM_KEYDOWN || msg == WM_KEYUP) && cls().key) {
            CuKeyEvent e{ down, (uint32_t)wp, 0, modifiers() };
            consumed = sendKey(e);
        }
        if (window_) {
            // A key the class did not consume is a key command for Cubase. A press the class consumed keeps its release
            // (and its auto-repeats) from Cubase too. Alt+F4 stays ours (it closes this window).
            bool& held = keyConsumed_[wp & 0xFF];
            if (consumed || (!down && held)) {
                held = down;
                return 0;
            }
            held = false;
            bool altF4 = (msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP) && wp == VK_F4;
            if (!altF4 && g_childHooks.forwardKey && g_childHooks.forwardKey(this, msg, wp, lp)) return 0;
        } else if (consumed) {
            return 0;
        }
        if (popup_ && msg == WM_KEYDOWN && wp == VK_ESCAPE) { closePopup(); return 0; }
        break;
    }
    case WM_SYSCHAR:
    case WM_SYSDEADCHAR:
        // Window canvas: the character of an Alt+key (a key command for Cubase, window-key forwarding above), not a menu key.
        if (window_ && wp != VK_SPACE) return 0;
        break;
    case WM_CHAR:
        if (sendChar((wchar_t)wp)) return 0;
        break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// ------------------------------------------------------------------ render
void Canvas::ensureTarget()
{
    if (hwndRt_ || !g_d2d || !hwnd_) return;
    RECT rc; GetClientRect(hwnd_, &rc);
    UINT dpi = GetDpiForWindow(hwnd_);
    auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), (float)dpi, (float)dpi);
    // DWM composites HWND targets with VSync already; IMMEDIATE avoids blocking EndDraw() on the vblank while scrolling/dragging.
    auto hprops = D2D1::HwndRenderTargetProperties(hwnd_, D2D1::SizeU(rc.right, rc.bottom), D2D1_PRESENT_OPTIONS_IMMEDIATELY);
    if (FAILED(g_d2d->CreateHwndRenderTarget(props, hprops, &hwndRt_))) { hwndRt_ = nullptr; return; }
    hwndRt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    if (FAILED(hwndRt_->CreateSolidColorBrush(D2D1::ColorF(0), &hwndBrush_))) {
        hwndBrush_ = nullptr;
        hwndRt_->Release();
        hwndRt_ = nullptr;
        return;
    }
    rt_ = hwndRt_;
    brush_ = hwndBrush_;
}

void Canvas::releaseTarget()
{
    // Only clear active rt_/brush_ when they point at the window target so a
    // re-entrant release during renderOffscreen() keeps the offscreen target alive.
    bool active = (rt_ == hwndRt_);
    for (ImageBitmap& b : images_) b.bmp->Release();
    images_.clear();
    if (hwndBrush_) { hwndBrush_->Release(); hwndBrush_ = nullptr; }
    if (hwndRt_) { hwndRt_->Release(); hwndRt_ = nullptr; }
    if (active) { rt_ = nullptr; brush_ = nullptr; }
}

HRESULT Canvas::drawFrame()
{
    ID2D1RenderTarget* t = rt_;
    if (!t) { clipDepth_ = 0; inPaint_ = false; return E_FAIL; }
    t->AddRef();
    clipDepth_ = 0;
    t->SetTransform(D2D1::Matrix3x2F::Identity());
    t->Clear(col(style::color(CU_COL_BACKGROUND)));
    LARGE_INTEGER fq{}, t0{}, t1{}, t2{};
    QueryPerformanceFrequency(&fq);
    QueryPerformanceCounter(&t0);
    inPaint_ = true;
    if (cls().paint) callMod(b_->codeOwner(), "canvas paint", [&] { cls().paint(cls().user, (CuCanvas)this); });   // a fault: its clips are popped below
    while (clipDepth_ > 0) {
        if (rt_) popClip();
        else { t->PopAxisAlignedClip(); --clipDepth_; }
    }
    inPaint_ = false;
    tooltip::paintVirtualOverlay(this, t, brush_, g_dw);
    QueryPerformanceCounter(&t1);
    HRESULT hr = t->EndDraw();
    QueryPerformanceCounter(&t2);
    lastPaintModMs_ = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)fq.QuadPart;
    lastPaintEndMs_ = (double)(t2.QuadPart - t1.QuadPart) * 1000.0 / (double)fq.QuadPart;
    t->Release();
    return hr;
}

void Canvas::paint()
{
    HWND h = hwnd_;
    PAINTSTRUCT ps;
    BeginPaint(h, &ps);
    if (drawing_ || inPaint_ || rt_ != hwndRt_) {
        // Defer re-entrant WM_PAINT (e.g. UpdateWindow or Present hook during BeginDraw..EndDraw)
        // after EndPaint so we don't nest BeginDraw or spin in a modal loop.
        deferredPaint_ = true;
        EndPaint(h, &ps);
        return;
    }
    LARGE_INTEGER fq{}, p0{}, p1{}, p2{};
    QueryPerformanceFrequency(&fq);
    QueryPerformanceCounter(&p0);
    ensureTarget();
    QueryPerformanceCounter(&p1);
    if (rt_) {
        drawing_ = true;
        rt_->BeginDraw();
        ++paintNo_;
        HRESULT hr = drawFrame();
        drawing_ = false;
        trimImages();
        QueryPerformanceCounter(&p2);
        double targetMs = (double)(p1.QuadPart - p0.QuadPart) * 1000.0 / (double)fq.QuadPart;
        double drawMs = (double)(p2.QuadPart - p1.QuadPart) * 1000.0 / (double)fq.QuadPart;
        if (!firstPaintLogged_ && hwnd_) {
            firstPaintLogged_ = true;
            RECT rc; GetClientRect(hwnd_, &rc);
            double sinceAttach = attachedQpc_ ? (double)(p2.QuadPart - attachedQpc_) * 1000.0 / (double)fq.QuadPart : -1.0;
            CU_LOGI("[%s] canvas first paint %ldx%ld visible=%d hr=%08lx (target=%.1fms mod=%.1fms endDraw=%.1fms total=%.1fms sinceAttach=%.1fms)",
                    b_->owner.c_str(), rc.right, rc.bottom, IsWindowVisible(hwnd_) ? 1 : 0, (unsigned long)hr,
                    targetMs, lastPaintModMs_, lastPaintEndMs_, targetMs + drawMs, sinceAttach);
        } else if (targetMs + drawMs >= 8.0) {
            CU_LOGD("[%s] perf canvas paint: total=%.1fms (target=%.1fms mod=%.1fms endDraw=%.1fms)",
                    b_->owner.c_str(), targetMs + drawMs, targetMs, lastPaintModMs_, lastPaintEndMs_);
        }
        if (hr == D2DERR_RECREATE_TARGET) {
            releaseTarget();
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);   // repaint on a fresh target
        }
    }
    if (hwnd_ == h) EndPaint(h, &ps);
    if (deferredPaint_ && hwnd_) {
        deferredPaint_ = false;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void Canvas::printClient(HDC hdc)
{
    if (!hdc || !hwnd_) return;
    std::vector<uint32_t> px;
    UINT w = 0, h = 0;
    const char* how = nullptr;
    if (!renderOffscreen(px, w, h, how) || !w || !h || px.empty()) {
        RECT rc{};
        if (GetClientRect(hwnd_, &rc)) {
            CuColor bg = style::color(CU_COL_BACKGROUND);
            HBRUSH br = CreateSolidBrush(RGB((bg >> 16) & 0xFF, (bg >> 8) & 0xFF, bg & 0xFF));
            if (br) { FillRect(hdc, &rc, br); DeleteObject(br); }
        }
        return;
    }
    for (uint32_t& p : px) p |= 0xFF000000u;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = (LONG)w;
    bi.bmiHeader.biHeight = -(LONG)h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    StretchDIBits(hdc, 0, 0, (int)w, (int)h, 0, 0, (int)w, (int)h,
                  px.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
}

void Canvas::setSuppressPrintClient(bool suppress) { g_suppressPrintClient = suppress; }
std::vector<Canvas*> Canvas::all() { return { g_all.begin(), g_all.end() }; }
bool Canvas::isAlive(Canvas* c) { return c && g_all.count(c) != 0; }
float Canvas::safeScale(Canvas* c)
{
    float s = c ? c->scale() : 1.f;
    return s > 0.1f ? s : 1.f;
}
float Canvas::monitorScaleForPoint(POINT pt)
{
    using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    static GetDpiForMonitorFn getDpiForMon = []() -> GetDpiForMonitorFn {
        HMODULE shcore = LoadLibraryW(L"shcore.dll");
        return shcore ? reinterpret_cast<GetDpiForMonitorFn>(GetProcAddress(shcore, "GetDpiForMonitor")) : nullptr;
    }();
    if (getDpiForMon) {
        if (HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST)) {
            UINT dx = 0, dy = 0;
            if (SUCCEEDED(getDpiForMon(mon, 0 /*MDT_EFFECTIVE_DPI*/, &dx, &dy)) && dx > 0) {
                float s = dx / 96.f;
                return s > 0.1f ? s : 1.f;
            }
        }
    }
    UINT sysDpi = GetDpiForSystem();
    float s = sysDpi ? sysDpi / 96.f : 1.f;
    return s > 0.1f ? s : 1.f;
}
Canvas* Canvas::topHost(Canvas* c)
{
    if (!c || !c->hwnd()) return nullptr;
    Canvas* cur = c;
    for (int hop = 0; hop < 8 && cur; ++hop) {
        if (cur->frame()) return cur;
        HWND par = GetParent(cur->hwnd());
        if (!par) break;
        wchar_t cls[64]{};
        if (!GetClassNameW(par, cls, 64) || wcscmp(cls, L"CubaysCanvas") != 0) break;
        cur = reinterpret_cast<Canvas*>(GetWindowLongPtrW(par, GWLP_USERDATA));
    }
    return nullptr;
}

// One more frame of the mod's paint into an offscreen target. Drawing goes through rt_ / brush_, so both are
// swapped for the frame and put back. "gpu": a second device context on the window target's own Direct2D
// device, so rasterisation and text antialiasing are the ones on screen; "wic": software fallback.
bool Canvas::renderOffscreen(std::vector<uint32_t>& px, UINT& w, UINT& h, const char*& how)
{
    how = "none";
    w = 0; h = 0;
    px.clear();
    if (!hwnd_ || drawing_ || inPaint_ || rt_ != hwndRt_) return false;
    ensureTarget();
    if (!hwndRt_) return false;
    D2D1_SIZE_U sz = hwndRt_->GetPixelSize();
    if (!sz.width || !sz.height) return false;
    float dx = 96, dy = 96;
    hwndRt_->GetDpi(&dx, &dy);
    w = sz.width; h = sz.height;
    px.assign((size_t)w * h, 0);

    auto frame = [&](ID2D1RenderTarget* t) -> HRESULT {
        ID2D1SolidColorBrush* b = nullptr;
        HRESULT hr = t->CreateSolidColorBrush(D2D1::ColorF(0), &b);
        if (FAILED(hr)) return hr;
        t->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        rt_ = t; brush_ = b;
        drawing_ = true;
        t->BeginDraw();
        hr = drawFrame();
        drawing_ = false;
        rt_ = hwndRt_; brush_ = hwndBrush_;
        b->Release();
        return hr;
    };

    bool ok = false;
    ID2D1DeviceContext* winDc = nullptr;
    ID2D1Device* dev = nullptr;
    ID2D1DeviceContext* dc = nullptr;
    ID2D1Bitmap1* target = nullptr;
    ID2D1Bitmap1* cpu = nullptr;
    const auto fmt = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
    if (SUCCEEDED(hwndRt_->QueryInterface(__uuidof(ID2D1DeviceContext), (void**)&winDc)) &&
        (winDc->GetDevice(&dev), dev) &&
        SUCCEEDED(dev->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc)) &&
        SUCCEEDED(dc->CreateBitmap(sz, nullptr, 0, D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, fmt, dx, dy), &target)) &&
        SUCCEEDED(dc->CreateBitmap(sz, nullptr, 0,
                  D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, fmt, dx, dy), &cpu))) {
        dc->SetDpi(dx, dy);
        dc->SetTarget(target);
        HRESULT fhr = frame(dc);
        if (fhr == D2DERR_RECREATE_TARGET) {
            releaseTarget();
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }
        if (SUCCEEDED(fhr) && SUCCEEDED(cpu->CopyFromBitmap(nullptr, target, nullptr))) {
            D2D1_MAPPED_RECT m{};
            if (SUCCEEDED(cpu->Map(D2D1_MAP_OPTIONS_READ, &m))) {
                for (UINT y = 0; y < h; ++y) memcpy(&px[(size_t)y * w], m.bits + (size_t)y * m.pitch, (size_t)w * 4);
                cpu->Unmap();
                ok = true; how = "gpu";
            }
        }
        dc->SetTarget(nullptr);
    }
    if (cpu) cpu->Release();
    if (target) target->Release();
    if (dc) dc->Release();
    if (dev) dev->Release();
    if (winDc) winDc->Release();

    // Do not invoke paint a second time via WIC if the GPU pass detached the window.
    if (!ok && hwnd_) {
        IWICImagingFactory* wic = nullptr;
        IWICBitmap* bmp = nullptr;
        ID2D1RenderTarget* t = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
            SUCCEEDED(wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bmp)) &&
            SUCCEEDED(g_d2d->CreateWicBitmapRenderTarget(bmp, D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                      fmt, dx, dy), &t)) &&
            SUCCEEDED(frame(t))) {
            ok = SUCCEEDED(bmp->CopyPixels(nullptr, w * 4, w * h * 4, (BYTE*)px.data()));
            if (ok) how = "wic";
        }
        if (t) t->Release();
        if (bmp) bmp->Release();
        if (wic) wic->Release();
    }

    if (deferredPaint_ && hwnd_) {
        deferredPaint_ = false;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    if (!ok) { px.clear(); w = 0; h = 0; }
    return ok;
}

ID2D1SolidColorBrush* Canvas::brush(CuColor c)
{
    if (brush_) brush_->SetColor(col(c));
    return brush_;
}

IDWriteTextFormat* Canvas::format(CuFontRole f)
{
    if (f < 0 || f >= CU_FONT_COUNT) f = CU_FONT_LABEL;
    if (f == CU_FONT_ICON) return iconFormat(style::font(CU_FONT_ICON).size);
    if (!formats_[f] && g_dw) {
        const auto& fd = style::font(f);
        g_dw->CreateTextFormat(fd.face.c_str(), nullptr, fd.bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                               DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, fd.size, L"", &formats_[f]);
        if (formats_[f]) {
            formats_[f]->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            formats_[f]->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
            IDWriteInlineObject* ell = nullptr;
            g_dw->CreateEllipsisTrimmingSign(formats_[f], &ell);
            formats_[f]->SetTrimming(&trim, ell);
            if (ell) ell->Release();
        }
    }
    return formats_[f];
}

IDWriteTextFormat* Canvas::iconFormat(float size)
{
    for (auto& p : iconFormats_) if (std::fabs(p.first - size) < 0.01f) return p.second;
    IDWriteTextFormat* f = nullptr;
    if (g_dw) g_dw->CreateTextFormat(g_iconFamily.empty() ? style::iconFontFamily().c_str() : g_iconFamily.c_str(),
                                     g_iconCollection, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                     DWRITE_FONT_STRETCH_NORMAL, size, L"", &f);
    if (!f) return nullptr;
    f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    iconFormats_.push_back({ size, f });
    return f;
}

void Canvas::fillRect(CuRect r, CuColor c, float radius)
{
    if (!inPaint_ || !rt_ || !brush_) return;
    if (radius > 0) rt_->FillRoundedRectangle(D2D1::RoundedRect(rf(r), radius, radius), brush(c));
    else rt_->FillRectangle(rf(r), brush(c));
}

void Canvas::strokeRect(CuRect r, CuColor c, float radius, float width)
{
    if (!inPaint_ || !rt_ || !brush_) return;
    // inset by half the stroke so it stays inside r
    CuRect i{ r.x + width / 2, r.y + width / 2, r.w - width, r.h - width };
    if (radius > 0) rt_->DrawRoundedRectangle(D2D1::RoundedRect(rf(i), radius, radius), brush(c), width);
    else rt_->DrawRectangle(rf(i), brush(c), width);
}

void Canvas::line(CuPoint a, CuPoint b, CuColor c, float width)
{
    if (!inPaint_ || !rt_ || !brush_) return;
    rt_->DrawLine({ a.x, a.y }, { b.x, b.y }, brush(c), width);
}

void Canvas::arc(CuPoint ctr, float radius, float startDeg, float sweepDeg, CuColor c, float width)
{
    if (!inPaint_ || !rt_ || !brush_ || std::fabs(sweepDeg) < 0.01f) return;
    if (std::fabs(sweepDeg) >= 359.9f) { circle(ctr, radius, c, false, width); return; }
    auto pt = [&](float deg) {
        float a = (deg - 90.f) * 3.14159265f / 180.f;
        return D2D1::Point2F(ctr.x + radius * std::cos(a), ctr.y + radius * std::sin(a));
    };
    ID2D1PathGeometry* g = nullptr;
    ID2D1GeometrySink* s = nullptr;
    if (FAILED(g_d2d->CreatePathGeometry(&g))) return;
    if (SUCCEEDED(g->Open(&s))) {
        s->BeginFigure(pt(startDeg), D2D1_FIGURE_BEGIN_HOLLOW);
        s->AddArc(D2D1::ArcSegment(pt(startDeg + sweepDeg), D2D1::SizeF(radius, radius), 0,
                                   sweepDeg > 0 ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
                                   std::fabs(sweepDeg) > 180.f ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
        s->EndFigure(D2D1_FIGURE_END_OPEN);
        s->Close();
        s->Release();
        rt_->DrawGeometry(g, brush(c), width, g_roundStroke);
    }
    g->Release();
}

void Canvas::circle(CuPoint c0, float radius, CuColor c, bool filled, float width)
{
    if (!inPaint_ || !rt_ || !brush_) return;
    auto e = D2D1::Ellipse({ c0.x, c0.y }, radius, radius);
    if (filled) rt_->FillEllipse(e, brush(c));
    else rt_->DrawEllipse(e, brush(c), width);
}

void Canvas::text(CuRect r, const char* utf8, CuFontRole f, CuColor c, CuAlign a)
{
    if (!inPaint_ || !rt_ || !brush_ || !utf8) return;
    IDWriteTextFormat* fmt = format(f);
    if (!fmt) return;
    if (f != CU_FONT_ICON)
        fmt->SetTextAlignment(a == CU_ALIGN_CENTER ? DWRITE_TEXT_ALIGNMENT_CENTER
                            : a == CU_ALIGN_RIGHT ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
    std::wstring w = w8(utf8);
    rt_->DrawText(w.c_str(), (UINT32)w.size(), fmt, rf(r), brush(c), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void Canvas::textRotated(CuRect r, const char* utf8, CuFontRole f, CuColor c)
{
    if (!inPaint_ || !rt_ || !brush_) return;
    D2D1::Matrix3x2F old;
    rt_->GetTransform(&old);
    // rotate -90 about the rect's bottom-left corner; text runs bottom-to-top
    D2D1::Matrix3x2F m = D2D1::Matrix3x2F::Rotation(-90.f, D2D1::Point2F(r.x, r.y + r.h)) * old;
    rt_->SetTransform(m);
    text({ r.x, r.y + r.h, r.h, r.w }, utf8, f, c, CU_ALIGN_LEFT);
    rt_->SetTransform(old);
}

void Canvas::icon(CuRect r, uint32_t glyph, CuColor c, float size)
{
    if (!inPaint_ || !rt_ || !brush_ || !glyph) return;
    IDWriteTextFormat* fmt = iconFormat(size > 0 ? size : style::font(CU_FONT_ICON).size);
    if (!fmt) return;
    std::wstring s = glyphString(glyph);
    rt_->DrawText(s.c_str(), (UINT32)s.size(), fmt, rf(r), brush(c), D2D1_DRAW_TEXT_OPTIONS_NONE);
}

bool Canvas::image(const CanvasImage& im, CuRect dst, float opacity)
{
    if (!painting()) return false;
    const bool keep = rt_ == hwndRt_;
    ID2D1Bitmap* bmp = nullptr;
    if (keep) {
        for (ImageBitmap& b : images_) {
            if (b.id != im.id || b.frame != im.frame || b.level != im.level) continue;
            b.lastPaint = paintNo_;
            bmp = b.bmp;
            break;
        }
    }
    const bool cached = bmp != nullptr;
    if (!cached && FAILED(rt_->CreateBitmap(D2D1::SizeU(im.w, im.h), im.px, im.w * 4,
                          D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &bmp)))
        return false;
    if (keep && !cached) images_.push_back({ im.id, im.frame, im.level, bmp, (uint64_t)im.w * im.h * 4, paintNo_ });
    const D2D1_RECT_F to = rf(dst), from = D2D1::RectF(0, 0, im.srcW, im.srcH);
    // Averages when the picture gets smaller; with premultiplied pixels no edge gets darker or lighter than its two sides.
    ID2D1DeviceContext* dc = nullptr;
    if (SUCCEEDED(rt_->QueryInterface(__uuidof(ID2D1DeviceContext), (void**)&dc))) {
        dc->DrawBitmap(bmp, &to, opacity, D2D1_INTERPOLATION_MODE_MULTI_SAMPLE_LINEAR, &from);
        dc->Release();
    } else rt_->DrawBitmap(bmp, to, opacity, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, from);
    if (!keep) bmp->Release();                          // Direct2D holds it until the frame is drawn
    return true;
}

// After a paint: the bitmaps it did not draw go, the oldest first, until the rest is small.
void Canvas::trimImages()
{
    uint64_t idle = 0;
    for (const ImageBitmap& b : images_) if (b.lastPaint != paintNo_) idle += b.bytes;
    while (idle > kImageBitmapBytes) {
        auto old = std::min_element(images_.begin(), images_.end(),
                                    [](const ImageBitmap& a, const ImageBitmap& b) { return a.lastPaint < b.lastPaint; });
        idle -= old->bytes;
        old->bmp->Release();
        images_.erase(old);
    }
}

void Canvas::dropImage(uint64_t id)
{
    for (Canvas* c : g_all)
        std::erase_if(c->images_, [&](const ImageBitmap& b) { if (b.id == id) b.bmp->Release(); return b.id == id; });
}

float Canvas::measure(const char* utf8, CuFontRole f)
{
    IDWriteTextFormat* fmt = format(f);
    if (!fmt || !g_dw || !utf8) return 0;
    // text() leaves its alignment on the shared format; trailing alignment in the 10000 DIP layout box below
    // loses float precision and the width comes back a hair short, so a box of exactly that width trims.
    if (f != CU_FONT_ICON) fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    std::wstring w = w8(utf8);
    IDWriteTextLayout* l = nullptr;
    if (FAILED(g_dw->CreateTextLayout(w.c_str(), (UINT32)w.size(), fmt, 10000.f, 100.f, &l))) return 0;
    DWRITE_TEXT_METRICS m{};
    l->GetMetrics(&m);
    l->Release();
    return m.widthIncludingTrailingWhitespace;
}

void Canvas::pushClip(CuRect r)
{
    if (!inPaint_ || !rt_) return;
    rt_->PushAxisAlignedClip(rf(r), D2D1_ANTIALIAS_MODE_ALIASED);
    ++clipDepth_;
}

void Canvas::popClip()
{
    if (!rt_ || clipDepth_ <= 0) return;
    rt_->PopAxisAlignedClip();
    --clipDepth_;
}

void Canvas::invalidate()
{
    if (!hwnd_) return;
    InvalidateRect(hwnd_, nullptr, FALSE);
    if (batchPaintOnInvDepth_ > 0) batchInvalidated_ = true;
}
void Canvas::captureMouse(bool on)
{
    if (!hwnd_) return;
    if (on) { SetCapture(hwnd_); return; }
    if (GetCapture() != hwnd_) return;
    // ReleaseCapture sends WM_CAPTURECHANGED synchronously; CU_MOUSE_CAPTURE_LOST means
    // "taken away" (SDK), so our own release must not report it (a handler that
    // releases on MOUSE_UP would otherwise see its drag state reset under it)
    releasing_ = true;
    ReleaseCapture();
    releasing_ = false;
}
void Canvas::focus() { if (hwnd_ && !textinput::holdsFocus(this)) SetFocus(hwnd_); }

bool Canvas::sendChar(wchar_t u)
{
    if (u >= 0xD800 && u <= 0xDBFF) { highSurrogate_ = u; return true; }   // wait for the pair
    uint32_t cp = u;
    if (u >= 0xDC00 && u <= 0xDFFF) {
        if (!highSurrogate_) return true;                                  // lone low half
        cp = 0x10000 + (((uint32_t)highSurrogate_ - 0xD800) << 10) + (u - 0xDC00);
    }
    highSurrogate_ = 0;
    if (!cls().key || cp < 32) return false;
    CuKeyEvent e{ 1, 0, cp, modifiers() };
    return sendKey(e);
}

bool Canvas::textInputKey(UINT msg, WPARAM wp, LPARAM)
{
    if (!hwnd_ || inDtor_) return false;
    Pin pin(this);                        // the class may drop the last host reference
    if (msg == WM_CHAR) return sendChar((wchar_t)wp);
    if (msg != WM_KEYDOWN && msg != WM_KEYUP) return false;
    if (msg == WM_KEYDOWN) tooltip::dismiss(this);
    if (!cls().key) return false;
    CuKeyEvent e{ msg == WM_KEYDOWN, (uint32_t)wp, 0, modifiers() };
    return sendKey(e);
}

void Canvas::textInputEnded()
{
    if (!hwnd_ || inDtor_ || quiet_) return;
    Pin pin(this);
    sendFocus(false);
}
void Canvas::setTooltip(const char* utf8, const CuRect* anchorDip) { tooltip::set(this, utf8, anchorDip); }

} // namespace cucu
