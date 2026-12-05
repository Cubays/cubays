// Offline selftest of the zone logic (zone_logic.cpp): zone bits, where a tab lands, Location names and choices, the
// channel column path check. No Cubase. Exit code 0 = all passed.
#include <cstdio>
#include <string>
#include <cubays/cubays.h>
#include "zone_logic.h"

using namespace cucu::zone;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

int main()
{
    constexpr uint32_t L = CU_ZONE_LOWER, R = CU_ZONE_RIGHT, F = CU_ZONE_LEFT, C = CU_ZONE_CHANNEL;
    constexpr uint32_t withChannel = L | R | F | C, noChannel = L | R | F;

    // bits
    CHECK(F == 4u && C == 8u && kAllZones == 15u);
    CHECK(singleZone(L) && singleZone(C) && !singleZone(0) && !singleZone(L | R) && !singleZone(16) && !singleZone(C | 16));
    CHECK(zoneCount(withChannel) == 4 && zoneCount(L | 16) == 1 && zoneCount(0) == 0);
    CHECK(firstZone(F | C) == F && firstZone(C | R) == R && firstZone(16) == 0);

    // where a registration goes
    int rc = 1;
    CHECK(resolveZones(L | R, withChannel, rc) == (L | R) && rc == 0);
    CHECK(resolveZones(0, withChannel, rc) == L && rc == 0);              // no bits: the Lower Zone, as before 0.6.0
    CHECK(resolveZones(1u << 7, withChannel, rc) == L && rc == 0);        // future bits only: the same
    CHECK(resolveZones(C, withChannel, rc) == C && rc == 0);
    // a build without the channel column: registering only there fails cleanly, with others it is left out
    CHECK(resolveZones(C, noChannel, rc) == 0 && rc == kZoneUnavailable);
    CHECK(resolveZones(C | (1u << 7), noChannel, rc) == 0 && rc == kZoneUnavailable);
    CHECK(resolveZones(L | C, noChannel, rc) == L && rc == 0);
    CHECK(resolveZones(F | C, noChannel, rc) == F && rc == 0);

    // which zone shows it
    CHECK(pickZone(C, L, L) == C);                       // only one: that one, whatever was preferred
    CHECK(pickZone(L | F, F, L) == F);                   // the user's choice
    CHECK(pickZone(L | F, C, F) == F);                   // a choice it no longer supports: where it is
    CHECK(pickZone(L | F, C, C) == L);                   // ... else the first in order
    CHECK(pickZone(R | C, 0, 0) == R && pickZone(F | C, 0, 0) == F);
    CHECK(pickZone(L | R, L | R, 0) == L);               // a mask is no choice
    CHECK(pickZone(0, R, R) == L);

    // paths and names
    CHECK(std::string(pathPrefix(L)) == "project:lowerzone:" && std::string(pathPrefix(R)) == "project:rightzone:");
    CHECK(std::string(pathPrefix(F)) == "project:leftzone:" && std::string(pathPrefix(C)) == "project:leftzone2:");
    for (uint32_t z : kZoneOrder) CHECK(parseZoneKey(zoneKey(z)) == z);
    CHECK(parseZoneKey("Left") == F && parseZoneKey("LEFTZONE") == F && parseZoneKey("left_zone") == F);
    CHECK(parseZoneKey("channel") == C && parseZoneKey("leftzone2") == C && parseZoneKey("ChannelZone") == C);
    CHECK(parseZoneKey("right_zone") == R && parseZoneKey("lowerzone") == L);
    CHECK(parseZoneKey("") == 0 && parseZoneKey("toolbar") == 0 && parseZoneKey("lef") == 0);
    CHECK(std::string(zoneKey(L | R)).empty() && std::string(prefsKey(L)).empty());
    CHECK(std::string(prefsKey(F)) == "leftZone" && std::string(prefsKey(C)) == "channelZone" &&
          std::string(prefsKey(R)) == "rightZone");

    // Location choice
    CHECK(locationIndex(L | R, L) == 0 && locationIndex(L | R, R) == 1 && locationIndex(L | R, F) == -1);
    CHECK(locationIndex(L | F | C, C) == 2 && locationIndex(R | C, C) == 1);
    CHECK(locationZone(L | F | C, 1) == F && locationZone(L | F | C, 2) == C && locationZone(L | F | C, 3) == 0);
    CHECK(locationZone(R | C, -1) == 0 && locationZone(0, 0) == 0);
    for (uint32_t s = 1; s <= kAllZones; ++s)
        for (int i = 0; i < zoneCount(s); ++i) CHECK(locationIndex(s, locationZone(s, i)) == i);

    // channel column path check
    std::string id;
    CHECK(channelPathId("project:leftzone2:CubaysChannelHostID", id) && id == "CubaysChannelHostID");
    CHECK(!channelPathId("project:leftzone2:", id) && !channelPathId("project:leftzone2:a:b", id));
    CHECK(!channelPathId("project:leftzone:x", id) && !channelPathId("mixer:leftzone2:x", id) && !channelPathId(nullptr, id));

    std::printf("zones selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
