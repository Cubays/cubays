// Core service "cubays.exp.quick_controls" v1 (sdk/include/cubays/service_quick_controls.h). The nodes, the slots and the listeners
// are those of qc.cpp; what a target means is that of service_targets.cpp.
#include <algorithm>
#include <cstring>
#include <iterator>
#include <string>
#include <cubays/service_quick_controls.h>
#include "cubase.h"
#include "log.h"
#include "qc.h"
#include "service.h"
#include "service_abi_logic.h"
#include "service_chain_api.h"
#include "service_checks.h"
#include "service_logic.h"
#include "service_plugins_internal.h"
#include "service_targets.h"
#include "symbols.h"

namespace cucu::service {

namespace {

namespace ca = chain_api;
namespace pi = plugins_internal;
using targets::Place;

int32_t g_valueByTag = 0, g_tag = 0, g_ivalue = 0;

// Whose Quick Controls: a channel's, or a plug-in's with `effect`.
struct Owner {
    CuDeviceId  id = 0;
    ca::Channel channel;
    void*       effect = nullptr;
};

int ownerOf(CuDeviceId id, Owner& o)
{
    if (!onUiThread() || !id) return CU_CHAIN_BAD_ARG;
    if (!cb::activeRoot()) return CU_CHAIN_OTHER_PROJECT;
    o.id = id;
    if (!ca::guarded("quick controls", id, [&] {
            void* dev = pi::resolveDeviceById(id);
            if (dev && pi::classifyDevice(dev) != CU_PDEV_NONE) o.effect = dev;
        }))
        return CU_CHAIN_UNKNOWN;
    return o.effect ? CU_CHAIN_OK : ca::channelById(id, o.channel);
}

// The Binding::Value* it points to.
void* destinationOf(const Owner& o, int number)
{
    void* dest = o.effect ? qc::destination(o.effect, number) : qc::trackDestination(o.channel.dev, number);
    return dest ? static_cast<char*>(dest) - g_ivalue : nullptr;
}

CuModulationTarget targetOf(const Owner& o, const Place& at)
{
    if (!at.device) return { 0, CU_MODULATION_OTHER, 0 };
    if (!o.effect) return targets::targetOf(o.channel, o.id, at.at);
    if (at.device != o.effect) return { static_cast<CuDeviceId>(at.at.device), CU_MODULATION_OTHER, static_cast<uint32_t>(at.at.tag) };
    return { o.id, CU_MODULATION_PARAMETER, static_cast<uint32_t>(at.at.tag - cb::vstParamTagBase()) };
}

template <class Slot> void take(const Slot& s, CuQuickControl& out)
{
    std::memcpy(out.nameUtf8, s.name, sizeof out.nameUtf8);
    std::memcpy(out.valueUtf8, s.value, sizeof out.valueUtf8);
}

int list(CuDeviceId device, CuQuickControl* out, int cap)
{
    Owner o;
    if (int r = ownerOf(device, o)) return r;
    CuQcSlot own[CU_QC_SLOTS]{};
    CuTrackQcSlot tracks[CU_QC_SLOTS]{};
    own[0].structSize = sizeof *own;
    tracks[0].structSize = sizeof *tracks;
    int n = -1;
    CuQuickControl all[CU_QC_SLOTS]{};
    const bool ok = ca::guarded("quick controls", device, [&] {
        n = o.effect ? qc::read(o.effect, own, CU_QC_SLOTS, nullptr) : qc::trackRead(o.channel.dev, {}, {}, tracks, CU_QC_SLOTS, nullptr);
        for (int i = 0; i < n; ++i) {
            void* dest = destinationOf(o, i);
            if (!dest) continue;
            all[i].target = targetOf(o, targets::placeOf(dest));
            o.effect ? take(own[i], all[i]) : take(tracks[i], all[i]);
        }
    });
    if (!ok) return CU_CHAIN_UNKNOWN;
    if (n < 0) return CU_CHAIN_NO_SLOT;
    for (int i = 0; out && i < n && i < cap; ++i) out[i] = all[i];
    return n;
}

// The Binding::Value of a target of this owner.
int valueOf(const Owner& o, const CuModulationTarget& t, void*& value)
{
    Place p;
    if (int r = targets::placeOf(t, p)) return r;
    if (o.effect && (t.kind != CU_MODULATION_PARAMETER || p.device != o.effect)) return CU_MODULATION_NOT_POSSIBLE;
    bool here = true;
    if (!ca::guarded("target", t.device, [&] {
            here = o.effect || t.device == o.id || pi::channelOfDevice(p.device) == o.channel.dev || pi::isUnderNode(p.device, o.channel.dev);
            value = p.value ? p.value : cb::vcall<void*>(p.device, g_valueByTag, p.at.tag);
            if (value && cb::at<int32_t>(value, g_tag) != p.at.tag) value = nullptr;       // Cubase answers some unknown tag with another value
        }))
        return CU_CHAIN_UNKNOWN;
    return !here ? CU_MODULATION_OTHER_TRACK : value ? CU_CHAIN_OK : CU_MODULATION_NOT_POSSIBLE;
}

int point(const CuHost* self, CuDeviceId device, int32_t number, const CuModulationTarget* target, uint32_t flags)
{
    std::string owner;
    if (!onUiThread() || !liveHostId(self, owner) || (flags & ~static_cast<uint32_t>(CU_CHAIN_CHECK_ONLY))) return CU_CHAIN_BAD_ARG;
    Owner o;
    if (int r = ownerOf(device, o)) return r;
    const int n = list(device, nullptr, 0);
    if (n < 0) return n;
    if (number < 0 || number >= n) return CU_CHAIN_NO_SLOT;
    void* value = nullptr;
    if (target)
        if (int r = valueOf(o, *target, value)) return r;
    if (int r = ca::freeNow()) return r;
    void* const before = destinationOf(o, number);
    if ((flags & CU_CHAIN_CHECK_ONLY) || before == value) return CU_CHAIN_OK;

    if (o.effect) target ? qc::assign(o.effect, number, target->number) : qc::clear(o.effect, number);
    else target ? qc::trackPoint(o.channel.dev, number, value) : qc::trackClear(o.channel.dev, number);
    void* const now = destinationOf(o, number);
    CU_LOGI("quick controls: %s %s %d of %s %llu: %s", owner.c_str(), target ? "pointed" : "cleared", number + 1, o.effect ? "plug-in" : "channel",
            (unsigned long long)device, now == value ? "done" : now == before ? "not taken" : "not held");
    return now == value ? CU_CHAIN_OK : now == before ? CU_CHAIN_UNCHANGED : CU_CHAIN_NOT_HELD;
}

CuInsert handleOf(CuDeviceId id) { return reinterpret_cast<CuInsert>(static_cast<uintptr_t>(id)); }

int learnStart(const CuHost* self, CuDeviceId plugin)
{
    std::string owner;
    if (!onUiThread() || !liveHostId(self, owner)) return CU_CHAIN_BAD_ARG;
    Owner o;
    if (int r = ownerOf(plugin, o)) return r;
    qc::learnStop(handleOf(plugin), owner, "started anew", qc::Named::Device);
    return o.effect && qc::learnStart(o.effect, handleOf(plugin), owner, qc::Named::Device) == 0 ? CU_CHAIN_OK : CU_CHAIN_NO_SLOT;
}

int learnPoll(const CuHost* self, CuDeviceId plugin, uint32_t* paramId, double* before)
{
    std::string owner;
    if (!onUiThread() || !paramId || !liveHostId(self, owner)) return CU_CHAIN_BAD_ARG;
    const int r = qc::learnPoll(handleOf(plugin), owner, paramId, qc::Named::Device, before);
    return r < 0 ? CU_QUICK_CONTROL_NO_LEARN : r;
}

int learnStop(const CuHost* self, CuDeviceId plugin)
{
    std::string owner;
    if (!onUiThread() || !liveHostId(self, owner)) return CU_CHAIN_BAD_ARG;
    qc::learnStop(handleOf(plugin), owner, "stopped by the mod", qc::Named::Device);
    return CU_CHAIN_OK;
}

const CuQuickControlsApi kTable = {
    CU_QUICK_CONTROLS_API_VERSION, (uint32_t)sizeof(CuQuickControlsApi), 0, 0, list, point, learnStart, learnPoll, learnStop,
};

const void* initQuickControls(std::string& whyOut)
{
    if (!sym::trusted()) { whyOut = "symbol map not trusted"; return nullptr; }
    if (dialogOpen() < 0 || popupOpen() < 0) { whyOut = "no test for an open dialog or list on this build"; return nullptr; }
    if (!qc::available() || !qc::trackAvailable()) { whyOut = "no Quick Controls on this build"; return nullptr; }
    const bool ok = targets::resolve(whyOut) && requireOff("PDeviceNode.vslot.getValueByTag", g_valueByTag, whyOut) && requireOff("BindingValue.tag", g_tag, whyOut) &&
                    requireOff("BindingValue.ivalue", g_ivalue, whyOut);
    return ok ? &kTable : nullptr;
}

} // namespace

extern const Desc kQuickControlsService = {
    CU_SVC_QUICK_CONTROLS_NAME, CU_QUICK_CONTROLS_API_VERSION, true, initQuickControls, nullptr, nullptr, nullptr, nullptr,
};

} // namespace cucu::service
