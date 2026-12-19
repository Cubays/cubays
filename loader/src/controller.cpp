#include <map>
#include <set>
#include <vector>
#include "controller.h"
#include "cubase.h"
#include "log.h"
#include "runtime.h"

struct CuController_ {
    CuControllerClass cls{};
    std::string owner;
    void* native = nullptr;              // UValueContainer*, owned by Cubase refcount
    std::map<int, void*> values;         // tag -> Binding::Value*
    bool alive = true;
};

namespace cucu::ctrl {

namespace {
std::set<CuController_*> g_all;

CuController_* self(void* nativeCtrl) { return (CuController_*)cb::controllerHooks(nativeCtrl)->user; }

void onValue(void* n, int tag)
{
    auto* c = self(n);
    if (!c || !c->alive || !c->cls.onValue) return;
    callMod(c->owner, "controller onValue", [&] { c->cls.onValue(c->cls.user, c, tag); });
}

int checkCondition(void* n, const char* name)
{
    auto* c = self(n);
    if (!c || !c->alive || !c->cls.checkCondition) return -1;
    int r = -1;                                   // faulted (or stopped): "unknown"
    callMod(c->owner, "controller checkCondition", [&] { r = c->cls.checkCondition(c->cls.user, c, name); });
    return r;
}

void destroyed(void* n)
{
    auto* c = self(n);
    if (!c) return;
    bool wasAlive = c->alive;
    c->alive = false;
    g_all.erase(c);
    if (wasAlive && c->cls.destroyed) callMod(c->owner, "controller destroyed", [&] { c->cls.destroyed(c->cls.user, c); });
    delete c;
}
} // namespace

CuController create(const CuControllerClass& cls, const std::string& owner)
{
    auto* c = new CuController_();
    c->cls = cls;
    c->owner = owner;
    cb::ControllerHooks h{ &onValue, &checkCondition, &destroyed, c };
    c->native = cb::controllerCreate(h);
    if (!c->native) { CU_LOGE("controller: UValueContainer unavailable"); delete c; return nullptr; }
    g_all.insert(c);
    if (c->cls.created) callMod(c->owner, "controller created", [&] { c->cls.created(c->cls.user, c); });
    return c;
}

void killOwner(const std::string& owner)
{
    // Collect first: a destroyed callback may release controllers (and so erase
    // from g_all) while we would still be iterating it.
    std::vector<CuController_*> dying;
    for (auto* c : g_all)
        if (c->owner == owner && c->alive) dying.push_back(c);
    ModCall mc(&owner);
    for (auto* c : dying) {
        if (!g_all.count(c) || !c->alive) continue;   // already destroyed by an earlier callback
        c->alive = false;
        CuControllerClass cls = c->cls;
        c->cls = CuControllerClass{};                 // native object outlives the mod code
        if (cls.destroyed) callMod(owner, "controller destroyed", [&] { cls.destroyed(cls.user, c); });   // skipped when it faulted
    }
}

// The wrapper is deleted when Cubase destroys the native object (dtor hook).
void release(CuController c) { if (c && c->native) cb::controllerRelease(c->native); }
void* native(CuController c) { return c ? c->native : nullptr; }
void* user(CuController c) { return c ? c->cls.user : nullptr; }

int addValue(CuController c, int tag, const char* name)
{
    if (!c || !name) return -1;
    void* v = cb::controllerAddValue(c->native, tag, name);
    if (!v) return -2;
    c->values[tag] = v;
    return 0;
}

int addString(CuController c, int tag, const char* name)
{
    if (!c || !name) return -1;
    void* v = cb::controllerAddString(c->native, tag, name);
    if (!v) return -2;
    c->values[tag] = v;
    return 0;
}

int addInt(CuController c, int tag, const char* name, int min, int max)
{
    if (!c || !name || max < min) return -1;
    void* v = cb::controllerAddInt(c->native, tag, name, min, max);
    if (!v) return -2;
    c->values[tag] = v;
    return 0;
}

int addInt(CuController c, int tag, const char* name, int32_t minVal, int32_t maxVal, int32_t defVal)
{
    if (!c || !name) return -1;
    void* v = cb::controllerAddInt(c->native, tag, name, minVal, maxVal, defVal);
    if (!v) return -2;
    c->values[tag] = v;
    return 0;
}

int addScroll(CuController c, int tag, const char* name)
{
    if (!c || !name) return -1;
    void* v = cb::controllerAddScroll(c->native, tag, name);
    if (!v) return -2;
    c->values[tag] = v;
    return 0;
}

std::string getString(CuController c, int tag)
{
    if (!c) return {};
    auto it = c->values.find(tag);
    return it != c->values.end() ? cb::valueGetString(it->second) : std::string();
}

void setString(CuController c, int tag, const std::string& utf8)
{
    if (!c) return;
    auto it = c->values.find(tag);
    if (it != c->values.end() && !cb::valueSetString(it->second, utf8))
        CU_LOGE("controller: text value %d not set (StringValue::setString unavailable or faulted)", tag);
}

int getInt(CuController c, int tag)
{
    if (!c) return 0;
    auto it = c->values.find(tag);
    return it != c->values.end() ? cb::valueGetInt(it->second) : 0;
}

void setInt(CuController c, int tag, int v)
{
    if (!c) return;
    auto it = c->values.find(tag);
    if (it != c->values.end()) cb::valueSetInt(it->second, v);
}

// --- Step 2 skin service helper (custom-step2) ---
void* liveValue(CuController c, int tag)
{
    if (!c || !g_all.count(c) || !c->alive) return nullptr;
    auto it = c->values.find(tag);
    return it != c->values.end() ? it->second : nullptr;
}

} // namespace cucu::ctrl
