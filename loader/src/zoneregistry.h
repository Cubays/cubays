#pragma once
// Cubase's zone ProviderRegistry (IZoneComponentsProviderRegistry, cb::zoneRegistry()): zone tabs (zonetab.cpp) and
// track Inspector sections (inspector.cpp) are both registered through it.
#include "pluginterfaces/base/funknown.h"
#include "com.h"

namespace cucu::zone {

// IZoneComponentProvider {39A444A2-4C9E-4FF4-B2C4-819B7107B93F}
constexpr Guid kIZoneComponentProvider(0x39A444A2, 0x4C9E, 0x4FF4, 0xB2, 0xC4, 0x81, 0x9B, 0x71, 0x07, 0xB9, 0x3F);

// Cubase 16 ZoneComponentDesc (0x40 bytes), copied by the registry.
struct ZoneComponentDesc {
    const char*     id;
    const char16_t* title;
    const char16_t* shortTitle;   // copied by registry (title-short in ItemDesc)
    const char16_t* tooltip;      // unused by built-ins
    Steinberg::int32 flags;       // 1: no tab in the zone's tab strip (the entry is kept for view lookups)
    const char*     icon;
    Steinberg::int32 priority;
    Steinberg::int32 reserved;
    Steinberg::FUnknown* extra;
};
static_assert(sizeof(ZoneComponentDesc) == 0x40, "ZoneComponentDesc layout");

class IZoneComponentProvider : public Steinberg::FUnknown {
public:
    virtual Steinberg::tresult PLUGIN_API createView(const char* path, Steinberg::FUnknown* context, Steinberg::FUnknown** outView) = 0;
    virtual Steinberg::tresult PLUGIN_API viewRemoved(const char* path, Steinberg::FUnknown* context, Steinberg::FUnknown* view) = 0;
};

class IZoneComponentsProviderRegistry : public Steinberg::FUnknown {
public:
    virtual Steinberg::tresult PLUGIN_API registerProvider(const char* path, const ZoneComponentDesc* desc, IZoneComponentProvider* p) = 0;
    virtual Steinberg::tresult PLUGIN_API setDescription(const char* path, const ZoneComponentDesc* desc) = 0;
    virtual Steinberg::tresult PLUGIN_API unregisterProvider(const char* path) = 0;
};

} // namespace cucu::zone
