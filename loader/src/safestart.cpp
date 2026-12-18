// Crash sentinel, guard prompt and deliberate safe start (see safestart.h).
#include <windows.h>
#include <commctrl.h>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include "json.h"
#include "log.h"
#include "mods.h"
#include "product.h"
#include "safestart.h"

namespace cucu::safestart {

namespace {

// session.dat: written in place through the mapping, read back with ReadFile at the next start.
struct Sentinel {
    char magic[8];                     // "CUBAYSS1"
    DWORD pid;
    DWORD uncleanBefore;               // unclean exits in a row without a mod frame, before this session
    ULONGLONG started;                 // FILETIME (UTC)
    char owner[64];                    // the mod id of the outermost mod frame on the UI thread now, "" none
};
constexpr char kMagic[8] = { 'C', 'U', 'B', 'A', 'Y', 'S', 'S', '1' };

HANDLE g_file = INVALID_HANDLE_VALUE;
HANDLE g_map = nullptr;
Sentinel* g_view = nullptr;
bool g_ownsSentinel = false;           // N3: only delete session.dat on stop() when this process created it
std::wstring g_path;
Safe g_safe = Safe::No;

enum class Choice { WithoutMod, NoMods, Normal };

bool chinese() { return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE; }
const wchar_t* T(const wchar_t* en, const wchar_t* zh) { return chinese() ? zh : en; }

std::string envVar(const char* name)
{
    char buf[64];
    DWORD n = GetEnvironmentVariableA(name, buf, sizeof buf);
    return n && n < sizeof buf ? std::string(buf, n) : std::string();
}

bool testInstance()
{
    std::string id = envVar("CUBAYS_INSTANCE");
    return !id.empty() && _stricmp(id.c_str(), "A") != 0;
}

// Rework M5: Shift+C must not fire when Ctrl, Alt or Win is down, and both keys must stay held briefly
// so an accidental tap during typing does not trigger safe mode (0 ms cost when keys are not down).
bool safeKeyDown()
{
    auto down = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
    return down(VK_SHIFT) && down('C') &&
           !down(VK_CONTROL) && !down(VK_MENU) && !down(VK_LWIN) && !down(VK_RWIN);
}

bool safeKeyHeld()
{
    if (!safeKeyDown()) return false;
    constexpr ULONGLONG kHoldMs = 250;
    ULONGLONG t0 = GetTickCount64();
    while (GetTickCount64() - t0 < kHoldMs) {
        Sleep(20);
        if (!safeKeyDown()) return false;
    }
    return true;
}

// Rework R11 / N3: check whether the previous session's PID is still alive and is the same Cubase process
// (image name Cubase*.exe, creation time <= sentinelStarted + small clock skew so a recycled PID is rejected).
bool previousProcessAlive(DWORD pid, ULONGLONG sentinelStarted)
{
    if (!pid || pid == GetCurrentProcessId()) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    DWORD code = 0;
    FILETIME createFt{}, exitFt{}, kernFt{}, userFt{};
    wchar_t img[MAX_PATH]{};
    DWORD imgLen = MAX_PATH;
    bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE &&
                 GetProcessTimes(h, &createFt, &exitFt, &kernFt, &userFt) &&
                 QueryFullProcessImageNameW(h, 0, img, &imgLen) && imgLen > 0;
    CloseHandle(h);
    if (!alive) return false;
    const wchar_t* base = img;
    for (const wchar_t* p = img; *p; ++p) if (*p == L'\\' || *p == L'/') base = p + 1;
    size_t blen = wcslen(base);
    if (blen < 10 || _wcsnicmp(base, L"Cubase", 6) != 0 || _wcsicmp(base + blen - 4, L".exe") != 0)
        return false;
    if (!sentinelStarted) return true;
    ULONGLONG created = ((ULONGLONG)createFt.dwHighDateTime << 32) | createFt.dwLowDateTime;
    constexpr ULONGLONG kClockSkew = 5ull * 10000000ull;   // 5 s small clock skew (created <= sentinelStarted)
    return created <= sentinelStarted + kClockSkew;
}

std::string timeText(ULONGLONG ft)
{
    FILETIME utc{ (DWORD)ft, (DWORD)(ft >> 32) }, local;
    SYSTEMTIME st{};
    if (!ft || !FileTimeToLocalFileTime(&utc, &local) || !FileTimeToSystemTime(&local, &st)) return "?";
    char buf[32];
    snprintf(buf, sizeof buf, "%04u-%02u-%02u %02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    return buf;
}

ULONGLONG now()
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return ((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

// The last session's sentinel: false when there is none (a clean exit, or the first start).
bool readLast(Sentinel& s, bool& valid)
{
    HANDLE f = CreateFileW(g_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD got = 0;
    memset(&s, 0, sizeof s);
    valid = ReadFile(f, &s, sizeof s, &got, nullptr) && got == sizeof s && !memcmp(s.magic, kMagic, sizeof kMagic);
    CloseHandle(f);
    s.owner[sizeof s.owner - 1] = 0;
    return true;
}

// The id the sentinel holds, when it is an installed mod (a torn write or a removed mod counts as none).
std::string ownerOf(const Sentinel& s, std::string& name)
{
    std::string id = s.owner;
    if (id.empty() || id.find_first_of("\\/:") != std::string::npos || id.find("..") != std::string::npos) return {};
    std::ifstream f(modsDir() + L"\\" + widen(id) + L"\\mod.json", std::ios::binary);
    if (!f) return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    json::Value v;
    std::string err;
    name = json::parse(ss.str(), v, err) ? v["name"].str(id) : id;
    return id;
}

// ---------------------------------------------------------------- guard prompt
struct Prompt {
    std::wstring modName;              // "" when no mod frame was running
    int unclean = 0;
    Choice def = Choice::Normal;
    bool timeout = false;              // test instance: the default after 30 s
    bool defaulted = false;            // out: closed without a choice, or timed out
    bool loggedVisible = false;        // test instance: log visible z-order once on first timer
};
constexpr int kWithout = 101, kNoMods = 102, kNormal = 103;
constexpr UINT kTimeoutMs = 30000;

int buttonOf(Choice c) { return c == Choice::WithoutMod ? kWithout : c == Choice::NoMods ? kNoMods : kNormal; }

// Logs visible top-level windows of this process (plus the prompt itself even before show) in EnumWindows z-order
// (front to back) with WS_EX_TOPMOST. On test instances this records Cubase's splash / licence window (H?1).
void logProcessZOrder(const char* phase, HWND promptHwnd)
{
    struct Ctx { DWORD pid; HWND prompt; int z; const char* phase; } ctx{ GetCurrentProcessId(), promptHwnd, 0, phase };
    EnumWindows([](HWND w, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(lp);
        bool vis = IsWindowVisible(w) != 0;
        if (!vis && w != c->prompt) return TRUE;
        if (vis) ++c->z;
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        if (pid != c->pid) return TRUE;
        wchar_t cls[96]{}, title[128]{};
        GetClassNameW(w, cls, 96);
        GetWindowTextW(w, title, 128);
        LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
        RECT r{};
        GetWindowRect(w, &r);
        CU_LOGI("crash guard z-order (%s): z=%d vis=%d hwnd=%p%s topmost=%d class='%s' title='%s' rect=%ld,%ld,%ld,%ld",
                c->phase, c->z, vis ? 1 : 0, (void*)w, w == c->prompt ? " [prompt]" : "", (ex & WS_EX_TOPMOST) ? 1 : 0,
                narrow(cls).c_str(), narrow(title).c_str(), r.left, r.top, r.right, r.bottom);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
}

HRESULT CALLBACK promptCallback(HWND h, UINT msg, WPARAM w, LPARAM, LONG_PTR ref)
{
    auto* p = reinterpret_cast<Prompt*>(ref);
    if (msg == TDN_CREATED) {
        if (p->timeout) logProcessZOrder("before topmost", h);
        // Make the prompt impossible to hide behind Cubase's splash / licence-check window (H?1).
        SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        if (p->timeout) logProcessZOrder("after topmost", h);
    } else if (msg == TDN_TIMER) {
        if (p->timeout && !p->loggedVisible) {
            p->loggedVisible = true;
            logProcessZOrder("visible", h);
        }
        if (p->timeout && !p->defaulted && w >= kTimeoutMs) {
            CU_LOGW("crash guard prompt: not answered in %u s on a test instance, the default is taken", kTimeoutMs / 1000);
            p->defaulted = true;
            PostMessageW(h, TDM_CLICK_BUTTON, buttonOf(p->def), 0);
        }
    }
    return S_OK;
}

using TaskDialogIndirectFn = HRESULT(WINAPI*)(const TASKDIALOGCONFIG*, int*, int*, BOOL*);

// TaskDialogIndirect lives in comctl32 v6 only: activated here through shell32's comctl32 v6 manifest (resource 124),
// whatever Cubase's own activation context is. 0 when it could not be shown.
int showTaskDialog(const TASKDIALOGCONFIG& cfg)
{
    if (envVar("CUBAYS_GUARD_FALLBACK") == "1") return 0;   // test switch to exercise the MessageBox fallback
    ACTCTXW ac{ sizeof ac };
    ac.dwFlags = ACTCTX_FLAG_RESOURCE_NAME_VALID | ACTCTX_FLAG_HMODULE_VALID;
    ac.hModule = LoadLibraryW(L"shell32.dll");
    ac.lpResourceName = MAKEINTRESOURCEW(124);
    HANDLE ctx = ac.hModule ? CreateActCtxW(&ac) : INVALID_HANDLE_VALUE;
    ULONG_PTR cookie = 0;
    bool active = ctx != INVALID_HANDLE_VALUE && ActivateActCtx(ctx, &cookie);
    int button = 0;
    HMODULE cc = LoadLibraryW(L"comctl32.dll");
    auto fn = cc ? (TaskDialogIndirectFn)GetProcAddress(cc, "TaskDialogIndirect") : nullptr;
    if (!fn || FAILED(fn(&cfg, &button, nullptr, nullptr))) button = 0;
    if (active) DeactivateActCtx(0, cookie);
    if (ctx != INVALID_HANDLE_VALUE) ReleaseActCtx(ctx);
    return button;
}

// Fallback MessageBoxW timeout (review L1): on a test instance, capture the #32770 HWND via a thread CBT hook
// and end it after kTimeoutMs so the fallback never hangs startup either.
HWND g_fallbackBox = nullptr;
Prompt* g_fallbackPrompt = nullptr;

LRESULT CALLBACK fallbackCbt(int code, WPARAM w, LPARAM l)
{
    if (code == HCBT_CREATEWND && !g_fallbackBox) {
        wchar_t cls[16]{};
        if (GetClassNameW((HWND)w, cls, 16) && !wcscmp(cls, L"#32770")) g_fallbackBox = (HWND)w;
    } else if (code == HCBT_DESTROYWND && (HWND)w == g_fallbackBox) {
        g_fallbackBox = nullptr;
    }
    return CallNextHookEx(nullptr, code, w, l);
}

VOID CALLBACK fallbackTimer(HWND, UINT, UINT_PTR, DWORD)
{
    if (!g_fallbackPrompt || g_fallbackPrompt->defaulted || !g_fallbackBox || !IsWindow(g_fallbackBox)) return;
    CU_LOGW("crash guard prompt (MessageBox fallback): not answered in %u s on a test instance, the default is taken",
            kTimeoutMs / 1000);
    g_fallbackPrompt->defaulted = true;
    EndDialog(g_fallbackBox, 0);
}

int showFallbackBox(Prompt& p, const std::wstring& text, UINT type)
{
    HHOOK hook = nullptr;
    UINT_PTR timer = 0;
    if (p.timeout) {
        g_fallbackBox = nullptr;
        g_fallbackPrompt = &p;
        hook = SetWindowsHookExW(WH_CBT, &fallbackCbt, nullptr, GetCurrentThreadId());
        timer = SetTimer(nullptr, 0, kTimeoutMs, &fallbackTimer);
    }
    int r = MessageBoxW(nullptr, text.c_str(), L"Cubays", type);
    if (timer) KillTimer(nullptr, timer);
    if (hook) UnhookWindowsHookEx(hook);
    g_fallbackBox = nullptr;
    g_fallbackPrompt = nullptr;
    return r;
}

Choice ask(Prompt& p)
{
    std::wstring head = T(L"Cubase did not close normally last time", L"Cubase 上次没有正常关闭");
    std::wstring body;
    if (!p.modName.empty()) {
        body = std::wstring(T(L"The mod “", L"Cubase 结束时，Mod “")) + p.modName +
               T(L"” was running when Cubase ended. Cubays can keep it switched off; Settings > Mods switches it on again.",
                 L"”正在运行。Cubays 可以让它保持关闭；在“设置 > Mods”里可以重新打开它。");
    } else {
        wchar_t n[96];
        swprintf_s(n, T(L"No mod was running at that moment (%d time(s) in a row).", L"当时没有 Mod 在运行（连续 %d 次）。"), p.unclean);
        body = n;
        if (p.def == Choice::NoMods) body += T(L" Cubays suggests starting without mods this time.", L"建议这次不带 Mod 启动。");
    }
    std::wstring without = std::wstring(T(L"Start without ", L"不带 ")) + p.modName + T(L"", L" 启动");
    std::wstring withoutNote = T(L"\nIt stays off until you switch it on in Settings > Mods.", L"\n在“设置 > Mods”里打开之前，它保持关闭。");
    std::wstring w1 = without + withoutNote;
    std::wstring w2 = std::wstring(T(L"Start without mods", L"不带 Mod 启动")) +
                      T(L"\nThis session only: no mod runs; Settings > Mods says why.", L"\n仅本次：不运行任何 Mod；“设置 > Mods”里会说明原因。");
    std::wstring w3 = std::wstring(T(L"Start normally", L"正常启动")) +
                      T(L"\nEvery switched-on mod starts.", L"\n所有已打开的 Mod 都会启动。");
    TASKDIALOG_BUTTON buttons[3];
    UINT nb = 0;
    if (!p.modName.empty()) buttons[nb++] = { kWithout, w1.c_str() };
    buttons[nb++] = { kNoMods, w2.c_str() };
    buttons[nb++] = { kNormal, w3.c_str() };
    std::wstring foot = T(L"Test instance: closes by itself after 30 s with the default.", L"测试实例：30 秒后自动按默认选项关闭。");

    TASKDIALOGCONFIG cfg{ sizeof cfg };
    cfg.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION | TDF_CALLBACK_TIMER;
    cfg.pszWindowTitle = L"Cubays";
    cfg.pszMainIcon = TD_WARNING_ICON;
    cfg.pszMainInstruction = head.c_str();
    cfg.pszContent = body.c_str();
    cfg.cButtons = nb;
    cfg.pButtons = buttons;
    cfg.nDefaultButton = buttonOf(p.def);
    cfg.pszFooter = p.timeout ? foot.c_str() : nullptr;
    cfg.pfCallback = &promptCallback;
    cfg.lpCallbackData = reinterpret_cast<LONG_PTR>(&p);
    int b = showTaskDialog(cfg);
    if (!b) {                          // no TaskDialog: a topmost message box with the same three answers + 30 s test default
        std::wstring text = head + L"\n\n" + body + L"\n\n" +
            (p.modName.empty() ? std::wstring(T(L"Yes: start without mods.\nNo: start normally.", L"是：不带 Mod 启动。\n否：正常启动。"))
                               : without + T(L"? (Yes)\nNo: start without mods.\nCancel (or closing this box): start normally.",
                                             L"？（是）\n否：不带 Mod 启动。\n取消（或关闭此框）：正常启动。"));
        if (p.timeout) text += L"\n\n" + foot;
        UINT type = (p.modName.empty() ? MB_YESNO : MB_YESNOCANCEL) | MB_ICONWARNING | MB_TOPMOST |
                    (p.timeout ? 0 : MB_SETFOREGROUND);
        int r = showFallbackBox(p, text, type);
        if (p.modName.empty()) b = r == IDYES ? kNoMods : r == IDNO ? kNormal : 0;
        else b = r == IDYES ? kWithout : r == IDNO ? kNoMods : r == IDCANCEL ? kNormal : 0;
    }
    if (!p.defaulted && b == kWithout) return Choice::WithoutMod;
    if (!p.defaulted && b == kNoMods) return Choice::NoMods;
    if (!p.defaulted && b == kNormal) return Choice::Normal;
    if (!p.defaulted) CU_LOGI("crash guard prompt: closed without a choice, the default is taken");
    p.defaulted = true;
    return p.def;
}

const char* choiceName(Choice c)
{
    return c == Choice::WithoutMod ? "start without that mod" : c == Choice::NoMods ? "start without mods" : "start normally";
}

// This session's sentinel, mapped; `unclean` carried over.
void open(DWORD unclean)
{
    // Rework R11: share read+delete so an overlapping cleanup or relaunch never hits a sharing violation.
    g_file = CreateFileW(g_path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                         CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_file == INVALID_HANDLE_VALUE) { CU_LOGW("crash sentinel: cannot create session.dat (%lu)", GetLastError()); return; }
    g_map = CreateFileMappingW(g_file, nullptr, PAGE_READWRITE, 0, sizeof(Sentinel), nullptr);
    g_view = g_map ? static_cast<Sentinel*>(MapViewOfFile(g_map, FILE_MAP_WRITE, 0, 0, sizeof(Sentinel))) : nullptr;
    if (!g_view) {
        CU_LOGW("crash sentinel: cannot map session.dat (%lu)", GetLastError());
        if (g_map) CloseHandle(g_map);
        CloseHandle(g_file);
        g_map = nullptr;
        g_file = INVALID_HANDLE_VALUE;
        DeleteFileW(g_path.c_str());
        return;
    }
    memset(g_view, 0, sizeof *g_view);
    memcpy(g_view->magic, kMagic, sizeof kMagic);
    g_view->pid = GetCurrentProcessId();
    g_view->uncleanBefore = unclean;
    g_view->started = now();
    g_ownsSentinel = true;
}

} // namespace

void start()
{
    g_path = dataDir() + L"\\session.dat";
    bool key = safeKeyHeld();
    bool env = envVar("CUBAYS_SAFE") == "1";
    Safe deliberate = key ? Safe::Key : env ? Safe::Env : Safe::No;
    if (key) CU_LOGI("safe mode: Shift+C held at start");
    else if (env) CU_LOGI("safe mode: CUBAYS_SAFE=1 (the safe-mode shortcut or the environment)");

    Sentinel last;
    bool valid = false;
    DWORD unclean = 0;
    bool prevStillAlive = false;
    bool haveLast = readLast(last, valid);
    // Rework R11: if an overlapping previous Cubase process (e.g. Restart Application) is still shutting down, wait
    // briefly for it to exit and delete session.dat before treating the file as a crash sentinel.
    if (haveLast && valid && previousProcessAlive(last.pid, last.started)) {
        CU_LOGI("crash sentinel: previous session pid %lu is still exiting, waiting up to 3 s", last.pid);
        ULONGLONG t0 = GetTickCount64();
        while (GetTickCount64() - t0 < 3000) {
            Sleep(100);
            haveLast = readLast(last, valid);
            if (!haveLast || !valid || !previousProcessAlive(last.pid, last.started)) break;
        }
        prevStillAlive = haveLast && valid && previousProcessAlive(last.pid, last.started);
        if (prevStillAlive)
            CU_LOGW("crash sentinel: previous session pid %lu is still running after 3 s - leaving its session.dat untouched (this session has no crash sentinel)", last.pid);
        else if (!haveLast)
            CU_LOGI("crash sentinel: previous session exited cleanly and removed session.dat");
    }
    if (haveLast && !prevStillAlive) {
        std::string name;
        std::string owner = valid ? ownerOf(last, name) : std::string();
        unclean = owner.empty() ? (valid ? last.uncleanBefore : 0) + 1 : 0;
        if (!owner.empty())
            CU_LOGW("crash sentinel: the last session (pid %lu, started %s) ended without Cubays stopping while the "
                    "callback of mod %s ran", last.pid, timeText(last.started).c_str(), owner.c_str());
        else
            CU_LOGW("crash sentinel: the last session (pid %lu, started %s) ended without Cubays stopping, no mod callback "
                    "running (%lu unclean exit(s) in a row%s)", valid ? last.pid : 0, valid ? timeText(last.started).c_str() : "?",
                    unclean, valid ? "" : "; session.dat unreadable");
        Prompt p;
        p.modName = widen(name);
        p.unclean = (int)unclean;
        p.def = !owner.empty() ? Choice::WithoutMod : unclean >= 2 ? Choice::NoMods : Choice::Normal;
        Choice c = p.def;
        std::string answer = envVar("CUBAYS_GUARD");
        if (deliberate != Safe::No) {
            CU_LOGI("crash guard prompt: not shown (safe mode chosen at start), the default is taken: %s", choiceName(c));
        } else if (!answer.empty()) {
            p.defaulted = answer != "without" && answer != "nomods" && answer != "normal";
            c = answer == "without" && !owner.empty() ? Choice::WithoutMod : answer == "nomods" ? Choice::NoMods
              : answer == "normal" ? Choice::Normal : p.def;
            CU_LOGI("crash guard prompt: answered by CUBAYS_GUARD=%s: %s", answer.c_str(), choiceName(c));
        } else {
            p.timeout = testInstance();
            CU_LOGI("crash guard prompt: shown (default: %s)", choiceName(p.def));
            c = ask(p);
            CU_LOGI("crash guard prompt: %s", choiceName(c));
        }
        // What the user did not choose follows the thresholds: the mod that was running stays off unless "start
        // normally" was chosen; safe mode by the unclean-exit threshold only when the prompt was not answered.
        if (!owner.empty() && c != Choice::Normal) {
            addCrashed(owner, "it was running when Cubase ended unexpectedly (session started " + timeText(last.started) + ")");
            CU_LOGW("[%s] switched off after the last session ended while it ran: on mods.json \"crashed\" until it is switched on again", owner.c_str());
        }
        if (c == Choice::NoMods && deliberate == Safe::No) g_safe = p.defaulted ? Safe::Unclean : Safe::Prompt;
    }
    if (deliberate != Safe::No) g_safe = deliberate;
    if (g_safe != Safe::No) CU_LOGW("safe mode: no mod runs this session");
    // Rework R3 / N11: clear one-shot launch variables so Cubase's Restart Application never inherits safe mode or
    // one-shot guard overrides. On a test instance, keep CUBAYS_GUARD=normal (start-cubase.ps1's default) so a
    // relaunched test instance with a stale sentinel still starts normally instead of timing out with "without mod".
    SetEnvironmentVariableW(L"CUBAYS_SAFE", nullptr);
    SetEnvironmentVariableW(L"CUBAYS_GUARD_FALLBACK", nullptr);
    if (!testInstance() || envVar("CUBAYS_GUARD") != "normal")
        SetEnvironmentVariableW(L"CUBAYS_GUARD", nullptr);
    if (!prevStillAlive) {
        open(unclean);
        if (g_view) CU_LOGI("crash sentinel: session.dat open (%lu unclean exit(s) before this session)", unclean);
    }
}

void stop()
{
    bool owned = g_ownsSentinel;
    g_ownsSentinel = false;
    if (g_view) UnmapViewOfFile(g_view);
    if (g_map) CloseHandle(g_map);
    if (g_file != INVALID_HANDLE_VALUE) CloseHandle(g_file);
    g_view = nullptr;
    g_map = nullptr;
    g_file = INVALID_HANDLE_VALUE;
    if (owned && !g_path.empty() && DeleteFileW(g_path.c_str()))
        CU_LOGI("crash sentinel: session.dat deleted (clean exit)");
}

Safe safeMode() { return g_safe; }

void enterOwner(const char* id)
{
    if (!g_view) return;
    if (!id || !id[0] || !strcmp(id, product::kId) || !strcmp(id, product::kUiModuleId)) {
        g_view->owner[0] = 0;
        return;
    }
    size_t n = strnlen(id, sizeof g_view->owner - 1);
    g_view->owner[0] = 0;
    if (n > 1) memcpy(g_view->owner + 1, id + 1, n - 1);
    g_view->owner[n] = 0;
    g_view->owner[0] = id[0];          // last: a torn write never leaves a whole wrong id
}

void leaveOwner()
{
    if (g_view) g_view->owner[0] = 0;
}

} // namespace cucu::safestart
