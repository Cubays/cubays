#include "snapshot.h"
#include <windows.h>
#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string>
#include <vector>
#include "canvas.h"
#include "log.h"
#include "runtime.h"
#include "zone_logic.h"

#pragma comment(lib, "windowscodecs.lib")

namespace cucu::snapshot {

namespace {

constexpr wchar_t kRequest[] = L"Local\\CubaysSnapshot";
constexpr wchar_t kRequestWindows[] = L"Local\\CubaysSnapshotWindows";
constexpr wchar_t kDone[] = L"Local\\CubaysSnapshotDone";
constexpr int kKeep = 30;              // snapshot folders kept, oldest removed first
constexpr int kZoneMargin = 32;        // DIPs around a zone canvas in the screen grab (scaled by canvas scale)
constexpr int kPopupMargin = 8;

// Event name for this instance: CUBAYS_INSTANCE (set by the launcher of a second test Cubase) is appended as ".<ID>".
// The id is the first 8 letters/digits of the value, upper-cased (kernel object names are case-sensitive). Unset or empty
// keeps the plain name, and so does "A" (the owner's Cubase); a non-empty value without any letter/digit gets ".INVALID",
// never the plain names of A.
std::wstring instanceName(const wchar_t* base)
{
    DWORD n = GetEnvironmentVariableW(L"CUBAYS_INSTANCE", nullptr, 0);
    if (n <= 1) return base;                                   // not set, or empty
    std::wstring env(n, L'\0');
    DWORD got = GetEnvironmentVariableW(L"CUBAYS_INSTANCE", &env[0], n);
    env.resize(got < n ? got : n - 1);
    std::wstring id;
    for (wchar_t c : env)
        if (id.size() < 8 && iswalnum(c)) id += (wchar_t)towupper(c);
    if (id.empty()) {
        id = L"INVALID";
        CU_LOGW("snapshot: CUBAYS_INSTANCE has no letters or digits, using id %s", narrow(id).c_str());
    }
    if (id == L"A") return base;
    return std::wstring(base) + L"." + id;
}

HANDLE g_request = nullptr, g_requestWindows = nullptr, g_done = nullptr;
int g_ticker = 0;
bool g_pending = false;
bool g_pendingWindows = false;

struct Image {
    UINT w = 0, h = 0;
    std::vector<uint32_t> px;          // BGRA rows, alpha forced to 255 before saving
};

bool savePng(const std::wstring& path, Image& im)
{
    for (auto& p : im.px) p |= 0xFF000000u;
    IWICImagingFactory* f = nullptr;
    IWICStream* s = nullptr;
    IWICBitmapEncoder* e = nullptr;
    IWICBitmapFrameEncode* fr = nullptr;
    bool ok = false;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) &&
        SUCCEEDED(f->CreateStream(&s)) && SUCCEEDED(s->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &e)) &&
        SUCCEEDED(e->Initialize(s, WICBitmapEncoderNoCache)) && SUCCEEDED(e->CreateNewFrame(&fr, nullptr)) &&
        SUCCEEDED(fr->Initialize(nullptr)) && SUCCEEDED(fr->SetSize(im.w, im.h)) &&
        SUCCEEDED(fr->SetPixelFormat(&fmt)) && IsEqualGUID(fmt, GUID_WICPixelFormat32bppBGRA) &&
        SUCCEEDED(fr->WritePixels(im.h, im.w * 4, im.w * im.h * 4, (BYTE*)im.px.data())) &&
        SUCCEEDED(fr->Commit()) && SUCCEEDED(e->Commit()))
        ok = true;
    if (fr) fr->Release();
    if (e) e->Release();
    if (s) s->Release();
    if (f) f->Release();
    if (!ok) CU_LOGW("snapshot: could not write %s", narrow(path).c_str());
    return ok;
}

// The screen pixels of `r` (screen coordinates). For non-popups, PrintWindow with PW_RENDERFULLCONTENT on
// the root window first (works while covered); when that leaves the canvas area black or allocation fails,
// fall back to a screen BitBlt of `r`. Popups include an outer backdrop margin, so they grab directly from screen.
bool grab(HWND root, RECT r, RECT canvas, bool popup, Image& out, RECT& outRect, const char*& how)
{
    how = "none";
    out = {};
    outRect = {};
    RECT bounds{};
    RECT rr{};
    if (popup) {
        int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
        int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        if (vw <= 0 || vh <= 0) return false;
        bounds = { vx, vy, vx + vw, vy + vh };
    } else {
        if (!root || IsIconic(root) || !GetWindowRect(root, &rr)) return false;
        bounds = rr;
    }
    IntersectRect(&r, &r, &bounds);
    int w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return false;

    HDC screen = GetDC(nullptr);
    HDC mem = screen ? CreateCompatibleDC(screen) : nullptr;
    bool ok = false;

    auto blank = [&](const uint32_t* px, int stride, int ox, int oy) {    // target area all black: PrintWindow did not get the content
        RECT c; IntersectRect(&c, &canvas, &r);
        for (int y = c.top; y < c.bottom; ++y)
            for (int x = c.left; x < c.right; ++x)
                if (px[(size_t)(y - oy) * stride + (x - ox)] & 0x00FFFFFFu) return false;
        return true;
    };

    auto withDib = [&](int dw, int dh, auto&& fn) {
        BITMAPINFO bi{};
        bi.bmiHeader = { sizeof(BITMAPINFOHEADER), dw, -dh, 1, 32, BI_RGB };
        void* bits = nullptr;
        HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (bmp && bits) {
            HGDIOBJ old = SelectObject(mem, bmp);
            if (old && old != HGDI_ERROR) {
                fn((const uint32_t*)bits);
                SelectObject(mem, old);
            }
        }
        if (bmp) DeleteObject(bmp);
    };

    if (!popup && screen && mem) {
        int rw = rr.right - rr.left, rh = rr.bottom - rr.top;
        if (rw > 0 && rh > 0) {
            withDib(rw, rh, [&](const uint32_t* src) {
                // snapshot::take already rendered every visible Canvas offscreen and will composite
                // them via compositeCanvases() (with holes punched for foreign child HWNDs).
                // Skip Canvas::printClient() during PrintWindow to avoid redundant D2D work and
                // keep PrintWindow's child-HWND capture path identical to main.
                struct SuppressGuard {
                    SuppressGuard()  { Canvas::setSuppressPrintClient(true); }
                    ~SuppressGuard() { Canvas::setSuppressPrintClient(false); }
                } suppress;
                if (PrintWindow(root, mem, 2 /*PW_RENDERFULLCONTENT*/)) {
                    GdiFlush();
                    // Check the DIB directly so a black PrintWindow fallback skips the pixel copy.
                    if (!blank(src, rw, rr.left, rr.top)) {
                        out.w = w; out.h = h;
                        out.px.resize((size_t)w * h);
                        if (w == rw && h == rh && r.left == rr.left && r.top == rr.top) {
                            memcpy(out.px.data(), src, (size_t)w * h * 4);
                        } else {
                            for (int y = 0; y < h; ++y)
                                memcpy(&out.px[(size_t)y * w], src + (size_t)(y + r.top - rr.top) * rw + (r.left - rr.left), (size_t)w * 4);
                        }
                        ok = true; how = "printwindow";
                    }
                }
            });
        }
    }

    if (!ok && screen && mem) {
        withDib(w, h, [&](const uint32_t* src) {
            if (BitBlt(mem, 0, 0, w, h, screen, r.left, r.top, SRCCOPY | CAPTUREBLT)) {
                GdiFlush();
                out.w = w; out.h = h;
                out.px.resize((size_t)w * h);
                memcpy(out.px.data(), src, (size_t)w * h * 4);
                ok = true; how = "screen";
            }
        });
    }

    if (mem) DeleteDC(mem);
    if (screen) ReleaseDC(nullptr, screen);
    if (!ok) { out = {}; return false; }
    outRect = r;
    return true;
}

std::string esc(const std::string& s)
{
    std::string o;
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
        else if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += (char)c;
    }
    return o;
}

std::string fileSafe(const std::string& s)
{
    std::string o;
    for (char c : s) o += (isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.') ? c : '_';
    return o.empty() ? "canvas" : o;
}

bool isStamp(const wchar_t* s)
{
    if (!s || wcslen(s) != 19) return false;
    for (int i = 0; i < 19; ++i) {
        if (i == 8 || i == 15) { if (s[i] != L'-') return false; }
        else if (s[i] < L'0' || s[i] > L'9') return false;
    }
    return true;
}

bool isPlainDir(const std::wstring& path)
{
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES &&
           (attr & FILE_ATTRIBUTE_DIRECTORY) &&
           !(attr & FILE_ATTRIBUTE_REPARSE_POINT);
}

void prune(const std::wstring& data, const std::wstring& root, const wchar_t* keep)
{
    if (!isPlainDir(data) || !isPlainDir(root)) return;
    std::vector<std::wstring> dirs;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((root + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
            isStamp(fd.cFileName))
            dirs.push_back(fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(dirs.begin(), dirs.end());
    for (size_t i = 0; i + kKeep < dirs.size(); ++i) {
        if (keep && dirs[i] == keep) continue;
        std::wstring d = root + L"\\" + dirs[i];
        if (!isPlainDir(d)) continue;
        HANDLE f = FindFirstFileW((d + L"\\*").c_str(), &fd);
        if (f != INVALID_HANDLE_VALUE) {
            do {
                if (!(fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
                    DeleteFileW((d + L"\\" + fd.cFileName).c_str());
            } while (FindNextFileW(f, &fd));
            FindClose(f);
        }
        RemoveDirectoryW(d.c_str());
    }
}

struct Shot {
    Canvas* c;
    int parent = -1;                   // index of the nearest Cubays canvas around it, -1 when top level
    int depth = 0;
    uint32_t zone = 0;
    bool popup = false;
    bool visible = false;
    bool rendered = false;
    float scale = 1.f;
    RECT screen{};                     // window rect, physical screen px
    Image img;
    const char* how = "none";
    std::string base, file, full, grabFile;
    const char* grabHow = "none";
    RECT grabRect{};
};

const char* zoneName(uint32_t z)
{
    return zone::zoneKey(z);
}

struct WinShot {
    HWND hwnd = nullptr;
    RECT rect{};
    UINT dpi = 96;
    std::string title, cls, file;
    const char* how = "none";
};

struct EnumCtx {
    DWORD pid;
    const std::vector<Shot>* shots;
    std::vector<WinShot>* wins;
};

BOOL CALLBACK enumWin(HWND hwnd, LPARAM lp)
{
    auto* ctx = (EnumCtx*)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != ctx->pid) return TRUE;
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
    RECT rc{};
    if (!GetWindowRect(hwnd, &rc) || rc.right <= rc.left || rc.bottom <= rc.top) return TRUE;
    // Skip our own popup canvases: their screen grabs already ran in the canvas pass.
    for (const auto& s : *ctx->shots)
        if (s.popup && s.c->hwnd() == hwnd) return TRUE;

    wchar_t wcls[256]{};
    int clen = GetClassNameW(hwnd, wcls, 256);
    if (clen > 0 && wcscmp(wcls, L"CubaysPopup") == 0) return TRUE;

    int tlen = GetWindowTextLengthW(hwnd);
    std::wstring wtitle;
    if (tlen > 0) {
        wtitle.resize((size_t)tlen + 1);
        int got = GetWindowTextW(hwnd, wtitle.data(), tlen + 1);
        wtitle.resize(got > 0 ? (size_t)got : 0);
    }
    UINT dpi = GetDpiForWindow(hwnd);
    WinShot w;
    w.hwnd = hwnd;
    w.rect = rc;
    w.dpi = dpi ? dpi : 96;
    w.title = narrow(wtitle);
    w.cls = narrow(std::wstring(wcls, clen > 0 ? (size_t)clen : 0));
    ctx->wins->push_back(std::move(w));
    return TRUE;
}

// Direct2D HwndRenderTarget child HWNDs do not always paint into a parent window's
// PrintWindow(PW_RENDERFULLCONTENT) GDI redirection surface (leaving white or stale GDI
// pixels from previously hosted child HWNDs). Composite our freshly rendered visible
// canvases over PrintWindow grabs while preserving any visible non-canvas descendant
// HWNDs (such as CuChildView hosts or embedded plug-in editors) drawn on top of them.
void collectNativeHoles(HWND parent, const RECT& clip, std::vector<RECT>& holes)
{
    for (HWND ch = GetWindow(parent, GW_CHILD); ch; ch = GetWindow(ch, GW_HWNDNEXT)) {
        if (!IsWindowVisible(ch)) continue;
        RECT cr{};
        if (!GetWindowRect(ch, &cr) || cr.right <= cr.left || cr.bottom <= cr.top) continue;
        IntersectRect(&cr, &cr, &clip);
        if (cr.right <= cr.left || cr.bottom <= cr.top) continue;
        wchar_t cn[32]{};
        if (GetClassNameW(ch, cn, 32) > 0 && wcscmp(cn, L"CubaysCanvas") == 0)
            collectNativeHoles(ch, cr, holes);
        else
            holes.push_back(cr);
    }
}

void compositeCanvases(HWND root, const std::vector<Shot>& shots, Image& dst, const RECT& dstRect)
{
    if (!root || dst.px.empty() || !dst.w || !dst.h) return;
    std::vector<size_t> order;
    for (size_t i = 0; i < shots.size(); ++i) {
        const auto& s = shots[i];
        HWND h = s.c->hwnd();
        if (!s.visible || !s.rendered || s.img.px.empty() || !h || !IsWindowVisible(h)) continue;
        if (GetAncestor(h, GA_ROOT) != root) continue;
        order.push_back(i);
    }
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return shots[a].depth < shots[b].depth; });

    for (size_t idx : order) {
        const auto& s = shots[idx];
        HWND h = s.c->hwnd();
        RECT clip = s.screen;
        IntersectRect(&clip, &clip, &dstRect);
        for (HWND anc = GetParent(h); anc; anc = GetParent(anc)) {
            RECT ar{};
            if (GetWindowRect(anc, &ar)) IntersectRect(&clip, &clip, &ar);
            if (anc == root) break;
        }
        if (clip.left >= clip.right || clip.top >= clip.bottom) continue;

        std::vector<RECT> holes;
        collectNativeHoles(h, clip, holes);

        for (int sy = clip.top; sy < clip.bottom; ++sy) {
            int srcY = sy - s.screen.top;
            int dstY = sy - dstRect.top;
            if (srcY < 0 || srcY >= (int)s.img.h || dstY < 0 || dstY >= (int)dst.h) continue;
            const uint32_t* srcRow = &s.img.px[(size_t)srcY * s.img.w];
            uint32_t* dstRow = &dst.px[(size_t)dstY * dst.w];
            for (int sx = clip.left; sx < clip.right; ++sx) {
                int srcX = sx - s.screen.left;
                int dstX = sx - dstRect.left;
                if (srcX < 0 || srcX >= (int)s.img.w || dstX < 0 || dstX >= (int)dst.w) continue;
                bool occluded = false;
                for (const RECT& hr : holes) {
                    if (sx >= hr.left && sx < hr.right && sy >= hr.top && sy < hr.bottom) {
                        occluded = true;
                        break;
                    }
                }
                if (!occluded) dstRow[dstX] = srcRow[srcX] | 0xFF000000u;
            }
        }
    }
}

bool take(bool withWindows)
{
    ULONGLONG t0 = GetTickCount64();
    std::wstring data = dataDir();
    if (data.empty()) {
        CU_LOGW("snapshot: dataDir unavailable");
        return false;
    }
    SYSTEMTIME t; GetLocalTime(&t);
    wchar_t stamp[40];
    swprintf(stamp, 40, L"%04d%02d%02d-%02d%02d%02d-%03d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond,
             t.wMilliseconds);
    std::wstring root = data + L"\\snap";
    std::wstring dir = root + L"\\" + stamp;
    CreateDirectoryW(root.c_str(), nullptr);
    if (!CreateDirectoryW(dir.c_str(), nullptr)) {
        CU_LOGW("snapshot: cannot create %s (%lu)", narrow(dir).c_str(), GetLastError());
        return false;
    }

    std::vector<Shot> shots;
    for (Canvas* c : Canvas::all()) if (c->hwnd()) shots.push_back({ c });
    for (auto& s : shots) s.c->addRef();          // a mod's paint may drop the host's last reference
    for (auto& s : shots) {
        s.popup = s.c->isPopup();
        s.scale = s.c->scale();
        s.visible = IsWindowVisible(s.c->hwnd()) != FALSE;
        GetWindowRect(s.c->hwnd(), &s.screen);
        for (HWND p = GetParent(s.c->hwnd()); p; p = GetParent(p)) ++s.depth;
    }
    for (size_t i = 0; i < shots.size(); ++i)            // nearest canvas ancestor = the deepest one around it
        for (size_t j = 0; j < shots.size(); ++j)
            if (j != i && IsChild(shots[j].c->hwnd(), shots[i].c->hwnd()) &&
                (shots[i].parent < 0 || shots[j].depth > shots[shots[i].parent].depth))
                shots[i].parent = (int)j;
    for (auto& s : shots) {
        CanvasBinding* b = s.c->binding();
        s.zone = b ? b->zone : 0;
        if (!s.zone && s.parent >= 0) {
            CanvasBinding* pb = shots[s.parent].c->binding();
            if (pb) s.zone = pb->zone;
        }
    }

    int written = 0;
    for (size_t i = 0; i < shots.size(); ++i) {
        auto& s = shots[i];
        CanvasBinding* b = s.c->binding();
        s.base = (i < 10 ? "0" : "") + std::to_string(i) + "-" + fileSafe(b ? b->owner : "") +
                 (s.zone && s.zone != CU_ZONE_LOWER ? std::string("-") + zoneName(s.zone) : std::string()) +
                 (s.popup ? "-popup" : "");
        {
            ModCall mc(b ? &b->owner : nullptr);
            s.rendered = s.c->renderOffscreen(s.img.px, s.img.w, s.img.h, s.how);
        }
        s.scale = s.c->scale();
        if (!s.rendered) continue;
        s.file = s.base + ".png";
        Image copy = s.img;
        if (savePng(dir + L"\\" + widen(s.file), copy)) ++written; else s.file.clear();
    }

    // Paint callbacks may show, hide, move, resize or close canvases; refresh before compositing and grabbing.
    for (auto& s : shots) {
        HWND h = s.c->hwnd();
        s.visible = h && IsWindowVisible(h) != FALSE;
        if (h) GetWindowRect(h, &s.screen);
    }

    // Composites: a canvas with shown child canvases (the Cubays host tab and its sub-tab), drawn as on screen.
    for (size_t i = 0; i < shots.size(); ++i) {
        auto& s = shots[i];
        if (!s.rendered || s.img.px.empty() || !s.c->hwnd()) continue;    // a window can go away under another canvas's paint
        std::vector<size_t> kids;
        for (size_t j = 0; j < shots.size(); ++j) {
            if (j == i || !shots[j].visible || !shots[j].rendered || shots[j].img.px.empty() || !shots[j].c->hwnd()) continue;
            for (int p = shots[j].parent; p >= 0; p = shots[p].parent) if ((size_t)p == i) { kids.push_back(j); break; }
        }
        if (kids.empty()) continue;
        std::sort(kids.begin(), kids.end(), [&](size_t a, size_t b) { return shots[a].depth < shots[b].depth; });
        Image full = s.img;
        for (size_t k : kids) {
            POINT o{ 0, 0 };
            MapWindowPoints(shots[k].c->hwnd(), s.c->hwnd(), &o, 1);
            const Image& ki = shots[k].img;
            for (UINT y = 0; y < ki.h; ++y) {
                int dy = o.y + (int)y;
                if (dy < 0 || dy >= (int)full.h) continue;
                for (UINT x = 0; x < ki.w; ++x) {
                    int dx = o.x + (int)x;
                    if (dx >= 0 && dx < (int)full.w) full.px[(size_t)dy * full.w + dx] = ki.px[(size_t)y * ki.w + x];
                }
            }
        }
        std::string f = s.base + "-full.png";
        if (savePng(dir + L"\\" + widen(f), full)) { s.full = f; ++written; }
    }

    // Screen grabs around each shown top-level canvas: Cubase's own frame and neighbours are in it, for lookcheck.
    for (size_t i = 0; i < shots.size(); ++i) {
        auto& s = shots[i];
        HWND h = s.c->hwnd();
        if (s.parent >= 0 || !s.visible || !h || IsIconic(h)) continue;
        HWND root = GetAncestor(h, GA_ROOT);
        if (!root || IsIconic(root)) continue;
        int m = (int)std::lround((s.popup ? kPopupMargin : kZoneMargin) * std::max(1.f, s.scale));
        RECT r = s.screen;
        InflateRect(&r, m, m);
        Image g;
        if (!grab(root, r, s.screen, s.popup, g, s.grabRect, s.grabHow)) continue;
        if (strcmp(s.grabHow, "printwindow") == 0) compositeCanvases(root, shots, g, s.grabRect);
        std::string f = s.base + "-screen.png";
        if (savePng(dir + L"\\" + widen(f), g)) { s.grabFile = f; ++written; }
    }

    // Whole-window grabs (only when requested via Local\CubaysSnapshotWindows).
    std::vector<WinShot> wins;
    if (withWindows) {
        ULONGLONG wt0 = GetTickCount64();
        EnumCtx ctx{ GetCurrentProcessId(), &shots, &wins };
        EnumWindows(&enumWin, (LPARAM)&ctx);
        for (size_t i = 0; i < wins.size(); ++i) {
            auto& w = wins[i];
            Image g;
            RECT grabRect{};
            if (!grab(w.hwnd, w.rect, w.rect, false, g, grabRect, w.how)) continue;
            if (strcmp(w.how, "printwindow") == 0) compositeCanvases(w.hwnd, shots, g, grabRect);
            // Non-ASCII titles become one '_' per UTF-8 byte; keep the name short, the manifest has the title.
            std::string f = "W" + std::string(i < 10 ? "0" : "") + std::to_string(i) + "-" + fileSafe(w.title).substr(0, 40) + ".png";
            if (savePng(dir + L"\\" + widen(f), g)) { w.file = std::move(f); ++written; }
        }
        CU_LOGI("snapshot: %zu windows grabbed in %llu ms", wins.size(), (unsigned long long)(GetTickCount64() - wt0));
    }

    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << std::fixed << std::setprecision(2);
    oss << "{\n  \"stamp\": \"" << narrow(stamp) << "\",\n  \"pid\": " << GetCurrentProcessId()
        << ",\n  \"canvases\": [\n";
    for (size_t i = 0; i < shots.size(); ++i) {
        auto& s = shots[i];
        CanvasBinding* b = s.c->binding();
        float sc = std::isfinite(s.scale) ? s.scale : 1.f;
        oss << "    { \"index\": " << i
            << ", \"owner\": \"" << esc(b ? b->owner : "")
            << "\", \"title\": \"" << esc(b ? b->title : "")
            << "\", \"zone\": \"" << zoneName(s.zone)
            << "\", \"popup\": " << (s.popup ? "true" : "false")
            << ", \"visible\": " << (s.visible ? "true" : "false")
            << ", \"parent\": " << s.parent
            << ", \"scale\": " << sc
            << ", \"sizePx\": [" << s.img.w << ", " << s.img.h << "]"
            << ", \"screenRect\": [" << s.screen.left << ", " << s.screen.top << ", " << s.screen.right << ", " << s.screen.bottom << "]"
            << ", \"render\": \"" << s.how
            << "\", \"file\": \"" << esc(s.file)
            << "\", \"full\": \"" << esc(s.full) << "\"";
        if (!s.grabFile.empty()) {
            oss << ", \"screen\": { \"file\": \"" << esc(s.grabFile)
                << "\", \"method\": \"" << s.grabHow
                << "\", \"rect\": [" << s.grabRect.left << ", " << s.grabRect.top << ", " << s.grabRect.right << ", " << s.grabRect.bottom << "]"
                << ", \"canvasAt\": [" << (s.screen.left - s.grabRect.left) << ", " << (s.screen.top - s.grabRect.top) << "] }";
        }
        oss << (i + 1 < shots.size() ? " },\n" : " }\n");
    }
    oss << "  ]";
    if (withWindows) {
        oss << ",\n  \"windows\": [\n";
        for (size_t i = 0; i < wins.size(); ++i) {
            const auto& w = wins[i];
            oss << "    { \"index\": " << i
                << ", \"title\": \"" << esc(w.title)
                << "\", \"class\": \"" << esc(w.cls)
                << "\", \"rect\": [" << w.rect.left << ", " << w.rect.top << ", " << w.rect.right << ", " << w.rect.bottom << "]"
                << ", \"dpi\": " << w.dpi
                << ", \"file\": \"" << esc(w.file)
                << "\", \"method\": \"" << w.how << "\""
                << (i + 1 < wins.size() ? " },\n" : " }\n");
        }
        oss << "  ]";
    }
    oss << "\n}\n";
    for (auto& s : shots) s.c->release();

    auto writeText = [](const std::wstring& p, const std::string& text) {
        HANDLE f = CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return false;
        DWORD n = 0;
        BOOL ok = WriteFile(f, text.data(), (DWORD)text.size(), &n, nullptr);
        CloseHandle(f);
        return ok && n == text.size();
    };
    if (!writeText(dir + L"\\manifest.json", oss.str())) {
        CU_LOGW("snapshot: could not write manifest.json");
        return false;
    }
    prune(data, root, stamp);
    // Write latest.txt atomically right before signaling done so readers never see a half-written or stale stamp.
    std::wstring latest = root + L"\\latest.txt";
    std::wstring latestTmp = latest + L".tmp";
    if (!writeText(latestTmp, narrow(stamp) + "\n") ||
        !MoveFileExW(latestTmp.c_str(), latest.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(latestTmp.c_str());
        CU_LOGW("snapshot: could not update latest.txt (%lu)", GetLastError());
        return false;
    }
    ULONGLONG elapsed = GetTickCount64() - t0;
    if (withWindows)
        CU_LOGI("snapshot: %zu canvases, %zu windows, %d files (%llu ms) -> snap\\%s",
                shots.size(), wins.size(), written, (unsigned long long)elapsed, narrow(stamp).c_str());
    else
        CU_LOGI("snapshot: %zu canvases, %d files (%llu ms) -> snap\\%s",
                shots.size(), written, (unsigned long long)elapsed, narrow(stamp).c_str());
    return true;
}

} // namespace

void start()
{
    if (g_ticker) return;
    const std::wstring nameRequest = instanceName(kRequest);
    const std::wstring nameRequestWindows = instanceName(kRequestWindows);
    g_request = CreateEventW(nullptr, FALSE, FALSE, nameRequest.c_str());
    g_requestWindows = CreateEventW(nullptr, FALSE, FALSE, nameRequestWindows.c_str());
    g_done = CreateEventW(nullptr, FALSE, FALSE, instanceName(kDone).c_str());
    if (!g_request || !g_requestWindows || !g_done) {
        CU_LOGW("snapshot: events unavailable (%lu)", GetLastError());
        if (g_request) { CloseHandle(g_request); g_request = nullptr; }
        if (g_requestWindows) { CloseHandle(g_requestWindows); g_requestWindows = nullptr; }
        if (g_done) { CloseHandle(g_done); g_done = nullptr; }
        return;
    }
    g_ticker = addTicker([] {
        if (WaitForSingleObject(g_request, 0) == WAIT_OBJECT_0) g_pending = true;
        if (WaitForSingleObject(g_requestWindows, 0) == WAIT_OBJECT_0) { g_pending = true; g_pendingWindows = true; }
        if (!g_pending || inModCall()) return;     // a mod's modal loop: wait until it returns
        bool withWindows = g_pendingWindows;
        g_pending = false;
        g_pendingWindows = false;
        take(withWindows);
        SetEvent(g_done);
    });
    CU_LOGI("snapshot: listening on %s and %s", narrow(nameRequest).c_str(), narrow(nameRequestWindows).c_str());
}

void stop()
{
    if (g_ticker) { removeTicker(g_ticker); g_ticker = 0; }
    if (g_request) { CloseHandle(g_request); g_request = nullptr; }
    if (g_requestWindows) { CloseHandle(g_requestWindows); g_requestWindows = nullptr; }
    if (g_done) { CloseHandle(g_done); g_done = nullptr; }
    g_pending = false;
    g_pendingWindows = false;
}

} // namespace cucu::snapshot
