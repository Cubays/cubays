#pragma once
// A value of a track as a mod names it (CuModulationTarget) and as Cubase does (device and tag, Binding::Value): what a modulator moves
// (service_modulation.cpp) and what a Quick Control points to (service_quick_controls.cpp). UI thread.
#include <string>
#include <cubays/service_modulation.h>
#include "cubase.h"
#include "service_chain_api.h"

namespace cucu::service::targets {

struct Place { cb::ModParam at{}; void* device = nullptr; void* value = nullptr; };

bool resolve(std::string& why);

// CU_CHAIN_OK, or why there is no such value. `value` stays null for CU_MODULATION_PARAMETER and _OTHER.
int placeOf(const CuModulationTarget& t, Place& out);

// These two: call them under ca::guarded.
Place placeOf(void* value);                                      // of a Binding::Value*; device null: its owner has no id
CuModulationTarget targetOf(const chain_api::Channel& channel, CuDeviceId channelId, const cb::ModParam& at);

} // namespace cucu::service::targets
