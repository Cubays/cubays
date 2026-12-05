#include <cctype>
#include <cstring>
#include "zone_logic.h"

namespace cucu::zone {

bool singleZone(uint32_t z)
{
    return z && !(z & ~kAllZones) && !(z & (z - 1));
}

int zoneCount(uint32_t mask)
{
    int n = 0;
    for (uint32_t z : kZoneOrder) n += (mask & z) ? 1 : 0;
    return n;
}

uint32_t firstZone(uint32_t mask)
{
    for (uint32_t z : kZoneOrder) if (mask & z) return z;
    return 0;
}

uint32_t resolveZones(uint32_t requested, uint32_t available, int& rc)
{
    rc = 0;
    uint32_t known = requested & kAllZones;
    if (!known) return CU_ZONE_LOWER;
    uint32_t z = known & available;
    if (!z) rc = kZoneUnavailable;
    return z;
}

uint32_t pickZone(uint32_t supported, uint32_t preferred, uint32_t current)
{
    supported &= kAllZones;
    if (!supported) return CU_ZONE_LOWER;
    if (singleZone(supported)) return supported;
    if (singleZone(preferred) && (supported & preferred)) return preferred;
    if (singleZone(current) && (supported & current)) return current;
    return firstZone(supported);
}

const char* pathPrefix(uint32_t z)
{
    switch (z) {
    case CU_ZONE_RIGHT:   return "project:rightzone:";
    case CU_ZONE_LEFT:    return "project:leftzone:";
    case CU_ZONE_CHANNEL: return "project:leftzone2:";
    default:              return "project:lowerzone:";
    }
}

const char* zoneLabel(uint32_t z)
{
    switch (z) {
    case CU_ZONE_RIGHT:   return "right zone";
    case CU_ZONE_LEFT:    return "left zone";
    case CU_ZONE_CHANNEL: return "channel column";
    default:              return "lower zone";
    }
}

const char* zoneKey(uint32_t z)
{
    switch (z) {
    case CU_ZONE_LOWER:   return "lower";
    case CU_ZONE_RIGHT:   return "right";
    case CU_ZONE_LEFT:    return "left";
    case CU_ZONE_CHANNEL: return "channel";
    default:              return "";
    }
}

uint32_t parseZoneKey(const std::string& s)
{
    std::string l;
    l.reserve(s.size());
    for (unsigned char c : s) l += (char)std::tolower(c);
    for (uint32_t z : kZoneOrder) {
        std::string k = zoneKey(z);
        if (l == k || l == k + "zone" || l == k + "_zone") return z;
    }
    if (l == "leftzone2" || l == "channelcolumn" || l == "channel_column") return CU_ZONE_CHANNEL;
    return 0;
}

const char* prefsKey(uint32_t z)
{
    switch (z) {
    case CU_ZONE_RIGHT:   return "rightZone";
    case CU_ZONE_LEFT:    return "leftZone";
    case CU_ZONE_CHANNEL: return "channelZone";
    default:              return "";
    }
}

int locationIndex(uint32_t supported, uint32_t zone)
{
    int i = 0;
    for (uint32_t z : kZoneOrder) {
        if (!(supported & z)) continue;
        if (z == zone) return i;
        ++i;
    }
    return -1;
}

uint32_t locationZone(uint32_t supported, int index)
{
    int i = 0;
    for (uint32_t z : kZoneOrder)
        if ((supported & z) && i++ == index) return z;
    return 0;
}

bool channelPathId(const char* path, std::string& id)
{
    static constexpr char kPrefix[] = "project:leftzone2:";
    constexpr size_t n = sizeof kPrefix - 1;
    if (!path || std::strncmp(path, kPrefix, n) != 0) return false;
    const char* rest = path + n;
    if (!*rest || std::strchr(rest, ':')) return false;
    id = rest;
    return true;
}

} // namespace cucu::zone
