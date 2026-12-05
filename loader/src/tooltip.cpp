#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include "canvas.h"
#include "log.h"
#include "runtime.h"
#include "style.h"
#include "tooltip.h"

namespace cucu::tooltip {

namespace {

constexpr wchar_t kTooltipClass[] = L"CubaysTooltip";

// Visual & timing constants (Cubase 16 UToolTipHandler / TipExView `0x471eec0`, `0x36c2780`,
// `0x36c31d0`, `0x36c5f50`, pixel-verified against live Cubase 16 tooltips):
// flat borderless COLOR_INFOBK (#FFFFE1 / 255,255,225) fill, COLOR_INFOTEXT (#000000) text,
// spacing 3,2,3,2 DIP, 21 DIP single-line / 38 DIP two-line height, radius 0, no drop shadow.
constexpr ULONGLONG kHoverDelayMs  = 500;     // UToolTipHandler+0xB0 = 500 ms
constexpr ULONGLONG kAutoHideMs    = 30000;   // UToolTipHandler+0xB4 = 30000 ms
constexpr float kPadX              = 3.f;     // TipExView spacing="3,2,3,2"
constexpr float kPadY              = 2.f;     // TipExView spacing="3,2,3,2"
constexpr float kMinTipH           = 21.f;    // Live Cubase 16 single-line tooltip height (21 DIP)
constexpr float kMaxTextW          = 400.f;   // TipExView maxwidth="400"
constexpr float kCornerRadius      = 0.f;     // SteinbergWindowClass, no DWM rounding
constexpr float kCursorOffsetYDip  = 10.f;    // 0x36c31d0: cursor.y + 10
constexpr float kFlipCursorGapDip  = 3.f;     // 0x36c31d0: cursor.y - tipH - 3
constexpr CuFontRole kTooltipFont  = CU_FONT_LABEL;

CuColor sysColorArgb(int sysIndex, CuColor fallback)
{
    COLORREF c = GetSysColor(sysIndex);
    if (c == 0 && sysIndex == COLOR_INFOBK) return fallback;
    return 0xFF000000u | ((uint32_t)GetRValue(c) << 16) | ((uint32_t)GetGValue(c) << 8) | (uint32_t)GetBValue(c);
}

ID2D1Factory* g_d2d = nullptr;
IDWriteFactory5* g_dw = nullptr;
IDWriteTextFormat* g_fmt = nullptr;
std::wstring g_fmtFace;
float g_fmtSize = 0.f;
bool g_fmtBold = false;

std::once_flag g_classOnce;
bool g_virtualMode = false;
bool g_shutDown = false;

HWND g_hwnd = nullptr;
ID2D1HwndRenderTarget* g_rt = nullptr;
ID2D1SolidColorBrush* g_brush = nullptr;
UINT g_dpi = 96;

// State machine (UI thread only)
Canvas* g_owner = nullptr;
std::string g_text;
bool g_hasAnchor = false;
CuRect g_anchor{};

bool g_pending = false;
ULONGLONG g_pendingSince = 0;
bool g_shown = false;
ULONGLONG g_shownSince = 0;

// Dismissed target: suppresses re-pop on the exact same control after click/key/wheel
// until the target changes or the pointer leaves.
Canvas* g_dismissedOwner = nullptr;
std::string g_dismissedText;
bool g_dismissedHasAnchor = false;
CuRect g_dismissedAnchor{};

// Computed DIP size of the currently shown tooltip
float g_tipW = 0.f;
float g_tipH = 0.f;

D2D1_COLOR_F d2dCol(CuColor c)
{
    return D2D1::ColorF(((c >> 16) & 0xFF) / 255.f, ((c >> 8) & 0xFF) / 255.f,
                        (c & 0xFF) / 255.f, ((c >> 24) & 0xFF) / 255.f);
}

std::wstring widenUtf8(const std::string& s)
{
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n > 0 ? (size_t)n : 0, L' ');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

bool rectEq(const CuRect& a, const CuRect& b)
{
    return std::fabs(a.x - b.x) < 0.25f && std::fabs(a.y - b.y) < 0.25f &&
           std::fabs(a.w - b.w) < 0.25f && std::fabs(a.h - b.h) < 0.25f;
}

IDWriteTextFormat* ensureFormat(IDWriteFactory5* dw)
{
    if (!dw) return nullptr;
    const auto& fd = style::font(kTooltipFont);
    if (g_fmt && g_fmtFace == fd.face && std::fabs(g_fmtSize - fd.size) < 0.01f && g_fmtBold == fd.bold)
        return g_fmt;
    if (g_fmt) { g_fmt->Release(); g_fmt = nullptr; }
    dw->CreateTextFormat(fd.face.c_str(), nullptr,
                         fd.bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                         DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, fd.size, L"", &g_fmt);
    if (g_fmt) {
        g_fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        g_fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        g_fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        g_fmtFace = fd.face;
        g_fmtSize = fd.size;
        g_fmtBold = fd.bold;
    }
    return g_fmt;
}

bool measureTip(IDWriteFactory5* dw, const std::string& utf8, float& outW, float& outH)
{
    outW = 0.f; outH = 0.f;
    IDWriteTextFormat* fmt = ensureFormat(dw);
    if (!fmt || !dw || utf8.empty()) return false;
    std::wstring w = widenUtf8(utf8);
    IDWriteTextLayout* layout = nullptr;
    if (FAILED(dw->CreateTextLayout(w.c_str(), (UINT32)w.size(), fmt, kMaxTextW, 1000.f, &layout)))
        return false;
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    layout->Release();
    outW = std::ceil(m.widthIncludingTrailingWhitespace) + 2.f * kPadX + 1.f;
    outH = std::max(kMinTipH, std::ceil(m.height) + 2.f * kPadY + 1.f);
    return outW > 2.f && outH > 2.f;
}

void paintTipBox(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, IDWriteFactory5* dw,
                 const std::string& utf8, float ox, float oy, float w, float h)
{
    if (!rt || !brush || !dw || utf8.empty() || w <= 0.f || h <= 0.f) return;
    IDWriteTextFormat* fmt = ensureFormat(dw);
    if (!fmt) return;

    // Live Cubase 16 TipExView uses Windows tooltip palette (COLOR_INFOBK #FFFFE1,
    // COLOR_INFOTEXT #000000) with no border and square corners.
    CuColor bg  = sysColorArgb(COLOR_INFOBK, 0xFFFFFFE1u);
    CuColor ink = sysColorArgb(COLOR_INFOTEXT, 0xFF000000u);

    D2D1_RECT_F fillR = D2D1::RectF(ox, oy, ox + w, oy + h);

    brush->SetColor(d2dCol(bg));
    if (kCornerRadius > 0.f)
        rt->FillRoundedRectangle(D2D1::RoundedRect(fillR, kCornerRadius, kCornerRadius), brush);
    else
        rt->FillRectangle(fillR, brush);

    std::wstring wtxt = widenUtf8(utf8);
    IDWriteTextLayout* layout = nullptr;
    float textW = std::max(1.f, w - 2.f * kPadX);
    float textH = std::max(1.f, h - 2.f * kPadY);
    if (SUCCEEDED(dw->CreateTextLayout(wtxt.c_str(), (UINT32)wtxt.size(), fmt, textW, textH, &layout))) {
        brush->SetColor(d2dCol(ink));
        rt->DrawTextLayout(D2D1::Point2F(ox + kPadX, oy + kPadY), layout, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        layout->Release();
    }
}

void releaseTarget()
{
    if (g_brush) { g_brush->Release(); g_brush = nullptr; }
    if (g_rt) { g_rt->Release(); g_rt = nullptr; }
}

void ensureTarget()
{
    if (g_rt || !g_d2d || !g_hwnd) return;
    RECT rc{};
    GetClientRect(g_hwnd, &rc);
    if (rc.right <= 0 || rc.bottom <= 0) return;
    UINT dpi = GetDpiForWindow(g_hwnd);
    g_dpi = dpi ? dpi : 96;
    auto props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        (float)g_dpi, (float)g_dpi);
    auto hprops = D2D1::HwndRenderTargetProperties(
        g_hwnd, D2D1::SizeU((UINT32)rc.right, (UINT32)rc.bottom), D2D1_PRESENT_OPTIONS_NONE);
    if (FAILED(g_d2d->CreateHwndRenderTarget(props, hprops, &g_rt))) { g_rt = nullptr; return; }
    g_rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    if (FAILED(g_rt->CreateSolidColorBrush(D2D1::ColorF(0), &g_brush))) {
        g_brush = nullptr;
        g_rt->Release();
        g_rt = nullptr;
    }
}

void paintWindow()
{
    if (!g_hwnd) return;
    PAINTSTRUCT ps{};
    BeginPaint(g_hwnd, &ps);
    ensureTarget();
    if (g_rt && g_brush && g_shown && !g_text.empty()) {
        RECT rc{};
        GetClientRect(g_hwnd, &rc);
        float sc = g_dpi ? g_dpi / 96.f : 1.f;
        float wDip = rc.right / sc;
        float hDip = rc.bottom / sc;
        g_rt->BeginDraw();
        g_rt->SetTransform(D2D1::Matrix3x2F::Identity());
        paintTipBox(g_rt, g_brush, g_dw, g_text, 0.f, 0.f, wDip, hDip);
        HRESULT hr = g_rt->EndDraw();
        if (hr == D2DERR_RECREATE_TARGET) {
            releaseTarget();
            InvalidateRect(g_hwnd, nullptr, FALSE);
        }
    }
    EndPaint(g_hwnd, &ps);
}

LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_NCHITTEST:     return HTTRANSPARENT;
    case WM_ERASEBKGND:    return 1;
    case WM_PAINT:         paintWindow(); return 0;
    case WM_SIZE:
        if (g_rt && LOWORD(lp) > 0 && HIWORD(lp) > 0)
            g_rt->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp)));
        return 0;
    case WM_DPICHANGED: {
        g_dpi = HIWORD(wp) ? HIWORD(wp) : 96;
        releaseTarget();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_NCDESTROY:
        releaseTarget();
        if (g_hwnd == h) g_hwnd = nullptr;
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void ensureWindow(HWND ownerRoot)
{
    if (g_shutDown) return;
    std::call_once(g_classOnce, [] {
        WNDCLASSEXW wc{ sizeof wc };
        wc.style = 0; // Cubase UPopupWindow tooltip uses no CS_DROPSHADOW (0x39552e0 case 4)
        wc.lpfnWndProc = wndProc;
        wc.hInstance = selfModule();
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.lpszClassName = kTooltipClass;
        RegisterClassExW(&wc);
        style::onRolesChanged([] {
            if (g_hwnd && IsWindowVisible(g_hwnd)) InvalidateRect(g_hwnd, nullptr, FALSE);
        });
    });
    if (g_hwnd) return;
    g_hwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TRANSPARENT,
        kTooltipClass, L"", WS_POPUP | WS_CLIPCHILDREN,
        0, 0, 1, 1,
        ownerRoot, nullptr, selfModule(), nullptr);
}

void hideWindow()
{
    bool wasShown = g_shown;
    g_shown = false;
    g_pending = false;
    if (g_hwnd && IsWindowVisible(g_hwnd)) ShowWindow(g_hwnd, SW_HIDE);
    if (g_virtualMode && wasShown && g_owner && Canvas::isAlive(g_owner))
        g_owner->invalidate();
}

bool ownerEligibleForPopup(Canvas* owner)
{
    if (g_virtualMode) return true;
    if (!owner || !Canvas::isAlive(owner) || !owner->visible()) return false;
    HWND ownerHwnd = owner->hwnd();
    if (!ownerHwnd) return false;
    if (HWND fg = GetForegroundWindow()) {
        DWORD fgPid = 0;
        GetWindowThreadProcessId(fg, &fgPid);
        if (fgPid && fgPid != GetCurrentProcessId()) return false;
    }
    POINT cur{};
    if (GetCursorPos(&cur)) {
        HWND under = WindowFromPoint(cur);
        if (under != ownerHwnd && under != g_hwnd) return false;
    }
    return true;
}

void showNow()
{
    if (g_shutDown || !g_owner || !Canvas::isAlive(g_owner) || g_text.empty() || !g_dw) {
        hideWindow();
        return;
    }
    if (!ownerEligibleForPopup(g_owner)) {
        clearForCanvas(g_owner);
        return;
    }
    float wDip = 0.f, hDip = 0.f;
    if (!measureTip(g_dw, g_text, wDip, hDip)) {
        hideWindow();
        return;
    }
    g_tipW = wDip;
    g_tipH = hDip;
    g_pending = false;
    g_shown = true;
    g_shownSince = GetTickCount64();

    if (g_virtualMode) {
        g_owner->invalidate();
        return;
    }

    HWND ownerHwnd = g_owner->hwnd();
    if (!ownerHwnd) { hideWindow(); return; }
    HWND root = GetAncestor(ownerHwnd, GA_ROOT);
    ensureWindow(root);
    if (!g_hwnd) { g_shown = false; return; }
    if (root && GetWindow(g_hwnd, GW_OWNER) != root)
        SetWindowLongPtrW(g_hwnd, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(root));

    float sc = Canvas::safeScale(g_owner);
    UINT targetDpi = (UINT)std::lround(sc * 96.f);
    if (targetDpi == 0) targetDpi = 96;
    if (targetDpi != g_dpi) {
        g_dpi = targetDpi;
        releaseTarget();
    }

    int pxW = std::max(1, (int)std::lround(wDip * sc));
    int pxH = std::max(1, (int)std::lround(hDip * sc));
    int curOffY = (int)std::lround(kCursorOffsetYDip * sc);
    int flipGap = (int)std::lround(kFlipCursorGapDip * sc);

    POINT cur{};
    bool hasCur = GetCursorPos(&cur) != FALSE;

    // Match Cubase UToolTipHandler::showTip (0x36c31d0):
    // x = cursor.x (or anchor left if no cursor); for small controls (h < 30 DIP),
    // y = max(cursor.y + 10, widget.bottom), flipping to widget.top - tipH near bottom edge.
    POINT refPt{};
    int x = 0, y = 0;
    int flipTopY = 0;
    bool canFlipAbove = false;

    if (g_hasAnchor) {
        POINT tl{ (LONG)std::lround(g_anchor.x * sc), (LONG)std::lround(g_anchor.y * sc) };
        POINT br{ (LONG)std::lround((g_anchor.x + g_anchor.w) * sc), (LONG)std::lround((g_anchor.y + g_anchor.h) * sc) };
        ClientToScreen(ownerHwnd, &tl);
        ClientToScreen(ownerHwnd, &br);
        bool curInsideAnchor = hasCur && cur.x >= tl.x && cur.x <= br.x && cur.y >= tl.y && cur.y <= br.y;
        bool smallCtrl = g_anchor.h < 30.f;
        x = curInsideAnchor ? cur.x : tl.x;
        if (smallCtrl) {
            y = curInsideAnchor ? std::max((int)(cur.y + curOffY), (int)br.y) : (int)br.y;
            flipTopY = tl.y - pxH;
        } else {
            y = curInsideAnchor ? (cur.y + curOffY) : (br.y);
            flipTopY = curInsideAnchor ? (cur.y - pxH - flipGap) : (tl.y - pxH);
        }
        canFlipAbove = true;
        refPt = curInsideAnchor ? cur : POINT{ (tl.x + br.x) / 2, (tl.y + br.y) / 2 };
    } else if (hasCur) {
        x = cur.x;
        y = cur.y + curOffY;
        flipTopY = cur.y - pxH - flipGap;
        canFlipAbove = true;
        refPt = cur;
    } else {
        RECT wr{};
        GetWindowRect(ownerHwnd, &wr);
        x = wr.left + 8;
        y = wr.top + 8;
        refPt = { x, y };
    }

    if (HMONITOR mon = MonitorFromPoint(refPt, MONITOR_DEFAULTTONEAREST)) {
        MONITORINFO mi{ sizeof mi };
        if (GetMonitorInfoW(mon, &mi)) {
            if (x + pxW >= mi.rcWork.right) x = mi.rcWork.right - pxW - 1;
            if (x < mi.rcWork.left) x = mi.rcWork.left;
            if (y + pxH >= mi.rcWork.bottom) {
                if (canFlipAbove && flipTopY >= mi.rcWork.top) y = flipTopY;
                else y = mi.rcWork.bottom - pxH - 1;
            }
            if (y < mi.rcWork.top) y = mi.rcWork.top;
        }
    }

    SetWindowPos(g_hwnd, HWND_TOPMOST, x, y, pxW, pxH, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(g_hwnd, nullptr, FALSE);
    UpdateWindow(g_hwnd);
}

void clearDismissed()
{
    g_dismissedOwner = nullptr;
    g_dismissedText.clear();
    g_dismissedHasAnchor = false;
    g_dismissedAnchor = {};
}

} // namespace

void setFactories(ID2D1Factory* d2d, IDWriteFactory5* dw)
{
    g_d2d = d2d;
    g_dw = dw;
}

void setVirtualMode(bool on)
{
    g_virtualMode = on;
    if (on && g_hwnd && IsWindowVisible(g_hwnd)) ShowWindow(g_hwnd, SW_HIDE);
}

void set(Canvas* canvas, const char* utf8, const CuRect* anchorDip)
{
    if (g_shutDown) return;
    if (!canvas || !utf8 || !*utf8) {
        if (!canvas || canvas == g_owner) {
            hideWindow();
            g_owner = nullptr;
            g_text.clear();
            g_hasAnchor = false;
            g_anchor = {};
        }
        if (!canvas || canvas == g_dismissedOwner) clearDismissed();
        return;
    }

    bool hasA = (anchorDip != nullptr &&
                 std::isfinite(anchorDip->x) && std::isfinite(anchorDip->y) &&
                 std::isfinite(anchorDip->w) && std::isfinite(anchorDip->h) &&
                 anchorDip->w >= 0.f && anchorDip->h >= 0.f);
    CuRect a = hasA ? *anchorDip : CuRect{};

    // Suppress re-pop on the exact target that was just dismissed by a click / key / wheel.
    if (canvas == g_dismissedOwner && g_dismissedText == utf8 &&
        g_dismissedHasAnchor == hasA && (!hasA || rectEq(g_dismissedAnchor, a))) {
        return;
    }
    clearDismissed();

    // Unchanged target: keep current pending/shown state untouched (no flicker / timer reset).
    if (canvas == g_owner && g_text == utf8 && g_hasAnchor == hasA && (!hasA || rectEq(g_anchor, a)))
        return;

    // Match Cubase UToolTipHandler (0x36c5f50): moving directly between tooltipped controls
    // while a tip is already open switches immediately (0 ms); leaving to empty resets delay.
    bool wasShown = g_shown;
    g_owner = canvas;
    g_text = utf8;
    g_hasAnchor = hasA;
    g_anchor = a;

    if (wasShown) {
        showNow();
    } else {
        g_pending = true;
        g_pendingSince = GetTickCount64();
        g_shown = false;
        if (g_hwnd && IsWindowVisible(g_hwnd)) ShowWindow(g_hwnd, SW_HIDE);
    }
}

void dismiss(Canvas* canvas)
{
    if (!canvas || canvas != g_owner) return;
    g_dismissedOwner = g_owner;
    g_dismissedText = g_text;
    g_dismissedHasAnchor = g_hasAnchor;
    g_dismissedAnchor = g_anchor;
    hideWindow();
    g_owner = nullptr;
    g_text.clear();
    g_hasAnchor = false;
    g_anchor = {};
}

void clearForCanvas(Canvas* canvas)
{
    if (!canvas) return;
    if (canvas == g_owner) {
        hideWindow();
        g_owner = nullptr;
        g_text.clear();
        g_hasAnchor = false;
        g_anchor = {};
    }
    if (canvas == g_dismissedOwner) clearDismissed();
}

void tick(Canvas* canvas)
{
    if (g_shutDown || !canvas || canvas != g_owner) return;
    if (!ownerEligibleForPopup(g_owner)) {
        clearForCanvas(canvas);
        return;
    }
    ULONGLONG now = GetTickCount64();
    if (g_pending && !g_shown) {
        if ((now - g_pendingSince) >= kHoverDelayMs) showNow();
        return;
    }
    if (g_shown && (now - g_shownSince) >= kAutoHideMs) {
        dismiss(canvas);
    }
}

void paintVirtualOverlay(Canvas* canvas, ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush,
                         IDWriteFactory5* dw)
{
    if (!g_virtualMode || !g_shown || canvas != g_owner || g_text.empty() || !rt || !brush || !dw)
        return;
    CuRect b = canvas->bounds();
    float w = g_tipW, h = g_tipH;
    if (w <= 0.f || h <= 0.f) {
        if (!measureTip(dw, g_text, w, h)) return;
    }
    float x = g_hasAnchor ? g_anchor.x : 8.f;
    float y = 8.f;
    if (g_hasAnchor) {
        if (g_anchor.h < 30.f) y = g_anchor.y + g_anchor.h + 2.f;
        else y = g_anchor.y + std::min(g_anchor.h * 0.5f + 16.f, g_anchor.h - h - 4.f);
    }
    if (x + w > b.w - 4.f) x = std::max(4.f, b.w - 4.f - w);
    if (x < 4.f) x = 4.f;
    if (y + h > b.h - 4.f) {
        if (g_hasAnchor && g_anchor.h < 30.f && g_anchor.y - h - 2.f >= 4.f)
            y = g_anchor.y - h - 2.f;
        else
            y = std::max(4.f, b.h - 4.f - h);
    }
    paintTipBox(rt, brush, dw, g_text, std::floor(x), std::floor(y), w, h);
}

void shutdown()
{
    g_shutDown = true;
    g_owner = nullptr;
    g_text.clear();
    g_hasAnchor = false;
    g_anchor = {};
    g_pending = false;
    g_shown = false;
    clearDismissed();
    releaseTarget();
    if (g_fmt) { g_fmt->Release(); g_fmt = nullptr; }
    g_fmtFace.clear();
    g_fmtSize = 0.f;
    g_fmtBold = false;
    g_d2d = nullptr;
    g_dw = nullptr;
    if (g_hwnd) {
        HWND h = g_hwnd;
        g_hwnd = nullptr;
        DestroyWindow(h);
    }
}

} // namespace cucu::tooltip
