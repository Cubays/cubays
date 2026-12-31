// Core service "cubays.exp.chain" v1 (sdk/include/cubays/service_chain.h): the plug-ins, sends and output of a mixer
// channel. This file: the table, and the checks at its start. The calls are in service_chain_slots.cpp,
// service_chain_move.cpp, service_chain_sends.cpp, service_chain_midi.cpp, service_chain_strip.cpp, service_chain_sidechain.cpp
// and service_chain_history.cpp, what they share in service_chain_gate.cpp (service_chain_api.h);
// the rules (identities, search, what a destination means, refusals) in service_chain_logic.h; what touches Cubase in
// service_chain_plugins.cpp, service_chain_routing.cpp and service_chain_*_host.cpp (service_chain_internal.h).
#include <string>
#include "cubase.h"
#include "log.h"
#include "mixer_jobs.h"
#include "service.h"
#include "service_chain_api.h"
#include "service_logic.h"
#include "service_plugins_internal.h"
#include "symbols.h"

namespace cucu::service {

namespace {

CuChainApi g_table = {
    CU_CHAIN_API_VERSION, (uint32_t)sizeof(CuChainApi), 0, 0,
    chain_api::ready,
    chain_api::find,
    chain_api::plugin,
    chain_api::slotCount,
    chain_api::slot,
    chain_api::load,
    chain_api::remove,
    chain_api::sendCount,
    chain_api::send,
    chain_api::setSend,
    chain_api::output,
    chain_api::setOutput,
    chain_api::destinations,
    chain_api::mixHistory,
    nullptr, nullptr,             // moveSlot, orderSlots: when their part is there
    nullptr, nullptr, nullptr,    // midiOut, midiPorts, setMidiOut: likewise
    nullptr, nullptr, nullptr, nullptr,    // strip, stripModules, bypass, setBypass
    nullptr, nullptr, nullptr,    // sideChain, sideChainSources, setSideChain
    nullptr,                      // modulatorSlots
};

// A part added later that this Cubase does not have leaves its functions NULL (CU_SVC_HAS_FN); the rest works on.
void addParts()
{
    std::string why;
    if (chain_internal::resolveMove(why)) {
        g_table.moveSlot = chain_api::moveSlot;
        g_table.orderSlots = chain_api::orderSlots;
    } else CU_LOGW("service cubays.exp.chain: no order of the inserts: %s", why.c_str());
    if (chain_internal::resolveMidiOut(why)) {
        g_table.midiOut = chain_api::midiOut;
        g_table.midiPorts = chain_api::midiPorts;
        g_table.setMidiOut = chain_api::setMidiOut;
    } else CU_LOGW("service cubays.exp.chain: no MIDI output: %s", why.c_str());
    if (chain_internal::resolveStrip(why)) {
        g_table.strip = chain_api::strip;
        g_table.stripModules = chain_api::stripModules;
        g_table.bypass = chain_api::bypass;
        g_table.setBypass = chain_api::setBypass;
    } else CU_LOGW("service cubays.exp.chain: no channel strip: %s", why.c_str());
    if (chain_internal::resolveSideChain(why)) {
        g_table.sideChain = chain_api::sideChain;
        g_table.sideChainSources = chain_api::sideChainSources;
        g_table.setSideChain = chain_api::setSideChain;
    } else CU_LOGW("service cubays.exp.chain: no side-chain: %s", why.c_str());
    if (cb::modConnectionsAvailable()) g_table.modulatorSlots = chain_api::modulatorSlots;
    else CU_LOGW("service cubays.exp.chain: no modulators");
}

const void* initChain(std::string& whyOut)
{
    if (!sym::trusted()) { whyOut = "symbol map not trusted"; return nullptr; }
    if (dialogOpen() < 0 || popupOpen() < 0) { whyOut = "no test for an open dialog or list on this build"; return nullptr; }
    const bool ok = plugins_internal::resolveSharedPrereqs(whyOut) && mixer_internal::resolve(whyOut) &&
                    chain_internal::resolvePlugins(whyOut) && chain_internal::resolveRouting(whyOut) && mixer_jobs::resolve(whyOut);
    if (!ok) return nullptr;
    addParts();
    return &g_table;
}

} // namespace

extern const Desc kChainService = {
    CU_SVC_CHAIN_NAME,
    CU_CHAIN_API_VERSION,
    true,
    initChain,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
};

} // namespace cucu::service
