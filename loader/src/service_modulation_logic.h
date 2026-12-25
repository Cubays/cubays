#pragma once
// Pure offline-testable logic of core service "cubays.exp.modulation" (service_modulation.cpp): which arguments are refused, what
// Cubase's answer to a new connection means, and which write it takes. Exercised by loader/selftest/service_modulation_selftest.cpp.
#include <cstdint>
#include <cubays/service_modulation.h>
#include "service_mixer_logic.h"

namespace cucu::service::modulation::logic {

inline bool targetOk(const CuModulationTarget& t)
{
    const bool counted = t.kind != CU_MODULATION_VOLUME && t.kind != CU_MODULATION_PAN;
    return t.device && t.kind >= CU_MODULATION_PARAMETER && t.kind <= CU_MODULATION_OTHER && (counted || !t.number);
}

inline int checkSettings(const CuModulation& m)
{
    const bool known = (m.polarity == CU_MOD_BIPOLAR || m.polarity == CU_MOD_UNIPOLAR) && (m.on == 0 || m.on == 1);
    return known && m.depth >= -1.0 && m.depth <= 1.0 ? CU_CHAIN_OK : CU_CHAIN_OUT_OF_RANGE;   // NaN too
}

// Cubase's answer to a new connection, asked or made: 0 not found, 1 there already, 2 another track, 3 not modulatable, 5 a modulator's
// own parameter, 6 made (or it would be). -1: it could not be asked.
inline int statusOf(int answer)
{
    switch (answer) {
    case 6: return CU_CHAIN_OK;
    case 1: return CU_MODULATION_EXISTS;
    case 2: return CU_MODULATION_OTHER_TRACK;
    case 0: case 3: case 5: return CU_MODULATION_NOT_POSSIBLE;
    default: return CU_CHAIN_UNKNOWN;
    }
}

struct Settings { double depth = 0; int32_t polarity = 0; bool on = false; };

inline Settings settingsOf(const CuModulation& m) { return { m.depth, m.polarity, m.on != 0 }; }
inline bool sameCurve(const Settings& a, const Settings& b) { return a.depth == b.depth && a.polarity == b.polarity; }
inline bool same(const Settings& a, const Settings& b) { return sameCurve(a, b) && a.on == b.on; }

inline double decibels(double db) { return db <= CU_MIX_SILENCE_DB ? CU_MIX_SILENCE_DB : mixer::logic::roundTo(db, 10000); }

} // namespace cucu::service::modulation::logic
