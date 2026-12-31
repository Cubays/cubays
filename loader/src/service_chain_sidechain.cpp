// Core service "cubays.exp.chain": the side-chain of what a slot holds, its inputs, what goes into them, and its switch. The
// sources are sends and outputs: service_chain_sends.cpp sets them.
#include <vector>
#include "service_chain_api.h"

namespace cucu::service::chain_api {

using namespace chain::logic;
namespace ci = chain_internal;

namespace {

int32_t readSide(const Channel& ch, int32_t number)
{
    void* slot = ci::slotOf(ch, number);
    return slot ? ci::sideSwitch(slot) : -1;
}

void writeSide(const Channel& ch, int32_t number, bool on)
{
    if (void* slot = ci::slotOf(ch, number)) ci::writeSideSwitch(slot, on);
}

const Switch kSideChain = { "side-chain", readSide, writeSide };

// `f` with the slot, under the guard: CU_CHAIN_OK or why not.
template <class F> int withSlot(CuDeviceId id, int32_t number, F f)
{
    Channel ch;
    if (int r = channelById(id, ch)) return r;
    void* slot = nullptr;
    if (!guarded("side-chain", id, [&] { slot = ci::slotOf(ch, number); if (slot) f(slot); })) return CU_CHAIN_UNKNOWN;
    return slot ? CU_CHAIN_OK : CU_CHAIN_NO_SLOT;
}

} // namespace

int sideChain(CuDeviceId id, int32_t number, CuChainDest* out, int cap, int32_t* on)
{
    if (on) *on = -1;
    std::vector<Dest> inputs;
    int32_t now = -1;
    if (int r = withSlot(id, number, [&](void* slot) { now = ci::sideSwitch(slot); ci::sideInputs(slot, inputs); })) return r;
    if (on) *on = now;
    for (size_t i = 0; out && i < inputs.size() && static_cast<int>(i) < cap; ++i) fill(inputs[i], out[i]);
    return static_cast<int>(inputs.size());
}

int sideChainSources(CuDeviceId id, int32_t number, CuChainSource* out, int cap)
{
    std::vector<ci::Source> sources;
    if (int r = withSlot(id, number, [&](void* slot) { ci::sideSources(slot, sources); })) return r;
    for (size_t i = 0; out && i < sources.size() && static_cast<int>(i) < cap; ++i) {
        const ci::Source& s = sources[i];
        out[i] = { s.channel, s.number, s.input, s.on, 0 };
    }
    return static_cast<int>(sources.size());
}

int setSideChain(const CuHost* self, CuDeviceId id, int32_t number, CuDeviceId device, int32_t on, uint32_t flags, CuChainResult* out)
{
    return setSwitch(kSideChain, self, id, number, device, on, flags, out);
}

} // namespace cucu::service::chain_api
