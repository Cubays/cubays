// Core service "cubays.exp.chain": the places of the channel strip and what fits them, and the switches of what a slot holds
// (its bypass here, its side-chain in service_chain_sidechain.cpp). A module is loaded and removed as an insert is:
// service_chain_slots.cpp.
#include <algorithm>
#include <string>
#include <vector>
#include "cubase.h"
#include "log.h"
#include "service_abi_logic.h"
#include "service_chain_api.h"
#include "service_channel_parts.h"

namespace cucu::service::chain_api {

using namespace chain::logic;
namespace ci = chain_internal;

namespace {

struct Write {
    const Switch& sw;
    const Channel& ch;
    int32_t number;
    bool on;
};

void writeSwitch(void* ctx)
{
    const Write& w = *static_cast<Write*>(ctx);
    w.sw.write(w.ch, w.number, w.on);
}

const Switch kBypass = { "bypass", ci::bypassed, ci::writeBypass };

} // namespace

int strip(CuDeviceId id, int32_t* slots, int cap)
{
    Channel ch;
    if (int r = channelById(id, ch)) return r;
    std::vector<int32_t> places;
    const bool ok = guarded("strip", id, [&] {
        if (!ch.midi)
            for (void* s : channel_parts::stripSlots(ch.dev))
                if (const int32_t place = channel_parts::placeOf(s)) places.push_back(place);
    });
    if (!ok) return CU_CHAIN_UNKNOWN;
    for (size_t i = 0; slots && i < places.size() && static_cast<int>(i) < cap; ++i) slots[i] = places[i];
    return static_cast<int>(places.size());
}

int stripModules(int32_t number, CuChainPlugin* out, int cap)
{
    if (!onUiThread()) return CU_CHAIN_BAD_ARG;
    if (!isModulePlace(number)) return CU_CHAIN_NO_SLOT;
    std::vector<ci::Plugin> all;
    if (!guarded("modules", 0, [&] { ci::modules(number, all); })) return CU_CHAIN_UNKNOWN;
    std::sort(all.begin(), all.end(), [](const ci::Plugin& a, const ci::Plugin& b) { return a.name != b.name ? a.name < b.name : a.id < b.id; });
    for (size_t i = 0; out && i < all.size() && static_cast<int>(i) < cap; ++i) fill(all[i], out[i]);
    return static_cast<int>(all.size());
}

int bypass(CuDeviceId id, int32_t number, int32_t* on)
{
    if (!on) return CU_CHAIN_BAD_ARG;
    *on = 0;
    Channel ch;
    if (int r = channelById(id, ch)) return r;
    int32_t now = -1;
    if (!guarded("bypass", id, [&] {
            now = ci::bypassed(ch, number);
            if (now > 0 && !ci::deviceOf(ch, number)) now = 0;
        }))
        return CU_CHAIN_UNKNOWN;
    if (now < 0) return CU_CHAIN_NO_SLOT;
    *on = now;
    return CU_CHAIN_OK;
}

int setSwitch(const Switch& sw, const CuHost* self, CuDeviceId id, int32_t number, CuDeviceId device, int32_t on, uint32_t flags, CuChainResult* out)
{
    std::string owner;
    if (!onUiThread() || (out && !abi::sizeOk(out, kResultV1)) || !liveHostId(self, owner) || (on != 0 && on != 1) ||
        (flags & ~static_cast<uint32_t>(CU_CHAIN_CHECK_ONLY)))
        return CU_CHAIN_BAD_ARG;
    CuChainResult res{};
    auto answer = [&](int status) {
        if (out) abi::copyOut(out, res);
        return status;
    };
    Channel ch;
    if (int r = channelById(id, ch)) return answer(r);
    SwitchFacts f;
    bool there = false;
    const bool ok = guarded(sw.name, id, [&] {
        void* slot = number == CU_CHAIN_PRE_SECTION ? nullptr : ci::slotOf(ch, number);
        void* dev = ci::deviceOf(ch, number);
        there = slot || dev;
        f.holds = idOf(dev);
        f.now = dev ? sw.read(ch, number) : -1;
        f.frozen = ci::frozen(ch);
        f.deactivated = slot && ci::deactivated(ch, slot);
    });
    if (!ok) return answer(CU_CHAIN_UNKNOWN);
    if (!there) return answer(CU_CHAIN_NO_SLOT);
    if (int r = switchRefusal(number, f, device)) return answer(r);
    if (int r = freeNow()) return answer(r);
    if (int r = entryFree(self, owner)) return answer(r);
    if ((flags & CU_CHAIN_CHECK_ONLY) || f.now == on) return answer(CU_CHAIN_OK);

    Write w{ sw, ch, number, on != 0 };
    beginEntry(self, owner);
    change(writeSwitch, &w, /*loading=*/false);
    res.written = 1;
    res.history = endEntry(self, owner, /*plugin=*/false);
    int32_t now = -1;
    if (!guarded(sw.name, id, [&] { now = sw.read(ch, number); }) || now < 0) return answer(CU_CHAIN_CANNOT_TELL);
    res.differs = now != on;
    CU_LOGD("chain: %s set %s of slot %d of channel %llu to %d: %d", owner.c_str(), sw.name, number, (unsigned long long)id, on, now);
    return answer(res.differs ? CU_CHAIN_NOT_HELD : CU_CHAIN_OK);
}

int setBypass(const CuHost* self, CuDeviceId id, int32_t number, CuDeviceId device, int32_t on, uint32_t flags, CuChainResult* out)
{
    return setSwitch(kBypass, self, id, number, device, on, flags, out);
}

} // namespace cucu::service::chain_api
