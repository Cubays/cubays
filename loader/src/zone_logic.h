#pragma once
// Pure part of the zone tabs (zonetab.cpp, tabhost.cpp, mods.cpp): zone bits, their order, paths and names, which zone
// a tab lands in. No Cubase, no Windows calls: the core selftest (loader/selftest) runs it offline.
#include <cstdint>
#include <string>
#include <cubays/cubays.h>

namespace cucu::zone {

inline constexpr uint32_t kAllZones = CU_ZONE_LOWER | CU_ZONE_RIGHT | CU_ZONE_LEFT | CU_ZONE_CHANNEL;
// Display and fallback order: Settings > Mods lists the Location choices in it, and a tab whose zone is not picked
// goes to the first of its zones in it.
inline constexpr uint32_t kZoneOrder[] = { CU_ZONE_LOWER, CU_ZONE_RIGHT, CU_ZONE_LEFT, CU_ZONE_CHANNEL };

bool     singleZone(uint32_t z);            // exactly one CuZone bit (of kAllZones)
int      zoneCount(uint32_t mask);          // CuZone bits set in mask & kAllZones
uint32_t firstZone(uint32_t mask);          // the first of mask's zones in kZoneOrder, 0 for none

// The zones a zoneTabRegisterIn(requested) tab goes into, given the zones this Cubase build has (`available`).
// No known bit at all (0 or only future bits): CU_ZONE_LOWER, as before Cubays 0.6.0. Known bits but none of them
// available (the Channel column without the core's support): 0 and rc = kZoneUnavailable; else rc = 0.
inline constexpr int kZoneUnavailable = -6;
uint32_t resolveZones(uint32_t requested, uint32_t available, int& rc);

// The zone a tab supporting `supported` (non-zero) is shown in: the only one; else the user's / manifest's
// `preferred` zone when it is one of them; else `current` when it is one of them; else the first in kZoneOrder.
uint32_t pickZone(uint32_t supported, uint32_t preferred, uint32_t current);

// Cubase's provider path prefix ("project:lowerzone:" .. "project:leftzone2:"); the Lower Zone's for anything else.
const char* pathPrefix(uint32_t z);
const char* zoneLabel(uint32_t z);          // "lower zone", "right zone", "left zone", "channel column" (log text)
// mods.json "zones" / mod.json "zones" and "defaultZone" names: "lower", "right", "left", "channel".
const char* zoneKey(uint32_t z);            // "" for anything but one zone bit
uint32_t parseZoneKey(const std::string& s);   // case-insensitive; also "lowerzone", "lower_zone", ...; 0 when unknown
// tabs.json key of a host tab's prefs: "" for the Lower Zone (the top level), "rightZone", "leftZone", "channelZone".
const char* prefsKey(uint32_t z);

// Settings > Mods' Location choice lists the zones of `supported` in kZoneOrder: choice index <-> zone.
int      locationIndex(uint32_t supported, uint32_t zone);   // -1 when `zone` is not one of the listed
uint32_t locationZone(uint32_t supported, int index);       // 0 when out of range

// "project:leftzone2:<id>" with exactly three segments and a non-empty id: true, and `id` set. The Channel column's
// path check (zonetab.cpp) accepts such a path only for ids the core registers there.
bool channelPathId(const char* path, std::string& id);

} // namespace cucu::zone
