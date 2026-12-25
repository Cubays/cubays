// Core service "cubays.exp.chain": the places of a channel's strip, the modules that fit them, and the bypass of what a slot
// holds (service_chain_internal.h). The modules are in Cubase's registry of components only: its Plug-in Manager leaves
// them out of the lists service_chain_plugins.cpp reads.
#include <climits>
#include <cstddef>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#include "cubase.h"
#include "hooks.h"
#include "log.h"
#include "service_chain_internal.h"
#include "service_channel_parts.h"
#include "service_checks.h"
#include "symbols.h"

namespace cucu::service::chain_internal {

namespace {

constexpr uint32_t kMaxComponents = 20000;
constexpr const char* kPlugins = "Audio Module Class";   // the VST3 SDK's name of the component type (kVstAudioEffectClass)

using AtFn   = void*   (__fastcall*)(void* registry, const char* type, uint32_t position);
using FindFn = void*   (__fastcall*)(void* registry, const void* fuid, const char* type);
using FitsFn = uint8_t (__fastcall*)(const void* fuid, int32_t slotKind);

struct {
    bool    ok = false;
    AtFn    at = nullptr;
    FindFn  find = nullptr;
    FitsFn  fits = nullptr;
    void**  registry = nullptr;
    int32_t vsName = 0, vsClassId = 0, vsVendor = 0, vsCategories = 0, vsGetInt = 0, vsSetInt = 0, vsEdit = 0;
    int32_t offIface = 0, offFuidBytes = 0, offIValue = 0;
} a;

struct Text { const wchar_t* begin; size_t size; };

std::wstring textOf(void* iface, int32_t slot)
{
    Text memory{};
    const Text* t = cb::vcall<const Text*>(iface, slot, &memory);
    return t && t->begin && t->size < INT_MAX ? std::wstring(t->begin, t->size) : std::wstring();
}

constexpr int32_t kPlaces[] = { CU_CHAIN_STRIP_GATE, CU_CHAIN_STRIP_COMPRESSOR, CU_CHAIN_STRIP_TOOLS, CU_CHAIN_STRIP_SATURATOR,
                                CU_CHAIN_STRIP_LIMITER };

// The component is a module of the place (0: of any one). Cubase's own test answers no for one that is switched off.
bool describe(void* component, int32_t place, Plugin& p)
{
    if (!component) return false;
    void* iface = static_cast<char*>(component) + a.offIface;
    const void* fuid = cb::vcall<const void*>(iface, a.vsClassId);
    if (!fuid) return false;
    bool fits = false;
    for (int32_t k : kPlaces)
        fits = fits || ((!place || k == place) && a.fits(fuid, channel_parts::cubaseKind(k)));
    if (!fits || !hooks::safeCopy(static_cast<const char*>(fuid) + a.offFuidBytes, p.id.data(), p.id.size())) return false;
    p.kind = CU_CHAIN_EFFECT;
    p.limit = INT_MAX;
    p.name = textOf(iface, a.vsName);
    p.maker = textOf(iface, a.vsVendor);
    p.category = narrow(textOf(iface, a.vsCategories));
    return true;
}

void* bypassValue(const Channel& ch)   // of the Pre section
{
    void* pre = deviceOf(ch, CU_CHAIN_PRE_SECTION);
    return pre ? channel_parts::namedValue(pre, "bypass") : nullptr;
}

} // namespace

bool resolveStrip(std::string& why)
{
    if (!channel_parts::resolve(why)) return false;
    const char* syms[] = { "ComponentRegistry::at", "ComponentRegistry::find", "PluginKind::fits", "gComponentRegistry" };
    std::string missing;
    if (!sym::allResolved(syms, std::size(syms), missing)) { why = "missing symbols: " + missing; return false; }
    a.at = sym::fn<AtFn>(syms[0]);
    a.find = sym::fn<FindFn>(syms[1]);
    a.fits = sym::fn<FitsFn>(syms[2]);
    a.registry = reinterpret_cast<void**>(sym::get(syms[3]));
    const std::pair<const char*, int32_t*> offs[] = {
        { "PluginComponent.vslot.name", &a.vsName }, { "PluginComponent.vslot.classId", &a.vsClassId },
        { "PluginComponent.vslot.vendor", &a.vsVendor }, { "PluginComponent.vslot.subCategories", &a.vsCategories },
        { "PluginComponent.iface", &a.offIface }, { "FUID.bytes", &a.offFuidBytes },
        { "BindingValue.ivalue", &a.offIValue }, { "IValue.vslot.getInt", &a.vsGetInt }, { "IValue.vslot.setInt", &a.vsSetInt },
        { "IValue.vslot.edit", &a.vsEdit },
    };
    for (const auto& [name, dst] : offs)
        if (!requireOff(name, *dst, why, /*allowZero=*/dst == &a.vsName)) return false;
    a.ok = true;
    return true;
}

void* stripSlotOf(const Channel& ch, int32_t place)
{
    if (!a.ok) return nullptr;
    for (void* s : channel_parts::stripSlots(ch.dev))
        if (channel_parts::placeOf(s) == place) return s;
    return nullptr;
}

void* deviceOf(const Channel& ch, int32_t number)
{
    if (number == CU_CHAIN_PRE_SECTION) return ch.midi || !a.ok ? nullptr : channel_parts::preSection(ch.dev);
    void* slot = slotOf(ch, number);
    return slot ? cb::slotDevice(slot) : nullptr;
}

void modules(int32_t place, std::vector<Plugin>& out)
{
    void* registry = a.ok ? *a.registry : nullptr;
    for (uint32_t i = 0; registry && i < kMaxComponents; ++i) {
        void* component = a.at(registry, kPlugins, i);
        if (!component) break;
        Plugin p;
        if (describe(component, place, p)) out.push_back(std::move(p));
    }
}

bool installedModule(const ClassId& id, int32_t place, Plugin& out)
{
    void* registry = a.ok ? *a.registry : nullptr;
    std::vector<uint64_t> fuid((a.offFuidBytes + id.size() + 7) / 8);   // a FUID of which Cubase only reads the bytes here
    std::memcpy(reinterpret_cast<char*>(fuid.data()) + a.offFuidBytes, id.data(), id.size());
    return registry && describe(a.find(registry, fuid.data(), nullptr), place, out);
}

int32_t bypassed(const Channel& ch, int32_t number)
{
    if (number != CU_CHAIN_PRE_SECTION) {
        void* slot = slotOf(ch, number);
        return slot ? cb::slotBypassed(slot) : -1;
    }
    void* v = bypassValue(ch);
    return v ? cb::vcall<int32_t>(static_cast<char*>(v) + a.offIValue, a.vsGetInt) != 0 : -1;
}

void writeBypass(const Channel& ch, int32_t number, bool on)
{
    if (number != CU_CHAIN_PRE_SECTION) {
        if (void* slot = slotOf(ch, number)) cb::slotSetBypassed(slot, on);
        return;
    }
    if (void* value = bypassValue(ch)) {
        char* v = static_cast<char*>(value) + a.offIValue;
        cb::vcall<void>(v, a.vsEdit, static_cast<uint8_t>(1));
        cb::vcall<void>(v, a.vsSetInt, static_cast<int32_t>(on));
        cb::vcall<void>(v, a.vsEdit, static_cast<uint8_t>(0));
    }
}

} // namespace cucu::service::chain_internal
