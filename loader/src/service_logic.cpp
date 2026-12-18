#include "service_logic.h"
#include <cstring>
#include <excpt.h>

namespace cucu::service {

const char* refusalText(Refusal r)
{
    switch (r) {
    case Refusal::None:         return "ok";
    case Refusal::OffUiThread:  return "not on the UI thread";
    case Refusal::ShuttingDown: return "Cubays is shutting down";
    case Refusal::BadCaller:    return "not a live CuHost table";
    case Refusal::BadName:      return "not a service name";
    case Refusal::Unknown:      return "no such service";
    case Refusal::WrongVersion: return "no such ABI version";
    case Refusal::Untrusted:    return "the symbol map is not trusted for this Cubase build";
    case Refusal::Reentrant:    return "asked while it starts";
    case Refusal::InitFailed:   return "not available on this Cubase build";
    }
    return "?";
}

bool validName(const char* name)
{
    if (!name || !*name) return false;
    size_t n = 0;
    for (const char* p = name; *p; ++p, ++n) {
        if (n >= kMaxNameLen) return false;
        char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) return false;
    }
    return true;
}

bool runUnwindSafe(void (*fn)(void*), void* ctx, void (*onUnwind)(void*), void* unwindCtx)
{
    bool returned = false;
    __try {
        fn(ctx);
        returned = true;
    } __finally {
        if (AbnormalTermination() && onUnwind) onUnwind(unwindCtx);
    }
    return returned;
}

namespace {

struct InitCall {
    const Env* env;
    const Desc* d;
    Registry* reg;
    const void* table;
    std::string why;
    bool ran;
};

void initThunk(void* p)
{
    auto* c = static_cast<InitCall*>(p);
    c->ran = c->env->runInit ? c->env->runInit(*c->d, c->table, c->why) : false;
}

void initUnwoundThunk(void* p)
{
    auto* c = static_cast<InitCall*>(p);
    c->reg->initUnwound(c->d, *c->env);
}

} // namespace

bool Registry::add(const Desc* d, std::string* why)
{
    auto fail = [&](const char* w) { if (why) *why = w; return false; };
    if (!d || !validName(d->name)) return fail("bad name");
    if (!d->init) return fail("no init");
    if (d->abiVersion == 0) return fail("abiVersion 0");
    if (find(d->name, d->abiVersion)) return fail("already registered");
    Entry e;
    e.d = d;
    entries_.push_back(std::move(e));
    return true;
}

Registry::Entry* Registry::find(const char* name, uint32_t abiVersion)
{
    for (auto& e : entries_)
        if (e.d->abiVersion == abiVersion && !strcmp(e.d->name, name)) return &e;
    return nullptr;
}

const Registry::Entry* Registry::find(const char* name, uint32_t abiVersion) const
{
    return const_cast<Registry*>(this)->find(name, abiVersion);
}

void Registry::logOnce(const Env& env, int level, const std::string& key, const std::string& line)
{
    if (!env.log || !logged_.insert(key).second) return;
    env.log(level, line);
}

const void* Registry::query(const Env& env, const void* self, const char* name, uint32_t abiVersion, Refusal* why)
{
    auto refuse = [&](Refusal r) -> const void* { if (why) *why = r; return nullptr; };
    if (why) *why = Refusal::None;
    // Off the UI thread nothing here is touched (the registry is the UI thread's alone).
    if (!env.onUiThread || !env.onUiThread()) return refuse(Refusal::OffUiThread);
    if (stopping_) return refuse(Refusal::ShuttingDown);
    std::string mod;
    if (!env.callerId || !env.callerId(self, mod)) return refuse(Refusal::BadCaller);
    if (!validName(name)) {
        logOnce(env, 2, mod + "|?|bad", "[" + mod + "] service: refused a name that is not [a-z0-9._-] (at most 64)");
        return refuse(Refusal::BadName);
    }
    const std::string ver = std::to_string(abiVersion);
    const std::string key = mod + "|" + name + "|" + ver;
    Entry* e = find(name, abiVersion);
    if (!e) {
        bool known = false;
        for (const auto& x : entries_) known |= !strcmp(x.d->name, name);
        Refusal r = known ? Refusal::WrongVersion : Refusal::Unknown;
        logOnce(env, 1, key, "[" + mod + "] service " + name + " v" + ver + ": " + refusalText(r));
        return refuse(r);
    }
    if (e->d->requiresTrustedMap && (!env.trusted || !env.trusted())) {
        logOnce(env, 2, key, "[" + mod + "] service " + name + " v" + ver + ": " + refusalText(Refusal::Untrusted));
        return refuse(Refusal::Untrusted);
    }
    switch (e->state) {
    case State::Initializing:
        return refuse(Refusal::Reentrant);
    case State::Failed:
        logOnce(env, 2, key, "[" + mod + "] service " + name + " v" + ver + ": " + refusalText(Refusal::InitFailed) +
                             " (" + e->why + ")");
        return refuse(Refusal::InitFailed);
    case State::Uninit: {
        e->state = State::Initializing;
        ++e->initCalls;
        // A fault the guard passes on leaves through here by an unwind: the service is Failed on the way out, never
        // left Initializing (which would answer every later query with a silent Reentrant).
        InitCall call{ &env, e->d, this, nullptr, std::string(), false };
        runUnwindSafe(initThunk, &call, initUnwoundThunk, &call);
        const void* table = call.table;
        std::string w = call.why;
        bool ran = call.ran;
        if (!ran) {
            table = nullptr;
            if (w.empty()) w = "its start faulted";
        } else if (table) {
            // Every table starts with the 16-byte header: abiVersion, structSize, flags, reserved.
            uint32_t hdr[2];
            memcpy(hdr, table, sizeof hdr);
            if (hdr[0] != abiVersion || hdr[1] < 16) { table = nullptr; w = "its table header is wrong"; }
        } else if (w.empty()) {
            w = "its start returned no table";
        }
        // Entries may have moved if init registered more (it must not): look ours up again.
        e = find(name, abiVersion);
        if (!table) {
            e->state = State::Failed;
            e->why = w;
            if (env.log) env.log(3, std::string("service ") + name + " v" + ver + " unavailable: " + w);
            logOnce(env, 2, key, "[" + mod + "] service " + name + " v" + ver + ": " + refusalText(Refusal::InitFailed));
            return refuse(Refusal::InitFailed);
        }
        e->table = table;
        e->state = State::Ready;
        initOrder_.push_back((size_t)(e - entries_.data()));
        if (env.log) env.log(1, std::string("service ") + name + " v" + ver + " ready");
        break;
    }
    case State::Ready:
        break;
    }
    if (e->users.insert(mod).second && env.log) env.log(1, "[" + mod + "] service " + name + " v" + ver + " acquired");
    return e->table;
}

std::vector<const Desc*> Registry::readyInInitOrder() const
{
    std::vector<const Desc*> out;
    for (size_t i : initOrder_)
        if (entries_[i].state == State::Ready) out.push_back(entries_[i].d);
    return out;
}

std::vector<const Desc*> Registry::readyInReverseOrder() const
{
    std::vector<const Desc*> out = readyInInitOrder();
    return std::vector<const Desc*>(out.rbegin(), out.rend());
}

void Registry::initUnwound(const Desc* d, const Env& env)
{
    Entry* e = d ? find(d->name, d->abiVersion) : nullptr;
    if (!e || e->state != State::Initializing) return;
    e->state = State::Failed;
    e->why = "its start faulted and the fault was passed on";
    if (env.log) env.log(3, std::string("service ") + d->name + " v" + std::to_string(d->abiVersion) + " unavailable: " + e->why);
}

void Registry::forgetMod(const std::string& modId)
{
    for (auto& e : entries_) e.users.erase(modId);
    // A reloaded build asking again logs its refusals again.
    std::string prefix = modId + "|";
    for (auto it = logged_.begin(); it != logged_.end();) {
        if (it->compare(0, prefix.size(), prefix) == 0) it = logged_.erase(it);
        else ++it;
    }
}

State Registry::state(const char* name, uint32_t abiVersion) const
{
    const Entry* e = name ? find(name, abiVersion) : nullptr;
    return e ? e->state : State::Uninit;
}

size_t Registry::initCalls(const char* name, uint32_t abiVersion) const
{
    const Entry* e = name ? find(name, abiVersion) : nullptr;
    return e ? e->initCalls : 0;
}

const std::set<std::string>* Registry::users(const char* name, uint32_t abiVersion) const
{
    const Entry* e = name ? find(name, abiVersion) : nullptr;
    return e ? &e->users : nullptr;
}

} // namespace cucu::service
