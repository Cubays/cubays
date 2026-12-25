#pragma once
// The parts of a mixer channel that are devices as a plug-in is, but are in no insert slot: the modules of its channel strip, its EQ,
// its Pre section (input gain, phase, low-cut, high-cut) and its modulators. Used by cubays.exp.plugins (which kind of device it is, the parameter
// behind a name) and cubays.exp.chain (the places of the strip). UI thread. No guard of its own: the services call it under one.
#include <cstdint>
#include <string>
#include <vector>
#include <cubays/service_chain.h>

namespace cucu::service::channel_parts {

// Resolves and checks every map entry used below; false with the reason. Once per session. While it is false everything
// here answers "none", and the services work on without the strip.
bool resolve(std::string& why);

std::vector<void*> stripSlots(void* channel);          // APluginSlot*, in the present order; none: the channel has no strip
int32_t placeOf(void* stripSlot);                      // CU_CHAIN_STRIP_*; 0: a kind this service does not know
int32_t cubaseKind(int32_t place);                     // Cubase's number of what goes into the place; -1: none
void*   preSection(void* channel);                     // VstCtrlInputFilter*, null: the channel has none

// CuPluginDeviceKind of a part of a channel, else CU_PDEV_NONE; `channel` (may be null): whose. Whether the channel is one of
// the active project is not asked.
int kindOf(void* device, void** channel = nullptr);

// The value behind one of Cubase's own names of the EQ ("band1:freq") or the Pre section ("lowCutFreq"): Binding::Value*, or null.
void* namedValue(void* device, const char* name);

} // namespace cucu::service::channel_parts
