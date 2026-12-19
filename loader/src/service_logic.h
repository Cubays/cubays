#pragma once
// Pure part of the core service registry (service.cpp, CuHost::service): the (name, abiVersion) lookup, the caller
// checks, the init-once states and the order the lifecycle callbacks run in. No Cubase, no Windows calls: the core
// selftest (loader/selftest/service_selftest.cpp) runs it offline with a fake Env.
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace cucu::service {

inline constexpr size_t kMaxNameLen = 64;

// One service a core file offers (service.cpp lists them). Static lifetime, like the table init returns.
struct Desc {
    const char* name = nullptr;            // "cubays.<category>" ([a-z0-9._-], at most kMaxNameLen)
    uint32_t abiVersion = 0;               // matched exactly; a breaking change registers abiVersion + 1 beside this one
    bool requiresTrustedMap = true;        // unavailable while the symbol map is not trusted
    // First query of the session only: the table (its header filled: abiVersion, structSize >= 16), or nullptr with
    // `whyOut` set. Probing only (safeCopy, checked vtables): a failure is kept for the session, never retried.
    const void* (*init)(std::string& whyOut) = nullptr;
    // A mod is disconnected (fault) or unloaded (hot reload, switched off): drop everything it registered, before its
    // DLL is freed. Core detours stay; with no listener left they only pass through.
    void (*onModDisconnect)(const std::string& modId, bool faulted) = nullptr;
    void (*onBeforeStopMods)() = nullptr;  // runtimeStop, before CubaysModExit runs (reverse init order)
    void (*onShutdown)() = nullptr;        // runtimeStop, after CubaysModExit, before the hooks go down (reverse init order)
    // Called before CubaysModExit (unloadMod) and at the start of disconnect: marks the mod unloading so it cannot
    // re-subscribe during exit and drops its live subscriptions; forgetMod runs later in onModDisconnect.
    void (*onModBeginUnload)(const std::string& modId) = nullptr;
};

enum class State { Uninit, Initializing, Ready, Failed };

// Why query returned nullptr.
enum class Refusal { None, OffUiThread, ShuttingDown, BadCaller, BadName, Unknown, WrongVersion, Untrusted, Reentrant,
                     InitFailed };
const char* refusalText(Refusal r);

// What the registry asks the core (service.cpp); the selftest fakes each.
struct Env {
    bool (*onUiThread)() = nullptr;
    bool (*callerId)(const void* self, std::string& idOut) = nullptr;   // a live CuHost table -> its mod's id
    bool (*trusted)() = nullptr;                                         // sym::trusted
    // Runs d.init under a guard (the core's: callCoreOnly): false when it faulted (then `table` is left as it was). A
    // fault the guard passes on unwinds out of it: query's own unwind guard marks the service Failed on the way out.
    bool (*runInit)(const Desc& d, const void*& table, std::string& why) = nullptr;
    void (*log)(int level, const std::string& line) = nullptr;           // 0 debug, 1 info, 2 warn, 3 error
};

bool validName(const char* name);

// Runs fn(ctx); when it is left by an unwind instead of returning (an SEH exception passed on through it and handled
// further out), onUnwind(unwindCtx) runs on the way out. True when fn returned. A plain frame (__try / __finally).
bool runUnwindSafe(void (*fn)(void*), void* ctx, void (*onUnwind)(void*), void* unwindCtx);

// UI thread only, except where a function says otherwise.
class Registry {
public:
    // A new (name, abiVersion): false (and `why`) for a bad name, a missing init or a duplicate.
    bool add(const Desc* d, std::string* why = nullptr);
    // CuHost::service. Checks in this order: UI thread, shutdown, caller, name, (name, abiVersion), trusted map, then
    // the memoized init. Logs a refusal once per (mod, name, version); the first success per mod at Info.
    const void* query(const Env& env, const void* self, const char* name, uint32_t abiVersion, Refusal* why = nullptr);
    void beginShutdown() { stopping_ = true; }
    bool shuttingDown() const { return stopping_; }
    // Lifecycle: the Ready services in init order (modDisconnect) or reverse init order (beforeStopMods, shutdown).
    std::vector<const Desc*> readyInInitOrder() const;
    std::vector<const Desc*> readyInReverseOrder() const;
    // A mod went: it no longer counts as a user of any service (the services' own callbacks run from service.cpp).
    void forgetMod(const std::string& modId);
    // query's unwind guard: the start of `d` never returned (a fault passed on through it): Initializing -> Failed.
    void initUnwound(const Desc* d, const Env& env);
    State state(const char* name, uint32_t abiVersion) const;
    size_t initCalls(const char* name, uint32_t abiVersion) const;   // the selftest: init ran at most once
    const std::set<std::string>* users(const char* name, uint32_t abiVersion) const;

private:
    struct Entry {
        const Desc* d = nullptr;
        State state = State::Uninit;
        const void* table = nullptr;
        std::string why;                   // the init failure, kept for the log
        size_t initCalls = 0;
        std::set<std::string> users;       // mods that got the table this session (until they go)
    };
    Entry* find(const char* name, uint32_t abiVersion);
    const Entry* find(const char* name, uint32_t abiVersion) const;
    void logOnce(const Env& env, int level, const std::string& key, const std::string& line);

    std::vector<Entry> entries_;           // registration order
    std::vector<size_t> initOrder_;        // indexes into entries_, in the order they became Ready
    std::set<std::string> logged_;
    bool stopping_ = false;
};

} // namespace cucu::service
