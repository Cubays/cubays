#include <windows.h>
#include <objbase.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string>
#include <vector>
#include "canvas.h"
#include "childview.h"
#include "host.h"
#include "log.h"
#include "runtime.h"
#include "scene.h"
#include "style.h"
#include "tooltip.h"

namespace {

constexpr wchar_t kWindowClass[] = L"CubaysPreviewWindow";
constexpr UINT_PTR kPollTimerId = 1;
constexpr UINT kMsgPostUi = WM_APP + 0x40;

struct FileStamp {
    bool exists = false;
    FILETIME mtime{};
    uint64_t size = 0;

    bool operator==(const FileStamp& o) const
    {
        return exists == o.exists && size == o.size &&
               mtime.dwLowDateTime == o.mtime.dwLowDateTime &&
               mtime.dwHighDateTime == o.mtime.dwHighDateTime;
    }
    bool operator!=(const FileStamp& o) const { return !(*this == o); }
};

FileStamp readStamp(const std::wstring& path)
{
    FileStamp s;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return s;
    s.exists = true;
    s.mtime = fad.ftLastWriteTime;
    s.size = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
    return s;
}

struct MonitorPick {
    UINT targetDpi = 96;
    bool found = false;
    RECT workArea{};
};

using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int /*MONITOR_DPI_TYPE*/, UINT*, UINT*);

GetDpiForMonitorFn resolveGetDpiForMonitor()
{
    static GetDpiForMonitorFn fn = []() -> GetDpiForMonitorFn {
        HMODULE shcore = LoadLibraryW(L"shcore.dll");
        return shcore ? reinterpret_cast<GetDpiForMonitorFn>(GetProcAddress(shcore, "GetDpiForMonitor")) : nullptr;
    }();
    return fn;
}

BOOL CALLBACK enumMonitorProc(HMONITOR hMon, HDC, LPRECT, LPARAM lp)
{
    auto* pick = reinterpret_cast<MonitorPick*>(lp);
    auto getDpi = resolveGetDpiForMonitor();
    if (!getDpi) return FALSE;
    UINT dx = 0, dy = 0;
    if (SUCCEEDED(getDpi(hMon, 0 /*MDT_EFFECTIVE_DPI*/, &dx, &dy)) && dx == pick->targetDpi) {
        MONITORINFO mi{ sizeof mi };
        if (GetMonitorInfoW(hMon, &mi)) {
            pick->found = true;
            pick->workArea = mi.rcWork;
            return FALSE;
        }
    }
    return TRUE;
}

void computeWindowBounds(UINT targetDpi, float dipW, float dipH, DWORD style, DWORD exStyle,
                         int& x, int& y, int& winW, int& winH, UINT& actualDpi)
{
    MonitorPick pick{ targetDpi };
    EnumDisplayMonitors(nullptr, nullptr, enumMonitorProc, reinterpret_cast<LPARAM>(&pick));
    if (pick.found) {
        x = pick.workArea.left + 40;
        y = pick.workArea.top + 40;
        actualDpi = targetDpi;
    } else {
        x = CW_USEDEFAULT;
        y = CW_USEDEFAULT;
        actualDpi = GetDpiForSystem();
    }
    float scale = actualDpi ? actualDpi / 96.f : 1.f;
    int physW = std::max(1, (int)std::lround(dipW * scale));
    int physH = std::max(1, (int)std::lround(dipH * scale));
    RECT wr{ 0, 0, physW, physH };
    AdjustWindowRectExForDpi(&wr, style, FALSE, exStyle, actualDpi ? actualDpi : 96);
    winW = wr.right - wr.left;
    winH = wr.bottom - wr.top;
}

struct WindowState {
    preview::PreviewHost* host = nullptr;
    cucu::Canvas* canvas = nullptr;
    std::shared_ptr<cucu::CanvasBinding> binding;
    std::wstring scenePath;
    std::wstring outDir;
    std::wstring tempDataDir;
    std::wstring shadowDir;
    FileStamp sceneStamp;
    FileStamp dllStamp;
    FileStamp manifestStamp;
    float jsonW = 0.f;
    float jsonH = 0.f;
    int f12Counter = 0;
};

void resizeWindowForCanvas(HWND hwnd, float dipW, float dipH)
{
    UINT dpi = GetDpiForWindow(hwnd);
    float scale = dpi ? dpi / 96.f : 1.f;
    int physW = std::max(1, (int)std::lround(dipW * scale));
    int physH = std::max(1, (int)std::lround(dipH * scale));
    RECT wr{ 0, 0, physW, physH };
    AdjustWindowRectExForDpi(&wr, (DWORD)GetWindowLongW(hwnd, GWL_STYLE), FALSE,
                             (DWORD)GetWindowLongW(hwnd, GWL_EXSTYLE), dpi ? dpi : 96);
    SetWindowPos(hwnd, nullptr, 0, 0, wr.right - wr.left, wr.bottom - wr.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void takeWindowShot(WindowState* ws)
{
    if (!ws || !ws->canvas) return;
    std::error_code ec;
    std::filesystem::create_directories(ws->outDir, ec);
    std::vector<uint32_t> px;
    UINT w = 0, h = 0;
    const char* how = "none";
    if (!ws->canvas->renderOffscreen(px, w, h, how)) {
        fprintf(stderr, "F12 shot failed: renderOffscreen returned false\n");
        return;
    }
    char name[64];
    snprintf(name, sizeof name, "shot-%03d.png", ++ws->f12Counter);
    std::wstring outPath = (std::filesystem::path(ws->outDir) / name).wstring();
    if (preview::savePng(outPath, px, w, h)) {
        printf("Saved F12 shot (%s, %ux%u): %s\n", how, w, h, cucu::narrow(outPath).c_str());
    } else {
        fprintf(stderr, "Failed to save PNG: %s\n", cucu::narrow(outPath).c_str());
    }
}

void reloadMod(WindowState* ws)
{
    if (!ws || !ws->host || !ws->canvas || !ws->binding) return;
    CuCanvasClass oldCls = ws->binding->cls;
    ws->binding->cls = CuCanvasClass{};
    ws->host->beginExit();
    ws->canvas->unbind(oldCls);
    ws->host->freeModule();

    std::string err;
    bool sharing = false;
    if (!ws->host->loadMod(ws->host->scene().modDir, ws->shadowDir, err, &sharing)) {
        if (!sharing) fprintf(stderr, "Mod reload failed: %s\n", err.c_str());
        return; // keep old stamp unset on sharing violation so next tick retries
    }
    ws->dllStamp = readStamp(ws->host->dllPath());
    ws->manifestStamp = readStamp(ws->host->manifestPath());
    ws->binding->cls = ws->host->tabCanvas();
    ws->binding->owner = ws->host->modId();
    ws->binding->title = cucu::narrow(ws->host->tabTitle());
    ws->binding->zone = ws->host->scene().zone;
    ws->canvas->rebind();
    printf("Reloaded mod: %s\n", ws->host->modId().c_str());
}

void pollReload(HWND hwnd, WindowState* ws)
{
    if (!ws || !ws->host || cucu::inModCall()) return;

    FileStamp sc = readStamp(ws->scenePath);
    if (sc.exists && sc != ws->sceneStamp) {
        preview::Scene next;
        std::string err;
        if (preview::loadScene(ws->scenePath, next, err)) {
            ws->sceneStamp = sc;
            bool modChanged = next.modDir != ws->host->scene().modDir;
            bool zoneChanged = next.zone != ws->host->scene().zone;
            bool sizeChanged = (next.width != ws->jsonW || next.height != ws->jsonH);
            preview::setUiLanguageCode(next.language == "zh" ? 9 : 0);
            preview::writeTempStyleJson(ws->tempDataDir, next);
            cucu::style::setCubaseDir(next.cubaseDir);
            cucu::style::load();
            if (sizeChanged) {
                ws->jsonW = next.width;
                ws->jsonH = next.height;
                resizeWindowForCanvas(hwnd, next.width, next.height);
            }
            if (modChanged || zoneChanged) {
                ws->host->setScene(next);
                if (ws->binding) ws->binding->zone = next.zone;
                reloadMod(ws);
            } else {
                // Stage the new scene so it commits right before the deferred CU_EVENT_*
                // rather than mutating the snapshot ahead of its event (R4-W1).
                ws->host->stageScene(next);
            }
            if (ws->canvas) ws->canvas->invalidate();
            printf("Reloaded scene: %s\n", cucu::narrow(ws->scenePath).c_str());
        } else {
            fprintf(stderr, "Scene reload pending (%s)\n", err.c_str());
        }
    }

    FileStamp ds = readStamp(ws->host->dllPath());
    FileStamp ms = readStamp(ws->host->manifestPath());
    if ((ds.exists && ds != ws->dllStamp) || (ms.exists && ms != ws->manifestStamp)) {
        reloadMod(ws);
    }
}

LRESULT CALLBACK topWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto* ws = reinterpret_cast<WindowState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_SIZE:
        if (ws && ws->canvas) {
            Steinberg::ViewRect r(0, 0, LOWORD(lp), HIWORD(lp));
            ws->canvas->onSize(&r);
        }
        return 0;
    case WM_DPICHANGED: {
        auto* prc = reinterpret_cast<RECT*>(lp);
        SetWindowPos(hwnd, nullptr, prc->left, prc->top, prc->right - prc->left, prc->bottom - prc->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_ACTIVATE:
        if (LOWORD(wp) != WA_INACTIVE && ws && ws->canvas && ws->canvas->hwnd())
            SetFocus(ws->canvas->hwnd());
        return 0;
    case WM_TIMER:
        if (wp == kPollTimerId) pollReload(hwnd, ws);
        return 0;
    case kMsgPostUi:
        if (ws && ws->host) ws->host->drainPostQueue();
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, kPollTimerId);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

std::string lowerAscii(std::string s)
{
    for (auto& c : s) if ((unsigned char)c < 0x80) c = (char)std::tolower((unsigned char)c);
    return s;
}

uint32_t decodeUtf8First(const std::string& s, size_t& next)
{
    if (s.empty()) { next = 0; return 0; }
    unsigned char c0 = (unsigned char)s[0];
    if (c0 < 0x80) { next = 1; return c0; }
    if ((c0 & 0xE0) == 0xC0 && s.size() >= 2) {
        next = 2;
        return ((c0 & 0x1F) << 6) | ((unsigned char)s[1] & 0x3F);
    }
    if ((c0 & 0xF0) == 0xE0 && s.size() >= 3) {
        next = 3;
        return ((c0 & 0x0F) << 12) | (((unsigned char)s[1] & 0x3F) << 6) | ((unsigned char)s[2] & 0x3F);
    }
    if ((c0 & 0xF8) == 0xF0 && s.size() >= 4) {
        next = 4;
        return ((c0 & 0x07) << 18) | (((unsigned char)s[1] & 0x3F) << 12) |
               (((unsigned char)s[2] & 0x3F) << 6) | ((unsigned char)s[3] & 0x3F);
    }
    next = 1;
    return c0;
}

uint32_t namedVKey(const std::string& name)
{
    std::string l = lowerAscii(name);
    if (l == "back" || l == "backspace") return VK_BACK;
    if (l == "tab") return VK_TAB;
    if (l == "return" || l == "enter") return VK_RETURN;
    if (l == "escape" || l == "esc") return VK_ESCAPE;
    if (l == "space") return VK_SPACE;
    if (l == "left") return VK_LEFT;
    if (l == "up") return VK_UP;
    if (l == "right") return VK_RIGHT;
    if (l == "down") return VK_DOWN;
    if (l == "home") return VK_HOME;
    if (l == "end") return VK_END;
    if (l == "insert" || l == "ins") return VK_INSERT;
    if (l == "delete" || l == "del") return VK_DELETE;
    if (l == "pageup" || l == "prior") return VK_PRIOR;
    if (l == "pagedown" || l == "next") return VK_NEXT;
    if (l.size() >= 2 && l[0] == 'f') {
        int n = atoi(l.c_str() + 1);
        if (n >= 1 && n <= 12) return (uint32_t)(VK_F1 + (n - 1));
    }
    return 0;
}

void pumpMessagesFor(int ms)
{
    ULONGLONG start = GetTickCount64();
    for (;;) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        ULONGLONG elapsed = GetTickCount64() - start;
        if (elapsed >= (ULONGLONG)ms) break;
        DWORD rem = (DWORD)std::min<ULONGLONG>(50, (ULONGLONG)ms - elapsed);
        MsgWaitForMultipleObjects(0, nullptr, FALSE, rem, QS_ALLINPUT);
    }
}

void dispatchKeyStep(const CuCanvasClass& cls, CuCanvas canvas, const preview::ScriptStep& st)
{
    if (!cls.key) return;
    auto sendKey = [&](int down, uint32_t vk, uint32_t ch) -> int {
        CuKeyEvent e{ down, vk, ch, st.modifiers };
        return cls.key(cls.user, canvas, &e);
    };

    uint32_t vk = namedVKey(st.key);
    if (vk) {
        bool printableSpace = (vk == VK_SPACE) && !(st.modifiers & (CU_MOD_CTRL | CU_MOD_ALT));
        if (st.hasDown) {
            int consumed = sendKey(st.keyDown ? 1 : 0, vk, 0);
            if (st.keyDown && printableSpace && !consumed) sendKey(1, 0, ' ');
        } else {
            int consumed = sendKey(1, vk, 0);
            if (printableSpace && !consumed) sendKey(1, 0, ' ');
            sendKey(0, vk, 0);
        }
        return;
    }

    size_t next = 0;
    uint32_t cp = decodeUtf8First(st.key, next);
    if (cp == 0) return;

    uint32_t charVk = 0;
    if (cp < 0x80) {
        SHORT vkScan = VkKeyScanW((WCHAR)cp);
        if (vkScan != -1) charVk = (uint32_t)(vkScan & 0xFF);
        else if (cp >= 'a' && cp <= 'z') charVk = (uint32_t)(cp - 'a' + 'A');
        else if (cp >= 'A' && cp <= 'Z') charVk = cp;
        else if (cp >= '0' && cp <= '9') charVk = cp;
    }

    bool ctrlOrAlt = (st.modifiers & (CU_MOD_CTRL | CU_MOD_ALT)) != 0;
    if (st.hasDown) {
        if (st.keyDown) {
            int consumed = charVk ? sendKey(1, charVk, 0) : 0;
            if (!ctrlOrAlt && cp >= 32 && !consumed) sendKey(1, 0, cp);
        } else {
            if (charVk) sendKey(0, charVk, 0);
        }
    } else {
        int consumed = charVk ? sendKey(1, charVk, 0) : 0;
        if (!ctrlOrAlt && cp >= 32 && !consumed) sendKey(1, 0, cp);
        if (charVk) sendKey(0, charVk, 0);
    }
}

struct ShotRecord {
    std::string name;
    std::string file;
    UINT w = 0;
    UINT h = 0;
    std::string render;
};

bool runShotScript(preview::PreviewHost& host, cucu::Canvas* canvas, const CuCanvasClass& cls, const preview::Scene& scene,
                   const std::wstring& outDir, const std::wstring& scenePath)
{
    std::error_code ec;
    std::filesystem::create_directories(outDir, ec);
    if (ec) {
        fprintf(stderr, "Cannot create output directory %s: %s\n",
                cucu::narrow(outDir).c_str(), ec.message().c_str());
        return false;
    }

    std::vector<preview::ScriptStep> steps = scene.script;
    if (steps.empty()) {
        preview::ScriptStep def;
        def.kind = preview::ScriptStep::Shot;
        def.name = "default";
        steps.push_back(std::move(def));
    }

    std::vector<ShotRecord> shots;
    int heldButtons = 0;
    bool ok = true;

    auto captureShot = [&](const std::string& rawName) {
        std::string safe = preview::fileSafeName(rawName);
        std::string file = safe + ".png";
        std::wstring full = (std::filesystem::path(outDir) / cucu::widen(file)).wstring();
        std::vector<uint32_t> px;
        UINT w = 0, h = 0;
        const char* how = "none";
        if (!canvas->renderOffscreen(px, w, h, how) || !preview::savePng(full, px, w, h)) {
            fprintf(stderr, "Shot '%s' failed\n", rawName.c_str());
            ok = false;
            return;
        }
        shots.push_back({ rawName, file, w, h, how });
        printf("Shot '%s' (%s, %ux%u) -> %s\n", rawName.c_str(), how, w, h, cucu::narrow(full).c_str());

        auto popups = host.openPopups(/*shownOnly=*/true);
        for (size_t i = 0; i < popups.size(); ++i) {
            std::string pFile = safe + "-popup-" + std::to_string(i) + ".png";
            std::wstring pFull = (std::filesystem::path(outDir) / cucu::widen(pFile)).wstring();
            UINT pw = 0, ph = 0;
            if (!host.renderPopupPng(popups[i], pFull, &pw, &ph)) {
                fprintf(stderr, "Shot '%s' popup %zu failed\n", rawName.c_str(), i);
                ok = false;
            } else {
                printf("Shot '%s' popup %zu (%ux%u) -> %s\n", rawName.c_str(), i, pw, ph, cucu::narrow(pFull).c_str());
            }
        }
    };

    for (const auto& st : steps) {
        switch (st.kind) {
        case preview::ScriptStep::Shot:
            host.drainPostQueue();
            cucu::tooltip::tick(canvas);
            captureShot(st.name);
            break;
        case preview::ScriptStep::Move:
            if (cls.mouse) {
                cucu::ModCall mc(&host.modId());
                CuMouseEvent e{ CU_MOUSE_MOVE, { st.x, st.y }, st.hasButtons ? st.buttons : heldButtons,
                                st.modifiers, 0.f, 0.f };
                cls.mouse(cls.user, (CuCanvas)canvas, &e);
            }
            break;
        case preview::ScriptStep::Down:
            cucu::tooltip::dismiss(canvas);
            heldButtons |= st.button;
            if (cls.mouse) {
                cucu::ModCall mc(&host.modId());
                CuMouseEvent e{ CU_MOUSE_DOWN, { st.x, st.y }, st.button, st.modifiers, 0.f, 0.f };
                cls.mouse(cls.user, (CuCanvas)canvas, &e);
            }
            break;
        case preview::ScriptStep::Up:
            heldButtons &= ~st.button;
            if (cls.mouse) {
                cucu::ModCall mc(&host.modId());
                CuMouseEvent e{ CU_MOUSE_UP, { st.x, st.y }, st.button, st.modifiers, 0.f, 0.f };
                cls.mouse(cls.user, (CuCanvas)canvas, &e);
            }
            break;
        case preview::ScriptStep::Double:
            cucu::tooltip::dismiss(canvas);
            if (cls.mouse) {
                cucu::ModCall mc(&host.modId());
                CuMouseEvent e{ CU_MOUSE_DOUBLE, { st.x, st.y }, st.button, st.modifiers, 0.f, 0.f };
                cls.mouse(cls.user, (CuCanvas)canvas, &e);
            }
            break;
        case preview::ScriptStep::Wheel:
            cucu::tooltip::dismiss(canvas);
            if (cls.mouse) {
                cucu::ModCall mc(&host.modId());
                CuMouseEvent e{ CU_MOUSE_WHEEL, { st.x, st.y }, heldButtons, st.modifiers, st.dy, st.dx };
                cls.mouse(cls.user, (CuCanvas)canvas, &e);
            }
            break;
        case preview::ScriptStep::Leave:
            cucu::tooltip::clearForCanvas(canvas);
            if (cls.mouse) {
                cucu::ModCall mc(&host.modId());
                CuMouseEvent e{ CU_MOUSE_LEAVE, { 0.f, 0.f }, 0, st.modifiers, 0.f, 0.f };
                cls.mouse(cls.user, (CuCanvas)canvas, &e);
            }
            break;
        case preview::ScriptStep::Key:
            cucu::tooltip::dismiss(canvas);
            {
                cucu::ModCall mc(&host.modId());
                dispatchKeyStep(cls, (CuCanvas)canvas, st);
            }
            break;
        case preview::ScriptStep::Wait:
            host.drainPostQueue();
            pumpMessagesFor(st.waitMs);
            host.drainPostQueue();
            cucu::tooltip::tick(canvas);
            break;
        }
        host.drainPostQueue();
    }

    CuRect b = canvas->bounds();
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << std::fixed << std::setprecision(2);
    oss << "{\n"
        << "  \"scene\": \"" << preview::jsonEscape(cucu::narrow(scenePath)) << "\",\n"
        << "  \"zone\": \"" << (scene.zone == CU_ZONE_RIGHT ? "right" : "lower") << "\",\n"
        << "  \"sizeDip\": [" << b.w << ", " << b.h << "],\n"
        << "  \"scale\": " << canvas->scale() << ",\n"
        << "  \"shots\": [\n";
    for (size_t i = 0; i < shots.size(); ++i) {
        const auto& sr = shots[i];
        oss << "    { \"name\": \"" << preview::jsonEscape(sr.name)
            << "\", \"file\": \"" << preview::jsonEscape(sr.file)
            << "\", \"sizePx\": [" << sr.w << ", " << sr.h << "]"
            << ", \"render\": \"" << preview::jsonEscape(sr.render) << "\" }"
            << (i + 1 < shots.size() ? ",\n" : "\n");
    }
    oss << "  ]\n}\n";

    std::wstring manPath = (std::filesystem::path(outDir) / L"manifest.json").wstring();
    if (!preview::writeTextFile(manPath, oss.str())) {
        fprintf(stderr, "Failed to write %s\n", cucu::narrow(manPath).c_str());
        return false;
    }
    return ok;
}

void cleanupTempDir(const std::wstring& dir)
{
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void printUsage()
{
    fprintf(stderr, "Usage: cubays-preview.exe <scene.json> [--out <dir>] [--window]\n");
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    std::wstring sceneArg;
    std::wstring outDir = L"preview-out";
    bool windowMode = false;

    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--window") {
            windowMode = true;
        } else if (a == L"--out") {
            if (i + 1 >= argc) { printUsage(); return 2; }
            outDir = argv[++i];
        } else if (!a.empty() && a[0] == L'-') {
            fprintf(stderr, "Unknown option: %s\n", cucu::narrow(a).c_str());
            printUsage();
            return 2;
        } else if (sceneArg.empty()) {
            sceneArg = a;
        } else {
            fprintf(stderr, "Unexpected argument: %s\n", cucu::narrow(a).c_str());
            printUsage();
            return 2;
        }
    }
    if (sceneArg.empty()) {
        printUsage();
        return 2;
    }

    wchar_t tmpRoot[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmpRoot);
    std::wstring tempDataDir = std::wstring(tmpRoot) + L"cubays-preview-" + std::to_wstring(GetCurrentProcessId());
    std::wstring shadowDir = tempDataDir + L"\\shadow";
    std::error_code ec;
    std::filesystem::create_directories(shadowDir, ec);

    // Point dataDir() to our temp dir before logInit()/style::load() so %APPDATA%\Cubays is untouched.
    cucu::setDataDir(tempDataDir);
    cucu::logInit();

    preview::Scene scene;
    std::string err;
    if (!preview::loadScene(sceneArg, scene, err)) {
        fprintf(stderr, "Failed to load scene: %s\n", err.c_str());
        cucu::logShutdown();
        cleanupTempDir(tempDataDir);
        if (SUCCEEDED(comHr)) CoUninitialize();
        return 1;
    }

    preview::writeTempStyleJson(tempDataDir, scene);
    cucu::style::setCubaseDir(scene.cubaseDir);
    preview::setUiLanguageCode(scene.language == "zh" ? 9 : 0);
    cucu::style::load();
    cucu::childview::start();

    preview::PreviewHost host;
    host.setScene(scene);
    host.setVirtualInput(!windowMode);
    if (!host.loadMod(scene.modDir, shadowDir, err)) {
        fprintf(stderr, "Failed to load mod: %s\n", err.c_str());
        cucu::logShutdown();
        cleanupTempDir(tempDataDir);
        if (SUCCEEDED(comHr)) CoUninitialize();
        return 1;
    }

    WNDCLASSEXW wc{ sizeof wc };
    wc.lpfnWndProc = topWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = kWindowClass;
    RegisterClassExW(&wc);

    DWORD winStyle = WS_OVERLAPPEDWINDOW;
    DWORD winExStyle = 0;
    UINT targetDpi = (UINT)std::max(24l, std::lround(scene.scale * 96.0));
    int wx = 0, wy = 0, ww = 0, wh = 0;
    UINT expectedDpi = 96;
    computeWindowBounds(targetDpi, scene.width, scene.height, winStyle, winExStyle, wx, wy, ww, wh, expectedDpi);

    WindowState ws;
    ws.host = &host;
    ws.scenePath = scene.scenePath;
    ws.outDir = outDir;
    ws.tempDataDir = tempDataDir;
    ws.shadowDir = shadowDir;
    ws.sceneStamp = readStamp(scene.scenePath);
    ws.dllStamp = readStamp(host.dllPath());
    ws.manifestStamp = readStamp(host.manifestPath());
    ws.jsonW = scene.width;
    ws.jsonH = scene.height;

    std::wstring title = L"Cubays Preview - " + host.tabTitle();
    HWND topHwnd = CreateWindowExW(winExStyle, kWindowClass, title.c_str(), winStyle,
                                   wx, wy, ww, wh, nullptr, nullptr, wc.hInstance, &ws);
    if (!topHwnd) {
        fprintf(stderr, "CreateWindowExW failed (%lu)\n", GetLastError());
        host.beginExit();
        host.freeModule();
        cucu::logShutdown();
        cleanupTempDir(tempDataDir);
        if (SUCCEEDED(comHr)) CoUninitialize();
        return 1;
    }

    host.setPostTarget(topHwnd, kMsgPostUi);
    host.setOwnerHwnd(topHwnd);
    host.setViewportSize(scene.width, scene.height);

    UINT actualDpi = GetDpiForWindow(topHwnd);
    float actualScale = actualDpi ? actualDpi / 96.f : 1.f;
    if (actualDpi != targetDpi) {
        CU_LOGW("preview: requested scale %.2f (%u DPI), no monitor matches; using window DPI %u (scale %.2f)",
                scene.scale, targetDpi, actualDpi, actualScale);
        resizeWindowForCanvas(topHwnd, scene.width, scene.height);
    }

    auto binding = std::make_shared<cucu::CanvasBinding>();
    binding->cls = host.tabCanvas();
    binding->owner = host.modId();
    binding->title = cucu::narrow(host.tabTitle());
    binding->zone = scene.zone;

    auto* canvas = new cucu::Canvas(binding);
    ws.binding = binding;
    ws.canvas = canvas;

    RECT crc{};
    GetClientRect(topHwnd, &crc);
    Steinberg::ViewRect vr(0, 0, crc.right, crc.bottom);
    canvas->onSize(&vr);
    canvas->attached(topHwnd, "HWND");

    int exitCode = 0;
    if (!windowMode) {
        cucu::tooltip::setVirtualMode(true);
        if (!runShotScript(host, canvas, binding->cls, scene, outDir, scene.scenePath)) exitCode = 1;
    } else {
        ShowWindow(topHwnd, SW_SHOW);
        UpdateWindow(topHwnd);
        SetTimer(topHwnd, kPollTimerId, 1000, nullptr);
        printf("Preview window open (F12 = save shot to %s, watching scene & DLL)\n",
               cucu::narrow(outDir).c_str());

        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_F12 && !(msg.lParam & (1 << 30))) {
                takeWindowShot(&ws);
                continue;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    ws.canvas = nullptr;
    ws.host = nullptr;
    cucu::tooltip::shutdown();
    host.beginExit();
    canvas->removed();
    canvas->release();
    cucu::childview::shutdown();
    host.freeModule();
    if (IsWindow(topHwnd)) DestroyWindow(topHwnd);

    cucu::logShutdown();
    cleanupTempDir(tempDataDir);
    if (SUCCEEDED(comHr)) CoUninitialize();
    return exitCode;
}
