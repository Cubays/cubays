#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <cubays/cubays.h>

namespace cucu {
struct CanvasBinding;
}

namespace cucu::zone {

// Mod tabs across Cubase zones (CU_ZONE_LOWER, CU_ZONE_RIGHT, CU_ZONE_LEFT, CU_ZONE_CHANNEL).
// A canvas tab lives in that zone's Cubays host tab sub-tab strip by default
// (tabhost.cpp); "popped out" ones, and every template tab, are registered in
// Cubase's own zone tab bar through IZoneComponentsProviderRegistry.
// Registering an id that the same owner registered before (mod reload) re-binds
// the existing tab and its open views to the new callbacks instead of failing.
int  registerTab(const CuZoneTabDesc& desc, const std::string& ownerMod);
int  registerTabIn(uint32_t zones, const CuZoneTabDesc& desc, const std::string& ownerMod);
// Always in Cubase's tab bar (the Cubays host tabs themselves).
int  registerNative(const CuZoneTabDesc& desc, const std::string& ownerMod);
int  registerNativeIn(uint32_t zone, const CuZoneTabDesc& desc, const std::string& ownerMod);
// Always in Cubase's tab bar, its view built by `factory` (a native UView, e.g. the UI module's Mods page) inside a
// live-swappable host (pagehost.h, surface kZone). When the factory returns null the tab shows `desc.canvas` (if any).
// Never in a Cubays sub-tab strip; never moved by a mod zone preference.
using Factory = std::function<void*()>;
int  registerFactoryIn(uint32_t zone, const CuZoneTabDesc& desc, Factory factory, const std::string& ownerMod);
// zoneTabRegisterIn: zones this build does not have are left out; only such zones: -6 (zone_logic.h resolveZones).
// An id that is a track Inspector section's (inspector::sectionIdTaken): -7.
void unregisterTab(const std::string& id);
void unregisterTabIn(const std::string& id, uint32_t zones);
void unregisterAll();
bool tabIdTaken(const std::string& id);   // a registered tab (any zone, host tabs too): no Inspector section id (inspector.h)

// Mod is being unloaded: detach its canvases/controllers (views stay in Cubase
// and show a placeholder until the mod registers the tab again).
void detachOwner(const std::string& ownerMod);

// Mod is disabled or removed (not reloading): take its tabs out of Cubase.
// Enabling it again registers them anew.
void removeOwner(const std::string& ownerMod);

// Bracket CubaysModMain so per-zone zoneTabRegisterIn calls reconcile once after
// all zones are registered (avoids hot-reload Right Zone host thrash).
void beginOwnerLoad(const std::string& ownerMod);
void endOwnerLoad(const std::string& ownerMod, bool succeeded);

// Before any tab registers, as a lateStart step of its own before the tab host's (runtime.cpp): the channel column's
// path check (ProviderRegistry::validatePath hook, enabled at once; held if that fails). Without the symbol or the hook CU_ZONE_CHANNEL stays unavailable.
void startZones();
uint32_t availableZones();             // CuZone bits this Cubase build has (Lower, Right, Left; Channel when started)

// Zone placement queries & live relocation (used by Mods page / mods.cpp).
uint32_t ownerSupportedZones(const std::string& ownerMod);
uint32_t ownerActiveZone(const std::string& ownerMod);
void     setOwnerZone(const std::string& ownerMod, uint32_t targetZone);

// Hook for mods.cpp to supply the persisted/manifest preferred zone for an owner.
using PreferredZoneFn = uint32_t (*)(const std::string& ownerMod);
using OwnerZonesChangedFn = void (*)(const std::string& ownerMod, uint32_t supportedZones);
void setModHooks(PreferredZoneFn prefFn, OwnerZonesChangedFn changedFn);

// ---- for the Cubays host tabs ----
bool setLight(const std::string& owner, const std::string& id, int32_t light);
struct TabInfo {
    std::string id, owner, title;   // title UTF-8
    int priority = 0;
    uint32_t zone = CU_ZONE_LOWER;
    uint32_t supportedZones = CU_ZONE_LOWER;
    bool canvas = false;            // can sit in the sub-tab strip
    bool native = false;            // registered in Cubase's tab bar right now
    int32_t light = 0;
    bool bound = false;             // the owning mod is loaded
};
std::vector<TabInfo> tabs(uint32_t zone = CU_ZONE_LOWER);          // mod tabs in `zone` (not host tabs)
std::shared_ptr<CanvasBinding> bindingOf(const std::string& id, uint32_t zone = 0);
// Pop a canvas tab out into Cubase's tab bar (true) or back into the strip.
bool setNative(const std::string& id, bool native);

// The class a canvas shows while its mod is not loaded ("<mod> is not loaded ..."); Inspector sections use it too.
CuCanvasClass placeholderClass(CanvasBinding* b);

} // namespace cucu::zone
