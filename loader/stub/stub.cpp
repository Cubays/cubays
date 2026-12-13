// Cubays stub: the only file in "Common Files\Steinberg\Shared Components".
// Cubase starts it as a "Service" component; it loads the real loader
// (CubaysCore.dll) from %APPDATA%\Cubays\runtime through a shadow copy,
// so updating the loader never needs admin rights or an unlocked file - the new
// core is picked up at the next Cubase start. This stub rarely changes.
//
// Cubase's component manager (16.0.5):
//   * loads the DLL with LoadLibraryW, calls InitDll(), GetPluginFactory();
//   * rejects factories without kUnicode unless every class is a legacy category;
//   * instantiates "Service" classes with iid = FUnknown, QIs IPluginBase and calls
//     initialize(context) on the main thread, after menus exist but before the
//     main event loop and before any project window;
//   * may load/unload the DLL once just to enumerate classes, so Init/Exit are
//     refcounted and all real work happens in IPluginBase::initialize.
#include <windows.h>
#include <shlobj.h>
#include <cstring>
#include <string>
#include "pluginterfaces/base/ipluginbase.h"
#include "com.h"
#include "product.h"

using namespace Steinberg;

namespace {

// {6C7E1F0A-3B8D-4F52-9E1C-CB5E0A11C0BA}
constexpr cucu::Guid kServiceCID(0x6C7E1F0A, 0x3B8D, 0x4F52, 0x9E, 0x1C, 0xCB, 0x5E, 0x0A, 0x11, 0xC0, 0xBA);
constexpr const char* kVendor = cucu::product::kVendor;
constexpr const char* kServiceName = cucu::product::kServiceName;
constexpr const char* kVersion = "0.1.0";

LONG g_initCount = 0;

using CoreStartFn = void (*)(FUnknown* hostContext);
using CoreStopFn = void (*)();
HMODULE g_core = nullptr;
CoreStopFn g_coreStop = nullptr;
bool g_coreRunning = false;          // process-wide: one core start per Cubase session

// Shared Components is shared by every Steinberg host (Nuendo, Dorico, ...);
// the core only knows Cubase.
bool hostIsCubase()
{
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;
    const wchar_t* base = wcsrchr(path, L'\\');
    base = base ? base + 1 : path;
    return _wcsnicmp(base, L"Cubase", 6) == 0;
}

// SEH guards in their own frames (no C++ objects with destructors here): a
// crashing core must not take Cubase's startup or shutdown down with it.
bool sehStart(CoreStartFn fn, FUnknown* ctx)
{
    __try { fn(ctx); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool sehStop(CoreStopFn fn)
{
    __try { fn(); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

std::wstring knownFolder(REFKNOWNFOLDERID id)
{
    PWSTR p = nullptr;
    std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) { r = p; CoTaskMemFree(p); }
    return r;
}

void stubLog(const char* msg)
{
    OutputDebugStringA(msg);
    std::wstring d = knownFolder(FOLDERID_RoamingAppData) + L"\\Cubays";
    CreateDirectoryW(d.c_str(), nullptr);
    HANDLE f = CreateFileW((d + L"\\stub.log").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME t; GetLocalTime(&t);
    char line[600];
    int n = wsprintfA(line, "%04d-%02d-%02d %02d:%02d:%02d %s\r\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, msg);
    DWORD w; WriteFile(f, line, n, &w, nullptr);
    CloseHandle(f);
}

// %APPDATA%\Cubays\runtime\CubaysCore.dll -> %LOCALAPPDATA%\Cubays\runtime\CubaysCore.<pid>.dll
void startCore(FUnknown* context)
{
    std::wstring src = knownFolder(FOLDERID_RoamingAppData) + L"\\Cubays\\runtime\\CubaysCore.dll";
    if (GetFileAttributesW(src.c_str()) == INVALID_FILE_ATTRIBUTES) { stubLog("core not installed: %APPDATA%\\Cubays\\runtime\\CubaysCore.dll"); return; }
    std::wstring dir = knownFolder(FOLDERID_LocalAppData) + L"\\Cubays";
    CreateDirectoryW(dir.c_str(), nullptr);
    dir += L"\\runtime";
    CreateDirectoryW(dir.c_str(), nullptr);
    // remove copies left by earlier sessions (those not in use)
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\CubaysCore.*.dll").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do { DeleteFileW((dir + L"\\" + fd.cFileName).c_str()); } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::wstring shadow = dir + L"\\CubaysCore." + std::to_wstring(GetCurrentProcessId()) + L".dll";
    if (!CopyFileW(src.c_str(), shadow.c_str(), FALSE)) { stubLog("cannot shadow-copy the core"); return; }
    g_core = LoadLibraryExW(shadow.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g_core) { stubLog("LoadLibrary(core) failed"); return; }
    auto start = (CoreStartFn)GetProcAddress(g_core, "CubaysCoreStart");
    g_coreStop = (CoreStopFn)GetProcAddress(g_core, "CubaysCoreStop");
    if (!start || !g_coreStop) { stubLog("core is missing its entry points"); g_coreStop = nullptr; return; }
    g_coreRunning = true;
    if (!sehStart(start, context)) {
        stubLog("core crashed during start - disabled for this session");
        g_coreRunning = false;
        g_coreStop = nullptr;
    }
}

void stopCore()
{
    if (!g_coreRunning) return;
    g_coreRunning = false;
    if (g_coreStop && !sehStop(g_coreStop)) stubLog("core crashed during stop");
    // core stays mapped: Cubase may still hold views whose code lives in it
}

// ------------------------------------------------------------------------
class LoaderService final : public IPluginBase, public cucu::RefCounted {
public:
    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override
    {
        if (cucu::iidEq(iid, FUnknown_iid) || cucu::iidEq(iid, IPluginBase_iid)) {
            addRef(); *obj = static_cast<IPluginBase*>(this); return kResultOk;
        }
        *obj = nullptr; return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return addRefImpl(); }
    uint32 PLUGIN_API release() override { return releaseImpl(); }

    tresult PLUGIN_API initialize(FUnknown* context) override
    {
        if (g_coreRunning || g_core) return kResultOk;   // a second instance / re-init
        if (!hostIsCubase()) { stubLog("host is not Cubase - core not started"); return kResultOk; }
        startCore(context);
        owner_ = g_coreRunning;
        return kResultOk;   // never fail Cubase's startup because of a mod
    }
    tresult PLUGIN_API terminate() override
    {
        if (owner_) stopCore();
        owner_ = false;
        return kResultOk;
    }
private:
    bool owner_ = false;     // this instance started the core
};

// ------------------------------------------------------------------------
class Factory final : public IPluginFactory3 {
public:
    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override
    {
        if (cucu::iidEq(iid, FUnknown_iid) || cucu::iidEq(iid, IPluginFactory_iid) ||
            cucu::iidEq(iid, IPluginFactory2_iid) || cucu::iidEq(iid, IPluginFactory3_iid)) {
            *obj = static_cast<IPluginFactory3*>(this); return kResultOk;
        }
        *obj = nullptr; return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1; }    // static lifetime
    uint32 PLUGIN_API release() override { return 1; }

    tresult PLUGIN_API getFactoryInfo(PFactoryInfo* info) override
    {
        memset(info, 0, sizeof *info);
        strncpy_s(info->vendor, kVendor, _TRUNCATE);
        strncpy_s(info->url, cucu::product::kUrl, _TRUNCATE);
        strncpy_s(info->email, "", _TRUNCATE);
        // kUnicode is mandatory for non-legacy categories; non-discardable keeps us
        // loaded after the enumeration pass so hooks never point into freed code.
        info->flags = PFactoryInfo::kUnicode | PFactoryInfo::kComponentNonDiscardable;
        return kResultOk;
    }
    int32 PLUGIN_API countClasses() override { return 1; }

    tresult PLUGIN_API getClassInfo(int32 index, PClassInfo* info) override
    {
        if (index != 0) return kInvalidArgument;
        memset(info, 0, sizeof *info);
        memcpy(info->cid, kServiceCID.t, sizeof(TUID));
        info->cardinality = 1;
        strncpy_s(info->category, "Service", _TRUNCATE);
        strncpy_s(info->name, kServiceName, _TRUNCATE);
        return kResultOk;
    }
    tresult PLUGIN_API createInstance(FIDString cid, FIDString iid, void** obj) override
    {
        *obj = nullptr;
        if (!cucu::iidEq(cid, kServiceCID.t)) return kInvalidArgument;
        auto* s = new LoaderService();
        tresult r = s->queryInterface(iid, obj);
        s->release();
        return r;
    }
    tresult PLUGIN_API getClassInfo2(int32 index, PClassInfo2* info) override
    {
        if (index != 0) return kInvalidArgument;
        memset(info, 0, sizeof *info);
        memcpy(info->cid, kServiceCID.t, sizeof(TUID));
        info->cardinality = 1;
        strncpy_s(info->category, "Service", _TRUNCATE);
        strncpy_s(info->name, kServiceName, _TRUNCATE);
        strncpy_s(info->vendor, kVendor, _TRUNCATE);
        strncpy_s(info->version, kVersion, _TRUNCATE);
        strncpy_s(info->sdkVersion, "VST 3.8", _TRUNCATE);
        return kResultOk;
    }
    tresult PLUGIN_API getClassInfoUnicode(int32 index, PClassInfoW* info) override
    {
        if (index != 0) return kInvalidArgument;
        memset(info, 0, sizeof *info);
        memcpy(info->cid, kServiceCID.t, sizeof(TUID));
        info->cardinality = 1;
        strncpy_s(info->category, "Service", _TRUNCATE);
        wcsncpy_s((wchar_t*)info->name, 64, cucu::product::kServiceNameW, _TRUNCATE);
        wcsncpy_s((wchar_t*)info->vendor, 64, cucu::product::kVendorW, _TRUNCATE);
        wcsncpy_s((wchar_t*)info->version, 64, L"0.1.0", _TRUNCATE);
        wcsncpy_s((wchar_t*)info->sdkVersion, 64, L"VST 3.8", _TRUNCATE);
        return kResultOk;
    }
    tresult PLUGIN_API setHostContext(FUnknown*) override { return kResultOk; }
};

Factory g_factory;

} // namespace

extern "C" {

__declspec(dllexport) bool InitDll()
{
    InterlockedIncrement(&g_initCount);
    return true;
}

__declspec(dllexport) bool ExitDll()
{
    InterlockedDecrement(&g_initCount);
    return true;
}

__declspec(dllexport) IPluginFactory* PLUGIN_API GetPluginFactory()
{
    return &g_factory;
}

} // extern "C"

BOOL APIENTRY DllMain(HMODULE mod, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(mod);
    return TRUE;
}
