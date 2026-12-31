// Core service "cubays.exp.view": whether selecting or showing would take the keyboard from where the owner types
// (service_view_internal.h).
#include <windows.h>
#include <iterator>
#include "canvas.h"
#include "cubase.h"
#include "service_checks.h"
#include "service_view_internal.h"
#include "symbols.h"

namespace cucu::service::view {

namespace {

struct {
    void**  desktop = nullptr;
    int32_t offFocus = 0;
} a;

bool isTextField(HWND h)
{
    wchar_t cls[64]{};
    return GetClassNameW(h, cls, static_cast<int>(std::size(cls))) && (!_wcsicmp(cls, L"Edit") || !_wcsnicmp(cls, L"RichEdit", 8));
}

// A mod's page (WebView2) belongs to a process of its own, and the keys go there.
bool ofOtherProcess(HWND h)
{
    DWORD process = 0;
    GetWindowThreadProcessId(h, &process);
    return process != GetCurrentProcessId();
}

} // namespace

bool resolveTyping(std::string& why)
{
    a.desktop = reinterpret_cast<void**>(sym::get("gDesktop"));
    if (!a.desktop) { why = "missing symbols: gDesktop"; return false; }
    return requireOff("UDesktop.focusView", a.offFocus, why);
}

// When the events that are selected change, Cubase builds the info line anew (0x2DF5CA0) and takes the focus from every view
// of the window: an open text field of Cubase ends, and what the owner types next would be key commands. A mod's canvas
// and its text field are no such view, they keep the keyboard.
bool typesInWindow()
{
    void* hwnd = nullptr;
    const HWND focus = GetFocus();
    return focus && isTextField(focus) && *a.desktop && cb::at<void*>(*a.desktop, a.offFocus)
        && cb::activeProjectWindow(hwnd) && GetAncestor(focus, GA_ROOT) == hwnd;
}

bool typesInLowerZone()
{
    const HWND focus = GetFocus();
    if (!focus || !(isTextField(focus) || ofOtherProcess(focus))) return false;
    for (Canvas* c : Canvas::all())
        if (c->frame() && c->binding() && c->binding()->zone == CU_ZONE_LOWER && (c->hwnd() == focus || IsChild(c->hwnd(), focus))) return true;
    return false;
}

} // namespace cucu::service::view
