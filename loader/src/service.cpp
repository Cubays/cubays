// Core services (service.h): the registry behind CuHost::service and its lifecycle calls.
#include <windows.h>
#include <cubays/cubays.h>
#include "log.h"
#include "runtime.h"
#include "service.h"
#include "service_list.h"
#include "service_logic.h"
#include "symbols.h"
#include <cstring>

namespace cucu {

bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp

namespace service {

#define CU_DECLARE_SERVICE(desc, name, version, header) extern const Desc desc;
CU_CORE_SERVICES(CU_DECLARE_SERVICE)
#undef CU_DECLARE_SERVICE

namespace {

// Every built-in service (service_list.h), in registration order.
struct Builtin { const Desc* d; const char* name; uint32_t version; };
#define CU_LIST_SERVICE(desc, name, version, header) { &desc, name, version },
const Builtin kBuiltins[] = { CU_CORE_SERVICES(CU_LIST_SERVICE) };
#undef CU_LIST_SERVICE

Registry& registry()
{
    static Registry r = [] {
        Registry reg;
        for (const Builtin& b : kBuiltins) {
            std::string why;
            if (!b.d->name || strcmp(b.d->name, b.name) ||b.d->abiVersion != b.version) why = "its Desc does not match service_list.h";
            else reg.add(b.d, &why);
            if (!why.empty()) CU_LOGE("service %s v%u not registered: %s", b.name, b.version, why.c_str());
        }
        return reg;
    }();
    return r;
}

bool envUiThread() { return onUiThread(); }
bool envCaller(const void* self, std::string& id) { return liveHostId(static_cast<const CuHost*>(self), id); }
bool envTrusted() { return sym::trusted(); }

// A fault in a service's start is the core's: no mod argument reaches init (self, name and version were checked
// before), so callCoreOnly never puts it on the mod whose host call started it. What the guard passes on (a fault in
// Cubase code, a lock held) unwinds through the registry, which marks the service Failed on the way out.
bool envRunInit(const Desc& d, const void*& table, std::string& why)
{
    const void* t = nullptr;
    std::string w;
    bool ok = callCoreOnly("service start", [&] { t = d.init(w); });
    if (ok) { table = t; why = w; }
    return ok;
}

void envLog(int level, const std::string& line)
{
    Level l = level <= 0 ? Level::Debug : level == 1 ? Level::Info : level == 2 ? Level::Warn : Level::Error;
    logWrite(l, "loader", "%s", line.c_str());
}

const Env& env()
{
    static const Env e = [] {
        Env x;
        x.onUiThread = envUiThread;
        x.callerId = envCaller;
        x.trusted = envTrusted;
        x.runInit = envRunInit;
        x.log = envLog;
        return x;
    }();
    return e;
}

} // namespace

const void* query(const CuHost* self, const char* name, uint32_t abiVersion)
{
    if (!onUiThread()) return nullptr;      // before anything else: the registry is the UI thread's alone
    return registry().query(env(), self, name, abiVersion);
}

void modBeginUnload(const std::string& modId)
{
    Registry& r = registry();
    for (const Desc* d : r.readyInInitOrder()) {
        if (!d->onModBeginUnload) continue;
        callCore("service mod begin unload", [&] { d->onModBeginUnload(modId); });
    }
}

void modDisconnect(const std::string& modId, bool faulted)
{
    Registry& r = registry();
    for (const Desc* d : r.readyInInitOrder()) {
        if (!d->onModDisconnect) continue;
        callCore("service mod disconnect", [&] { d->onModDisconnect(modId, faulted); });
    }
    r.forgetMod(modId);
}

void beginShutdown()
{
    registry().beginShutdown();
}

void beforeStopMods()
{
    for (const Desc* d : registry().readyInReverseOrder()) {
        if (!d->onBeforeStopMods) continue;
        callCore("service before stop mods", [&] { d->onBeforeStopMods(); });
    }
}

void shutdown()
{
    for (const Desc* d : registry().readyInReverseOrder()) {
        if (!d->onShutdown) continue;
        callCore("service shutdown", [&] { d->onShutdown(); });
    }
}

} // namespace service
} // namespace cucu
