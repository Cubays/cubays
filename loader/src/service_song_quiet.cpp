// cubays.exp.song: the moment in which a request goes to Cubase. Cubase drops a render when a switch to another project comes
// between the request and its progress window, and works wrongly from then on (its own export crashes). So clicks and shortcuts
// for Cubase's windows are dropped for that moment, as its progress window does it afterwards. No window is disabled for it:
// nothing can stay behind, and focus and foreground are not touched.
#include <windows.h>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "log.h"
#include "runtime.h"
#include "service_checks.h"
#include "service_song_host.h"
#include "service_song_logic.h"

namespace cucu::service::song {

namespace {

Pause g_pause;
HHOOK g_hook = nullptr;

std::wstring classOf(HWND h)
{
    wchar_t name[64]{};
    return h && GetClassNameW(h, name, 64) ? name : L"";
}
bool cubaseWindow(HWND h) { return h && classOf(GetAncestor(h, GA_ROOT)).starts_with(L"SteinbergWindowClass"); }   // with a suffix of its own in every process
bool dropped(const MSG& m)
{
    if (!isPress(m.message)) return false;
    return m.message == WM_KEYDOWN || m.message == WM_SYSKEYDOWN ? keysReachCubase(m.hwnd) : cubaseWindow(m.hwnd);
}

// Real input is posted. The newest hook is asked first, so no other one of the core acts on what is dropped here.
LRESULT CALLBACK onMessage(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && wp == PM_REMOVE && g_pause.on(GetTickCount64()))
        if (MSG* m = reinterpret_cast<MSG*>(lp); m && dropped(*m)) m->message = WM_NULL;
    return CallNextHookEx(nullptr, code, wp, lp);
}

void pauseInput()
{
    if (!g_hook) g_hook = SetWindowsHookExW(WH_GETMESSAGE, &onMessage, nullptr, GetCurrentThreadId());
    if (!g_hook) CU_LOGW("cubays.exp.song: input is not paused for a request (error %lu)", GetLastError());
    g_pause.begin(GetTickCount64());
}

} // namespace

bool keysReachCubase(HWND focus)
{
    if (!cubaseWindow(focus)) return false;
    std::vector<std::wstring> classes;
    for (HWND h = focus; h; h = GetAncestor(h, GA_PARENT)) classes.push_back(classOf(h));
    return keyForCubase(classes);
}

// A mouse button or key that is down, a menu or a list: what the user does with it next must still reach Cubase.
bool inHand()
{
    BYTE keys[256]{};                                                    // the mouse buttons are in it
    if (GetCapture() || !GetKeyboardState(keys)) return true;
    // Released over another program (Alt+Tab), a key stays down here: it must be down on the keyboard too.
    const int last = keysReachCubase(GetFocus()) ? 255 : VK_XBUTTON2;    // who types elsewhere holds a mouse button at most
    for (int key = 1; key <= last; ++key) if (keys[key] & 0x80 && GetAsyncKeyState(key) < 0) return true;
    GUITHREADINFO gi{ sizeof gi };
    if (GetGUIThreadInfo(GetCurrentThreadId(), &gi) && (gi.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE))) return true;
    return popupOpen() == 1;
}

void resumeInput()
{
    g_pause.end();
    if (g_hook) UnhookWindowsHookEx(std::exchange(g_hook, nullptr));
}

void whenQuiet(std::function<void(bool quiet)> then)
{
    auto ticker = std::make_shared<int>(0);
    auto approach = std::make_shared<Approach>(GetTickCount64());
    *ticker = addTicker([ticker, approach, then = std::move(then)] {
        switch (approach->step(inHand(), GetTickCount64())) {
        case Approach::Wait:
            if (dialogOpen() != 0) resumeInput();        // one that has opened meanwhile takes input; the request is refused then
            return;
        case Approach::Hold: return pauseInput();
        case Approach::Busy: removeTicker(*ticker); return then(false);
        case Approach::Go: break;
        }
        removeTicker(*ticker);
        auto end = std::make_shared<int>(0);
        *end = addTicker([end] {                         // Cubase's progress window takes over, or it took too long
            if (g_pause.on(GetTickCount64()) && dialogOpen() == 0) return;
            removeTicker(*end);
            resumeInput();
        }, "song input");
        then(true);
    }, "song request");
}

} // namespace cucu::service::song
