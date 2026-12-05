// CubaysCore.dll entry points, called by the stub (Cubays.dll in Shared Components).
#include <windows.h>
#include "runtime.h"

namespace Steinberg { class FUnknown; }

#include "log.h"

extern "C" __declspec(dllexport) void CubaysCoreStart(Steinberg::FUnknown* hostContext)
{
    try { cucu::runtimeStart(hostContext); }
    catch (...) { CU_LOGE("exception during start"); }
}

extern "C" __declspec(dllexport) void CubaysCoreStop()
{
    try { cucu::runtimeStop(); }
    catch (...) {}
}

BOOL APIENTRY DllMain(HMODULE mod, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(mod);
        cucu::setSelfModule(mod);
    }
    return TRUE;
}
