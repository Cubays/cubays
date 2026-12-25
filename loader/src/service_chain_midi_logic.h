#pragma once
// Where a MIDI track plays (core service "cubays.exp.chain", service_chain_midi.cpp): Cubase's numbers of a channel against
// ours, and which port of the list a caller means. No Cubase; loader/selftest/service_chain_midi_selftest.cpp.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include <cubays/service_chain.h>
#include "service_abi_logic.h"

namespace cucu::service::chain::logic {

constexpr int32_t kMidiChannels = 16;

// Cubase: -1 "Any", 0 .. 15. Ours: CU_MIDI_ANY_CHANNEL, 1 .. 16.
inline int32_t midiChannelOf(int32_t cubase) { return cubase < 0 ? static_cast<int32_t>(CU_MIDI_ANY_CHANNEL) : cubase + 1; }
inline int32_t cubaseMidiChannel(int32_t channel) { return channel - 1; }
inline bool midiChannelOk(int32_t channel) { return channel >= CU_MIDI_ANY_CHANNEL && channel <= kMidiChannels; }

struct Port { uint32_t id = 0; std::string name; };      // id 0: "Not Connected"

inline std::string cutPortName(const std::string& name)
{
    char b[sizeof(CuMidiPort::nameUtf8)];
    abi::copyUtf8Z(b, sizeof b, name);
    return b;
}

// Which of the offered ports `want` means: its index, CU_CHAIN_NOT_ALLOWED or CU_CHAIN_AMBIGUOUS. The name finds it, the id
// chooses between ports of the same name; without a name the id alone, 0 being "Not Connected".
inline int resolvePort(const std::vector<Port>& offered, const Port& want)
{
    int found = -1, same = 0;
    for (size_t i = 0; i < offered.size(); ++i) {
        const Port& p = offered[i];
        if (want.name.empty() ? p.id == want.id : p.id && cutPortName(p.name) == want.name) {
            if (want.id && p.id == want.id) return static_cast<int>(i);
            found = static_cast<int>(i);
            ++same;
        }
    }
    return !same ? CU_CHAIN_NOT_ALLOWED : same == 1 ? found : CU_CHAIN_AMBIGUOUS;
}

} // namespace cucu::service::chain::logic
