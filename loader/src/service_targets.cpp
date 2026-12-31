// A value of a track by its CuModulationTarget, and back: see service_targets.h.
#include "service_targets.h"
#include "service_channel_parts.h"
#include "service_checks.h"
#include "service_modulation_logic.h"
#include "service_plugins_internal.h"

namespace cucu::service::targets {

namespace ca = chain_api;
namespace ci = chain_internal;
namespace pi = plugins_internal;
using ci::Channel;
using modulation::logic::targetOk;

namespace {

struct { int32_t owner = 0, tag = 0; } a;   // of a Binding::Value

void* valueOf(const Channel& ch, int32_t kind, uint32_t number)
{
    if (ch.midi) return nullptr;
    if (kind == CU_MODULATION_SEND_LEVEL)
        return number < static_cast<uint32_t>(ci::sendCount(ch)) ? ci::sendValue(ch, static_cast<int32_t>(number), CU_CHAIN_LEVEL) : nullptr;
    return mixer_internal::valueOf(ch, kind == CU_MODULATION_VOLUME ? CU_MIX_VOLUME : CU_MIX_PAN);
}

} // namespace

bool resolve(std::string& why)
{
    return pi::resolveSharedPrereqs(why) && channel_parts::resolve(why) && mixer_internal::resolve(why) && ci::resolvePlugins(why) &&
           ci::resolveRouting(why) && requireOff("BindingValue.owner", a.owner, why) && requireOff("BindingValue.tag", a.tag, why);
}

Place placeOf(void* value)
{
    Place p;
    void* owner = value ? cb::at(value, a.owner) : nullptr;
    if (const CuDeviceId id = owner ? ca::idOf(owner) : 0) p = { { static_cast<int64_t>(id), cb::at<int32_t>(value, a.tag), 0 }, owner, value };
    return p;
}

int placeOf(const CuModulationTarget& t, Place& out)
{
    if (!targetOk(t)) return CU_CHAIN_BAD_ARG;
    if (t.kind == CU_MODULATION_PARAMETER) {
        const auto base = static_cast<uint32_t>(cb::vstParamTagBase());
        void* dev = nullptr;
        if (!ca::guarded("target", t.device, [&] { dev = pi::resolveDeviceById(t.device); if (dev && pi::classifyDevice(dev) == CU_PDEV_NONE) dev = nullptr; }))
            return CU_CHAIN_UNKNOWN;
        if (!dev) return CU_CHAIN_GONE;
        if (t.number > static_cast<uint32_t>(INT32_MAX) - base) return CU_MODULATION_NOT_POSSIBLE;
        out = { { static_cast<int64_t>(t.device), static_cast<int32_t>(t.number + base), 0 }, dev, nullptr };
        return CU_CHAIN_OK;
    }
    if (t.kind == CU_MODULATION_OTHER) {
        void* dev = nullptr;
        if (!ca::guarded("target", t.device, [&] { dev = pi::resolveDeviceById(t.device); })) return CU_CHAIN_UNKNOWN;
        if (!dev) return CU_CHAIN_GONE;
        out = { { static_cast<int64_t>(t.device), static_cast<int32_t>(t.number), 0 }, dev, nullptr };
        return CU_CHAIN_OK;
    }
    Channel ch;
    if (int r = ca::channelById(t.device, ch)) return r;
    if (!ca::guarded("target", t.device, [&] { out = placeOf(valueOf(ch, t.kind, t.number)); })) return CU_CHAIN_UNKNOWN;
    return out.device ? CU_CHAIN_OK : CU_CHAIN_NO_SLOT;
}

CuModulationTarget targetOf(const Channel& channel, CuDeviceId channelId, const cb::ModParam& p)
{
    const auto is = [&](int32_t kind, uint32_t number) { return same(placeOf(valueOf(channel, kind, number)).at, p); };
    for (int32_t kind : { CU_MODULATION_VOLUME, CU_MODULATION_PAN })
        if (is(kind, 0)) return { channelId, kind, 0 };
    for (int32_t i = 0, n = ci::sendCount(channel); i < n; ++i)
        if (is(CU_MODULATION_SEND_LEVEL, i)) return { channelId, CU_MODULATION_SEND_LEVEL, static_cast<uint32_t>(i) };
    const auto id = static_cast<CuDeviceId>(p.device);
    const int32_t base = cb::vstParamTagBase();
    void* dev = pi::resolveDeviceById(id);
    if (dev && p.tag >= base && pi::classifyDevice(dev) != CU_PDEV_NONE) return { id, CU_MODULATION_PARAMETER, static_cast<uint32_t>(p.tag - base) };
    return { id, CU_MODULATION_OTHER, static_cast<uint32_t>(p.tag) };
}

} // namespace cucu::service::targets
