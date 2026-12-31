// Core service "cubays.exp.plugins", the functions appended in 1.3.0 (sdk/include/cubays/service_plugins.h): the
// instrument of a track, the name of a plug-in, and its parameters by CuDeviceId. The edits take the way the insert
// edits do (model.cpp paramBeginEdit): cb::effectParamEdit around the plug-in's controller, then Cubase's component
// handler. The strip modules, the EQ and
// the Pre section of a channel have the same handler; their edits begin with Cubase's channel linking suspended.
#include <windows.h>
#include <atomic>
#include <cmath>
#include <string>
#include <vector>
#include <pluginterfaces/vst/ivsteditcontroller.h>
#include "cubase.h"
#include "log.h"
#include "model.h"
#include "modulated_setting.h"
#include "qc.h"
#include "runtime.h"
#include "service_abi_logic.h"
#include "service_channel_parts.h"
#include "service_checks.h"
#include "service_mixer_internal.h"
#include "service_plugins_internal.h"
#include "service_plugins_params_logic.h"
#include "symbols.h"
#include "topbar.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

namespace cucu::service::plugins_internal::params {

namespace {

using namespace Steinberg;
using namespace Steinberg::Vst;
using namespace cucu::service::plugins::logic;

constexpr int32_t kParamListFlags = kReloadComponent | kParamTitlesChanged | kParamIDMappingChanged;   // as CU_PARAM_GENERATION
constexpr size_t  kMaxTracked = 256;
constexpr int32   kMaxParams = 20000;

Generations           g_gens;
Gestures              g_gestures;
ParamIds              g_ids;
std::atomic<uint32_t> g_offThreadRestarts{ 0 };

// One call into the plug-in or Cubase (runGuarded); false when it faulted.
template <class F> bool guarded(const char* what, CuDeviceId id, F f)
{
    if (runGuarded([](void* c) { (*static_cast<F*>(c))(); }, &f)) return true;
    CU_LOGW("plugins: %s faulted (device %llu)", what, (unsigned long long)id);
    return false;
}

std::string utf8Of(const TChar* s)
{
    size_t len = 0;
    while (len < 128 && s[len]) ++len;
    int n = len ? WideCharToMultiByte(CP_UTF8, 0, (const wchar_t*)s, (int)len, nullptr, 0, nullptr, nullptr) : 0;
    std::string out(n > 0 ? n : 0, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, (const wchar_t*)s, (int)len, out.data(), n, nullptr, nullptr);
    return out;
}

// A live plug-in behind an id: CU_PPARAM_OK, or why not.
struct Plug {
    void*            dev = nullptr;
    IEditController* ec = nullptr;
};
int liveDevice(CuDeviceId id, void*& dev)
{
    dev = nullptr;
    if (!onUiThread()) return CU_PPARAM_BAD_ARG;
    void* d = resolveDeviceById(id);
    if (!d || !cb::isTypeOfCached(d, "VstCtrlEffect")) return CU_PPARAM_GONE;
    dev = d;
    return CU_PPARAM_OK;
}
int livePlug(CuDeviceId id, Plug& p)
{
    if (int r = liveDevice(id, p.dev)) return r;
    void* comp = nullptr;
    void* ec = nullptr;
    if (!pluginInterfaces(p.dev, &comp, &ec)) return CU_PPARAM_NO_CONTROLLER;
    p.ec = static_cast<IEditController*>(ec);
    return CU_PPARAM_OK;
}

int generationOf(CuDeviceId id, const Plug& p)
{
    if (g_gens.size() >= kMaxTracked) g_gens.prune([](uint64_t x) { return resolveDeviceById(x) != nullptr; });
    return g_gens.current(id, p.ec, g_offThreadRestarts.load(std::memory_order_acquire));
}

int countOf(CuDeviceId id, const Plug& p, int32& n)
{
    n = 0;
    if (!guarded("getParameterCount", id, [&] { n = p.ec->getParameterCount(); })) return CU_PPARAM_FAULT;
    n = n < 0 ? 0 : n > kMaxParams ? kMaxParams : n;
    return CU_PPARAM_OK;
}

// livePlug, and the plug-in has a parameter `paramId`.
int liveParam(CuDeviceId id, uint32_t paramId, Plug& p)
{
    if (int r = livePlug(id, p)) return r;
    int32 n = 0;
    if (int r = countOf(id, p, n)) return r;
    const int gen = generationOf(id, p);
    if (!g_ids.holds(id, gen, n)) {
        std::vector<uint32_t> ids((size_t)n);
        uint32_t* out = ids.data();
        int32 got = 0;
        if (!guarded("getParameterInfo", id, [&] {
                for (int32 i = 0; i < n; ++i) {
                    ParameterInfo pi{};
                    if (p.ec->getParameterInfo(i, pi) == kResultOk) out[got++] = pi.id;
                }
            }))
            return CU_PPARAM_FAULT;
        ids.resize((size_t)got);
        g_ids.set(id, gen, n, std::move(ids));
    }
    return g_ids.has(paramId) ? CU_PPARAM_OK : CU_PPARAM_NO_PARAM;
}

IComponentHandler* handlerOf(const Plug& p) { return static_cast<IComponentHandler*>(cb::effectComponentHandler(p.dev)); }

// The parameters of the channel strip, the EQ, the Pre section and the modulators can follow other channels.
bool canFollow(int kind)
{
    return kind == CU_PDEV_CHANNEL_EQ || kind == CU_PDEV_CHANNEL_PRE || kind == CU_PDEV_CHANNEL_STRIP || kind == CU_PDEV_MODULATOR;
}

// Runs `f`, one call of an edit, on this channel alone: Cubase looks for linked channels at every one of them, not only at
// the first (0x29D9CC0).
template <class F> void alone(bool linked, F f)
{
    if (linked) mixer_internal::withoutLinks([](void* p) { (*static_cast<F*>(p))(); }, &f);
    else f();
}

bool endLive(CuDeviceId id, void* dev, uint32_t paramId)
{
    return guarded("endEdit", id, [&] {
        alone(canFollow(classifyDevice(dev)), [&] { cb::effectParamEdit(dev, paramId, false); });
        modulated_setting::ended(dev, paramId);
    });
}

// Ends the gestures a mod left open (nullptr: every mod's), each only on the instance it began on.
void endTaken(const std::string* owner)
{
    for (const auto& [k, controller] : g_gestures.take(owner)) {
        Plug p;
        if (livePlug(k.id, p) != CU_PPARAM_OK || p.ec != controller) continue;
        const uint32_t paramId = k.paramId;
        if (endLive(k.id, p.dev, paramId))
            CU_LOGI("plugins: ended an edit gesture %s left open (device %llu param %u)", k.owner.c_str(),
                    (unsigned long long)k.id, paramId);
    }
}

// The plug-in of an open gesture of the calling mod; a gesture whose instance is gone is closed here.
int gesturePlug(const CuHost* self, Gestures::Key& key, Plug& p)
{
    if (!onUiThread() || !liveHostId(self, key.owner)) return CU_PPARAM_BAD_ARG;
    if (int r = livePlug(key.id, p)) {
        g_gestures.end(key);
        return r;
    }
    switch (g_gestures.state(key, p.ec)) {
    case Gestures::State::Open: return CU_PPARAM_OK;
    case Gestures::State::OtherInstance: g_gestures.end(key); return CU_PPARAM_GONE;
    default: return CU_PPARAM_REFUSED;
    }
}

} // namespace

CuDeviceId instrumentOfTrack(CuTrack t)
{
    void* dev = onUiThread() ? instrumentOfChannel(model::channelOfTrack(t)) : nullptr;
    uint64_t id = 0;
    return dev && cb::deviceInstanceId(dev, &id) ? id : 0;
}

CuTrack trackOfDevice(CuDeviceId id)
{
    void* dev = nullptr;
    return liveDevice(id, dev) == CU_PPARAM_OK ? model::trackOfChannel(channelOfDevice(dev)) : nullptr;
}

int deviceName(CuDeviceId id, char* buf, int cap)
{
    if (buf && cap > 0) buf[0] = '\0';
    void* dev = nullptr;
    if (int r = liveDevice(id, dev)) return r;
    // The slot gives the name of a plug-in whose factory cannot be read, as for an insert.
    const int kind = classifyDevice(dev);
    const bool inSlot = kind != CU_PDEV_NONE && kind != CU_PDEV_CHANNEL_PRE;
    void* slot = inSlot ? cb::vcall<void*>(dev, sym::off("FNode.vslot.getParent")) : nullptr;
    return abi::textOut(cb::effectName(dev, slot), buf, cap);
}

int paramCount(CuDeviceId id)
{
    Plug p;
    int32 n = 0;
    if (int r = livePlug(id, p)) return r;
    if (int r = countOf(id, p, n)) return r;
    return n;
}

int paramInfo(CuDeviceId id, int index, CuPluginParamDesc* out)
{
    if (!abi::sizeOk(out, kParamDescV1)) return CU_PPARAM_BAD_ARG;
    Plug p;
    int32 n = 0;
    if (int r = livePlug(id, p)) return r;
    if (int r = countOf(id, p, n)) return r;
    if (index < 0 || index >= n) return CU_PPARAM_NO_PARAM;
    ParameterInfo pi{};
    tresult got = kResultFalse;
    if (!guarded("getParameterInfo", id, [&] { got = p.ec->getParameterInfo(index, pi); })) return CU_PPARAM_FAULT;
    if (got != kResultOk) return CU_PPARAM_NO_PARAM;
    CuPluginParamDesc d{};
    d.id = pi.id;
    d.stepCount = pi.stepCount;
    d.flags = pi.flags;
    d.unitId = pi.unitId;
    d.defaultNormalized = pi.defaultNormalizedValue;
    abi::copyUtf8Z(d.titleUtf8, sizeof d.titleUtf8, utf8Of(pi.title));
    abi::copyUtf8Z(d.shortTitleUtf8, sizeof d.shortTitleUtf8, utf8Of(pi.shortTitle));
    abi::copyUtf8Z(d.unitsUtf8, sizeof d.unitsUtf8, utf8Of(pi.units));
    abi::copyOut(out, d);
    return CU_PPARAM_OK;
}

int paramGeneration(CuDeviceId id)
{
    Plug p;
    if (int r = livePlug(id, p)) return r;
    return generationOf(id, p);
}

int paramGet(CuDeviceId id, uint32_t paramId, double* out)
{
    if (!out) return CU_PPARAM_BAD_ARG;
    Plug p;
    if (int r = liveParam(id, paramId, p)) return r;
    double v = 0;
    if (!guarded("getParamNormalized", id, [&] { v = p.ec->getParamNormalized(paramId); })) return CU_PPARAM_FAULT;
    *out = v;
    return CU_PPARAM_OK;
}

int paramToText(CuDeviceId id, uint32_t paramId, double normalized, char* buf, int cap)
{
    if (buf && cap > 0) buf[0] = '\0';
    if (std::isnan(normalized)) return CU_PPARAM_BAD_ARG;
    Plug p;
    if (int r = liveParam(id, paramId, p)) return r;
    String128 s{};
    tresult got = kResultFalse;
    if (!guarded("getParamStringByValue", id, [&] { got = p.ec->getParamStringByValue(paramId, normalized, s); }))
        return CU_PPARAM_FAULT;
    return abi::textOut(got == kResultOk ? utf8Of(s) : std::string(), buf, cap);
}

int paramFromText(CuDeviceId id, uint32_t paramId, const char* textUtf8, double* out)
{
    if (!textUtf8 || !out) return CU_PPARAM_BAD_ARG;
    wchar_t w[128]{};
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, textUtf8, -1, w, 128) <= 0) return CU_PPARAM_BAD_ARG;   // with its NUL
    Plug p;
    if (int r = liveParam(id, paramId, p)) return r;
    ParamValue v = -1;
    tresult got = kResultFalse;
    if (!guarded("getParamValueByString", id,
                 [&] { got = p.ec->getParamValueByString(paramId, reinterpret_cast<TChar*>(w), v); }))
        return CU_PPARAM_FAULT;
    if (got != kResultOk || !(v >= 0.0 && v <= 1.0)) return CU_PPARAM_UNKNOWN;
    *out = v;
    return CU_PPARAM_OK;
}

int paramModulated(CuDeviceId id, uint32_t paramId, double* rootOut)
{
    Plug p;
    if (int r = liveParam(id, paramId, p)) return r;
    cb::ModParam target{ (int64_t)id, 0, 0 };
    if (!tagOf(paramId, paramTagBase(), target.tag)) return CU_PPARAM_UNKNOWN;
    double root = 0;
    const int r = modulated_setting::read(p.dev, target, &root);
    if (r == 1) {
        if (rootOut) *rootOut = root;
        return 1;
    }
    // "No root value" also comes back when the plug-in could not be asked: a connection to the parameter that is on
    // contradicts it.
    std::vector<cb::ModConnRec> conns;
    if (r != 0 || !cb::modConnectionsOf(nullptr, target.device, conns)) return CU_PPARAM_UNKNOWN;
    for (const auto& c : conns)
        if (c.target.tag == target.tag && c.active) return CU_PPARAM_UNKNOWN;
    return 0;
}

int automationState(CuDeviceId id, CuPluginAutomation* out)
{
    if (!abi::sizeOk(out, kAutomationV1)) return CU_PPARAM_BAD_ARG;
    void* dev = nullptr;
    if (int r = liveDevice(id, dev)) return r;
    bool read = false, write = false, active = false;
    if (!topbar::readAutomation(dev, read, write, active)) return CU_PPARAM_UNKNOWN;
    CuPluginAutomation a{};
    a.readEnabled = read ? 1 : 0;
    a.writeEnabled = write ? 1 : 0;
    a.writeActive = active ? 1 : 0;
    abi::copyOut(out, a);
    return CU_PPARAM_OK;
}

int paramBeginEdit(const CuHost* self, CuDeviceId id, uint32_t paramId)
{
    Gestures::Key key{ id, paramId, {} };
    if (!onUiThread() || !liveHostId(self, key.owner)) return CU_PPARAM_BAD_ARG;
    void* dev = nullptr;
    if (int r = liveDevice(id, dev)) return r;
    const int kind = classifyDevice(dev);
    if (kind == CU_PDEV_NONE || kind == CU_PDEV_INSERT || isDevInSynthSetFx(dev)) return CU_PPARAM_REFUSED;
    const bool linked = canFollow(kind);
    std::string why;
    if (linked && !mixer_internal::resolve(why)) return CU_PPARAM_UNKNOWN;
    Plug p;
    if (int r = liveParam(id, paramId, p)) return r;
    if (g_gestures.state(key, p.ec) == Gestures::State::Open) return CU_PPARAM_OK;
    if (!handlerOf(p)) return CU_PPARAM_NO_CONTROLLER;
    bool held = false;   // Cubase would forget the linked channels of a control the user holds
    if (!guarded("beginEdit", id, [&] {
            held = linked && mixer_internal::linkHeld();
            if (!held) alone(linked, [&] { qc::beginOwnEdit(p.dev, key.owner, paramId); });
        }))
        return CU_PPARAM_FAULT;
    if (held) return CU_PPARAM_REFUSED;
    g_gestures.begin(key, p.ec);
    return CU_PPARAM_OK;
}

int paramPerformEdit(const CuHost* self, CuDeviceId id, uint32_t paramId, double normalized)
{
    if (std::isnan(normalized)) return CU_PPARAM_BAD_ARG;
    Gestures::Key key{ id, paramId, {} };
    Plug p;
    if (int r = gesturePlug(self, key, p)) return r;
    if (isDevInSynthSetFx(p.dev)) return CU_PPARAM_REFUSED;
    IComponentHandler* h = handlerOf(p);
    if (!h) return CU_PPARAM_NO_CONTROLLER;
    const double v = normalized < 0.0 ? 0.0 : normalized > 1.0 ? 1.0 : normalized;
    bool held = false;
    const bool ok = guarded("performEdit", id, [&] {
        const int kind = classifyDevice(p.dev);
        const bool linked = canFollow(kind);
        held = linked && mixer_internal::linkHeld();
        if (held) return;
        const bool wasOff = kind == CU_PDEV_CHANNEL_EQ && eq_wake::off(p.dev);
        p.ec->setParamNormalized(paramId, v);                          // the controller and the plug-in's window
        alone(linked, [&] { h->performEdit(paramId, v); });            // the processor, automation write
        modulated_setting::performed(p.dev, paramId, v);
        if (wasOff) eq_wake::edited(id, p.dev);
    });
    return !ok ? CU_PPARAM_FAULT : held ? CU_PPARAM_REFUSED : CU_PPARAM_OK;
}

int paramEndEdit(const CuHost* self, CuDeviceId id, uint32_t paramId)
{
    Gestures::Key key{ id, paramId, {} };
    Plug p;
    if (int r = gesturePlug(self, key, p)) return r;
    g_gestures.end(key);
    return endLive(id, p.dev, paramId) ? CU_PPARAM_OK : CU_PPARAM_FAULT;
}

int paramHostValue(CuDeviceId id, uint32_t paramId, double* out)
{
    if (!out) return CU_PPARAM_BAD_ARG;
    Plug p;
    if (int r = liveParam(id, paramId, p)) return r;
    int32_t tag = 0;
    if (!tagOf(paramId, paramTagBase(), tag)) return CU_PPARAM_UNKNOWN;
    float v = -1;
    bool got = false;
    if (!guarded("Cubase's value", id, [&] { got = hostValue(p.dev, tag, &v); })) return CU_PPARAM_FAULT;
    if (!got || !(v >= 0.0f && v <= 1.0f)) return CU_PPARAM_UNKNOWN;
    *out = v;
    return CU_PPARAM_OK;
}

int paramByName(CuDeviceId id, const char* name, uint32_t* paramId)
{
    if (!name || !paramId) return CU_PPARAM_BAD_ARG;
    Plug p;
    if (int r = livePlug(id, p)) return r;
    const int32_t tagOff = sym::off("BindingValue.tag");
    int32_t tag = 0;
    if (!guarded("value name", id, [&] { if (void* v = channel_parts::namedValue(p.dev, name); v && tagOff > 0) tag = cb::at<int32_t>(v, tagOff); }))
        return CU_PPARAM_FAULT;
    uint32_t found = 0;
    if (!paramOf(tag, paramTagBase(), found) || liveParam(id, found, p) != CU_PPARAM_OK) return CU_PPARAM_UNKNOWN;
    *paramId = found;
    return CU_PPARAM_OK;
}

int paramToPlain(CuDeviceId id, uint32_t paramId, double normalized, double* out)
{
    if (!out || !(normalized >= 0.0 && normalized <= 1.0)) return CU_PPARAM_BAD_ARG;
    Plug p;
    if (int r = liveParam(id, paramId, p)) return r;
    double v = 0;
    if (!guarded("normalizedParamToPlain", id, [&] { v = p.ec->normalizedParamToPlain(paramId, normalized); })) return CU_PPARAM_FAULT;
    if (!std::isfinite(v)) return CU_PPARAM_UNKNOWN;
    *out = v;
    return CU_PPARAM_OK;
}

int paramFromPlain(CuDeviceId id, uint32_t paramId, double plain, double* out)
{
    if (!out || !std::isfinite(plain)) return CU_PPARAM_BAD_ARG;
    Plug p;
    if (int r = liveParam(id, paramId, p)) return r;
    double v = -1;
    if (!guarded("plainParamToNormalized", id, [&] { v = p.ec->plainParamToNormalized(paramId, plain); })) return CU_PPARAM_FAULT;
    if (!(v >= 0.0 && v <= 1.0)) return CU_PPARAM_UNKNOWN;
    *out = v;
    return CU_PPARAM_OK;
}

void onRestart(void* effect, int32_t flags)
{
    if (!(flags & kParamListFlags)) return;
    if (!onUiThread()) {
        g_offThreadRestarts.fetch_add(1, std::memory_order_acq_rel);
        return;
    }
    uint64_t id = 0;
    if (effect && cb::deviceInstanceId(effect, &id)) g_gens.restarted(id);
}

void endEditsOf(const std::string& owner) { endTaken(&owner); }
void endAllEdits() { endTaken(nullptr); }

} // namespace cucu::service::plugins_internal::params
