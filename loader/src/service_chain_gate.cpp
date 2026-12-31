// Core service "cubays.exp.chain": which channel an id means, whether a write can start now, and how every write runs.
#include <windows.h>
#include <cstring>
#include "cubase.h"
#include "log.h"
#include "service_chain_api.h"
#include "service_plugins_internal.h"
#include "service_synth_setfx.h"
#include "undo.h"

namespace cucu::service::chain_api {

namespace ci = chain_internal;
namespace mi = mixer_internal;

namespace {

mixer::logic::Origins& g_origins = *new mixer::logic::Origins;   // UI thread; heap-allocated: lives until OS exit
bool g_loading = false;                                          // UI thread: a load or a removal runs

void changeLoading(void (*fn)(void*), void* ctx)
{
    g_loading = true;
    __try { mi::withoutLinks(fn, ctx); }
    __finally { g_loading = false; }
}

GUITHREADINFO guiState()
{
    GUITHREADINFO gui{};
    gui.cbSize = sizeof gui;
    if (!GetGUIThreadInfo(GetCurrentThreadId(), &gui)) gui = {};
    return gui;
}

struct Fault {
    DWORD     code;
    uintptr_t at;        // the instruction
    uintptr_t access;    // of an access violation: 0 read, 1 write, 8 execute
    uintptr_t address;
};

long note(const EXCEPTION_POINTERS* e, Fault& f)
{
    const EXCEPTION_RECORD& r = *e->ExceptionRecord;
    f = { r.ExceptionCode, reinterpret_cast<uintptr_t>(r.ExceptionAddress), 0, 0 };
    if (r.NumberParameters >= 2) { f.access = r.ExceptionInformation[0]; f.address = r.ExceptionInformation[1]; }
    return cb::faultFilterOuter();
}

void logFault(const char* what, CuDeviceId id, const Fault& f)
{
    HMODULE m = nullptr;
    char path[MAX_PATH] = "";
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(f.at), &m))
        GetModuleFileNameA(m, path, sizeof path);
    const char* name = strrchr(path, '\\');
    CU_LOGW("chain: %s faulted (channel %llu): %08lX at %s+0x%llx, access %llu of 0x%llx", what, (unsigned long long)id, f.code,
            name ? name + 1 : "?", (unsigned long long)(f.at - reinterpret_cast<uintptr_t>(m)), (unsigned long long)f.access,
            (unsigned long long)f.address);
}

} // namespace

bool runLogged(void (*fn)(void*), void* ctx, const char* what, CuDeviceId id)
{
    Fault f{};
    __try { fn(ctx); return true; }
    __except (note(GetExceptionInformation(), f)) {}
    logFault(what, id, f);
    return false;
}

CuDeviceId idOf(void* dev)
{
    uint64_t id = 0;
    return dev && cb::deviceInstanceId(dev, &id) ? id : 0;
}

int channelById(CuDeviceId id, Channel& ch)
{
    if (!onUiThread() || !id) return CU_CHAIN_BAD_ARG;
    void* root = cb::activeRoot();
    if (!root) return CU_CHAIN_OTHER_PROJECT;
    if (!guarded("channel", id, [&] { ch = mi::channelOfDevice(plugins_internal::resolveDeviceById(id)); })) return CU_CHAIN_UNKNOWN;
    if (!ch.dev) return g_origins.missing(id, root) == CU_MIX_OTHER_PROJECT ? CU_CHAIN_OTHER_PROJECT : CU_CHAIN_GONE;
    g_origins.note(id, root);
    return CU_CHAIN_OK;
}

bool listOpen()
{
    return popupOpen() != 0 || (guiState().flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE)) != 0;
}

int freeNow()
{
    const int dialog = dialogOpen();
    if (dialog) return dialog < 0 ? CU_CHAIN_UNKNOWN : CU_CHAIN_DIALOG_OPEN;
    const GUITHREADINFO gui = guiState();
    if (listOpen() || (gui.flags & GUI_INMOVESIZE) || gui.hwndCapture) return CU_CHAIN_BUSY;
    if (g_loading || synth_setfx::anyInSetFx() || undo::inProgress()) return CU_CHAIN_BUSY;
    // Every write suspends the links, and with that Cubase would forget the linked values of a control that is held.
    bool held = false;
    if (!guarded("links", 0, [&] { held = ci::changing() || mi::linkHeld(); })) return CU_CHAIN_UNKNOWN;
    return held ? CU_CHAIN_BUSY : CU_CHAIN_OK;
}

int ready()
{
    if (!onUiThread()) return CU_CHAIN_BAD_ARG;
    if (!cb::activeRoot()) return CU_CHAIN_OTHER_PROJECT;
    if (int r = freeNow()) return r;
    bool rec = false;
    if (!guarded("recording", 0, [&] { rec = ci::recording(); })) return CU_CHAIN_UNKNOWN;
    return rec ? CU_CHAIN_RECORDING : CU_CHAIN_OK;
}

void change(void (*fn)(void*), void* ctx, bool loading)
{
    if (loading) changeLoading(fn, ctx);
    else mi::withoutLinks(fn, ctx);
}

} // namespace cucu::service::chain_api
