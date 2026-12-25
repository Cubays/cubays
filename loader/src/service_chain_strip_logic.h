#pragma once
// Pure offline-testable logic of core service "cubays.exp.chain", the channel strip and the side-chains
// (service_chain_strip.cpp, service_chain_sidechain.cpp): what a slot number means, also a modulator's, the number of a source, and the checks of
// one switch. Exercised by loader/selftest/service_chain_strip_selftest.cpp.
#include <cstdint>
#include <cubays/service_chain.h>

namespace cucu::service::chain::logic {

inline bool isStripPlace(int32_t slot) { return slot >= CU_CHAIN_STRIP_GATE && slot <= CU_CHAIN_STRIP_LIMITER; }

// A place whose module can be another one, or none.
inline bool isModulePlace(int32_t slot) { return isStripPlace(slot) && slot != CU_CHAIN_STRIP_EQ; }

// A modulator slot, which a channel need not have.
inline bool isModulatorPlace(int32_t slot) { return slot >= CU_CHAIN_MODULATOR_SLOT && slot < CU_CHAIN_MODULATOR_SLOT + 0x100; }

// What fits a slot that is no place of the strip: the kinds of find().
inline int32_t kindIn(int32_t slot)
{
    return slot == CU_CHAIN_INSTRUMENT_SLOT ? CU_CHAIN_INSTRUMENT : isModulatorPlace(slot) ? CU_CHAIN_MODULATOR : CU_CHAIN_EFFECT;
}

// CuChainSource.number of direct routing 0, 1, 2 ..
inline int32_t numberOfDirect(int32_t index) { return -2 - index; }

// ---- one switch of what a slot holds ----
struct SwitchFacts {
    uint64_t holds = 0;       // the device in the slot
    int32_t  now = -1;        // 0, 1; -1: it has no such switch
    bool     frozen = false;
    bool     deactivated = false;
};

// The EQ and the Pre section are not frozen and not deactivated with the plug-ins.
inline int switchRefusal(int32_t slot, const SwitchFacts& f, uint64_t device)
{
    if (!device || f.holds != device) return CU_CHAIN_SLOT_CHANGED;
    if (f.now < 0) return CU_CHAIN_NOT_ALLOWED;
    if (slot == CU_CHAIN_STRIP_EQ || slot == CU_CHAIN_PRE_SECTION) return CU_CHAIN_OK;
    return f.frozen ? CU_CHAIN_FROZEN : f.deactivated ? CU_CHAIN_DEACTIVATED : CU_CHAIN_OK;
}

} // namespace cucu::service::chain::logic
