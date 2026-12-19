// Core service "cubays.exp.skin" v1 (sdk/include/cubays/service_skin.h):
//   - enable/disable bound controller values (IValue::setActive / isActive)
//   - read Win32 HWND of an attached skin view's window (reusing platformWindowOf + IWin32Window::getHwnd)
//   - safely close exact UPanel / UPopupWindow windows (never Cubase's main project window).
// UI thread only; requires verified symbol map.
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <cubays/service_skin.h>
#include "controller.h"
#include "hooks.h"
#include "log.h"
#include "runtime.h"
#include "service_logic.h"
#include "symbols.h"

namespace cucu::service {

namespace {

constexpr uint8_t kIWin32WindowIid[16] = {
    0x43, 0xBE, 0x06, 0xC4, 0xB9, 0xAD, 0x43, 0xC8,
    0x90, 0xBA, 0x16, 0x14, 0xD9, 0xB9, 0x2B, 0x62,
};
constexpr int32_t kComResultOk = 0;

struct SkinSyms {
    void* vtUPanel = nullptr;
    void* vtUPopupWindow = nullptr;
    void* vtValue = nullptr;
    void* vtIntValue = nullptr;
    void* vtIntDefValue = nullptr;
    void* vtStringValue = nullptr;

    int offPlatformHolder = 0;
    int offPlatformWindow = 0;
    int offIValueSubobj = 0;
    int slotIValueSetActive = 0;
    int slotIValueIsActive = 0;
    int slotUViewGetWindow = 0;
    int slotUWindowClose = 0;
    int slotIWin32Hwnd = 0;
};

SkinSyms g_skin;

void* safeVtable(const void* obj)
{
    void* vt = nullptr;
    if (obj) hooks::safeCopy(obj, &vt, sizeof(vt));
    return vt;
}

void* vslotFn(const void* obj, int slot)
{
    if (!obj || slot < 0) return nullptr;
    void* vt = safeVtable(obj);
    void* fn = nullptr;
    if (vt) hooks::safeCopy(static_cast<const char*>(vt) + static_cast<ptrdiff_t>(slot) * 8, &fn, sizeof(fn));
    return fn;
}

template <class R, class... A>
bool sehCallR(R& out, void* fn, A... args)
{
    if (!fn) return false;
    __try {
        out = reinterpret_cast<R(__fastcall*)(A...)>(fn)(args...);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <class... A>
bool sehCallV(void* fn, A... args)
{
    if (!fn) return false;
    __try {
        reinterpret_cast<void(__fastcall*)(A...)>(fn)(args...);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool isBindingValueSubclass(const void* val)
{
    void* vt = safeVtable(val);
    if (!vt) return false;
    return vt == g_skin.vtValue || vt == g_skin.vtIntValue ||
           vt == g_skin.vtIntDefValue || vt == g_skin.vtStringValue;
}

void* platformWindowOf(void* uwindow)
{
    void* holder = nullptr;
    void* pw = nullptr;
    if (!uwindow) return nullptr;
    if (!hooks::safeCopy(static_cast<const char*>(uwindow) + g_skin.offPlatformHolder, &holder, sizeof(holder)) || !holder)
        return nullptr;
    return hooks::safeCopy(static_cast<const char*>(holder) + g_skin.offPlatformWindow, &pw, sizeof(pw)) ? pw : nullptr;
}

int svcValueSetActive(CuController c, int tag, int active)
{
    if (!onUiThread()) return CU_SKIN_THREAD;
    if (!c) return CU_SKIN_BAD_ARG;
    void* val = ctrl::liveValue(c, tag);
    if (!val || !isBindingValueSubclass(val)) return CU_SKIN_STALE;
    void* iface = static_cast<char*>(val) + g_skin.offIValueSubobj;
    if (!sehCallV(vslotFn(iface, g_skin.slotIValueSetActive), iface, static_cast<uint8_t>(active ? 1 : 0))) {
        return CU_SKIN_FAILED;
    }
    return CU_SKIN_OK;
}

int svcValueIsActive(CuController c, int tag)
{
    if (!onUiThread()) return CU_SKIN_THREAD;
    if (!c) return CU_SKIN_BAD_ARG;
    void* val = ctrl::liveValue(c, tag);
    if (!val || !isBindingValueSubclass(val)) return CU_SKIN_STALE;
    void* iface = static_cast<char*>(val) + g_skin.offIValueSubobj;
    uint8_t active = 0;
    if (!sehCallR(active, vslotFn(iface, g_skin.slotIValueIsActive), iface)) {
        return CU_SKIN_FAILED;
    }
    return active ? 1 : 0;
}

void* svcViewWindowHwnd(CuView view)
{
    if (!onUiThread() || !view) return nullptr;
    void* win = nullptr;
    if (!sehCallR(win, vslotFn(view, g_skin.slotUViewGetWindow), view) || !win) return nullptr;
    // Only the popup/panel window classes a view lives in are reported (the same gate as viewCloseWindow): a caller
    // must never subclass or measure Cubase's main project window by way of a view that sits in it.
    void* winVt = safeVtable(win);
    if (winVt != g_skin.vtUPanel && winVt != g_skin.vtUPopupWindow) return nullptr;
    void* pwin = platformWindowOf(win);
    if (!pwin) return nullptr;
    void* w32 = nullptr;
    int32_t qr = -1;
    HWND hwnd = nullptr;
    if (sehCallR(qr, vslotFn(pwin, 0), pwin, kIWin32WindowIid, &w32) && qr == kComResultOk && w32) {
        sehCallR(hwnd, vslotFn(w32, g_skin.slotIWin32Hwnd), w32);
        sehCallV(vslotFn(w32, 2), w32);
    }
    if (!hwnd || !IsWindow(hwnd) || GetWindowThreadProcessId(hwnd, nullptr) != GetCurrentThreadId()) return nullptr;
    return static_cast<void*>(hwnd);
}

int svcViewCloseWindow(CuView view)
{
    if (!onUiThread()) return CU_SKIN_THREAD;
    if (!view) return CU_SKIN_BAD_ARG;
    void* win = nullptr;
    if (!sehCallR(win, vslotFn(view, g_skin.slotUViewGetWindow), view) || !win) return 0;
    void* vt = safeVtable(win);
    if (vt != g_skin.vtUPanel && vt != g_skin.vtUPopupWindow) return 0;
    if (!sehCallV(vslotFn(win, g_skin.slotUWindowClose), win)) return CU_SKIN_FAILED;
    return 1;
}

const CuSkinApi kTable = {
    CU_SKIN_API_VERSION, (uint32_t)sizeof(CuSkinApi), 0, 0,
    svcValueSetActive,
    svcValueIsActive,
    svcViewWindowHwnd,
    svcViewCloseWindow,
};

const void* initSkin(std::string& why)
{
    if (!sym::trusted()) { why = "symbol map is not trusted"; return nullptr; }

    g_skin.offPlatformHolder   = sym::off("UWindow.platformHolder", -1);
    g_skin.offPlatformWindow   = sym::off("UWindow.platformWindow", -1);
    g_skin.offIValueSubobj     = sym::off("BindingValue.ivalueSubobj", -1);
    g_skin.slotIValueSetActive = sym::off("IValue.vslot.setActive", -1);
    g_skin.slotIValueIsActive  = sym::off("IValue.vslot.isActive", -1);
    g_skin.slotUViewGetWindow  = sym::off("UView.vslot.getWindow", -1);
    g_skin.slotUWindowClose    = sym::off("UWindow.vslot.close", -1);
    g_skin.slotIWin32Hwnd      = sym::off("IWin32Window.vslot.hwnd", -1);
    if (g_skin.offPlatformHolder <= 0 || g_skin.offPlatformWindow <= 0 || g_skin.offIValueSubobj <= 0 ||
        g_skin.slotIValueSetActive <= 0 || g_skin.slotIValueIsActive <= 0 ||
        g_skin.slotUViewGetWindow <= 0 || g_skin.slotUWindowClose <= 0 ||
        g_skin.slotIWin32Hwnd <= 0) {
        why = "required skin offset/vslot missing from symbol map";
        return nullptr;
    }

    const std::vector<std::pair<std::string, uint32_t>> specs = {
        { ".?AVUView@Steinberg@@", 0 },
        { ".?AVUPanel@Steinberg@@", 0 },
        { ".?AVUPopupWindow@Steinberg@@", 0 },
        { ".?AVValue@Binding@Steinberg@@", 0 },
        { ".?AVValue@Binding@Steinberg@@", static_cast<uint32_t>(g_skin.offIValueSubobj) },
        { ".?AVIntValue@Binding@Steinberg@@", 0 },
        { ".?AVIntDefValue@Binding@Steinberg@@", 0 },
        { ".?AVStringValue@Binding@Steinberg@@", 0 },
        { ".?AVWindow@Platform@UI@Steinberg@@", 0x40 },
    };
    auto vts = hooks::vtablesOf(specs);
    for (size_t i = 0; i < specs.size(); ++i) {
        if (!vts[i]) {
            why = "missing RTTI vtable " + specs[i].first;
            return nullptr;
        }
    }
    if (hooks::vtableSlots(vts[0]) <= (size_t)g_skin.slotUViewGetWindow ||
        hooks::vtableSlots(vts[1]) <= (size_t)g_skin.slotUWindowClose ||
        hooks::vtableSlots(vts[2]) <= (size_t)g_skin.slotUWindowClose ||
        hooks::vtableSlots(vts[4]) <= (size_t)g_skin.slotIValueIsActive ||
        hooks::vtableSlots(vts[8]) <= (size_t)g_skin.slotIWin32Hwnd) {
        why = "skin vtable slot out of bounds";
        return nullptr;
    }

    g_skin.vtUPanel       = reinterpret_cast<void*>(vts[1]);
    g_skin.vtUPopupWindow = reinterpret_cast<void*>(vts[2]);
    g_skin.vtValue        = reinterpret_cast<void*>(vts[3]);
    g_skin.vtIntValue     = reinterpret_cast<void*>(vts[5]);
    g_skin.vtIntDefValue  = reinterpret_cast<void*>(vts[6]);
    g_skin.vtStringValue  = reinterpret_cast<void*>(vts[7]);
    return &kTable;
}

} // namespace

extern const Desc kSkinService = {
    CU_SVC_SKIN_NAME, CU_SKIN_API_VERSION, true, initSkin, nullptr, nullptr, nullptr,
};

} // namespace cucu::service
