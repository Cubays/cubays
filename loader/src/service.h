#pragma once
// Core services: per-category function tables a mod asks for by name and exact ABI version (CuHost::service, one
// header per category in sdk/include/cubays/). The registry and its rules: service_logic.h. A new category is one SDK
// header, one core file with its Desc, and one line in service.cpp's list; it never edits the lifecycle sites below.
#include <cstdint>
#include <string>

struct CuHost;

namespace cucu::service {

const void* query(const CuHost* self, const char* name, uint32_t abiVersion);   // CuHost::service (api.cpp)

// Lifecycle, called once from each site (every Ready service's callback runs under its own core guard):
void modBeginUnload(const std::string& modId);                // mods.cpp unloadMod (before CubaysModExit) and disconnect
void modDisconnect(const std::string& modId, bool faulted);   // mods.cpp disconnect / unloadMod, before FreeLibrary
void beginShutdown();      // runtimeStop, first: no service starts from here on (query answers NULL)
void beforeStopMods();     // runtimeStop, before stopMods (reverse init order)
void shutdown();           // runtimeStop, after stopMods, before hooks::shutdown (reverse init order)

} // namespace cucu::service
