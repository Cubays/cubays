// The channel strip, the EQ and the Pre section of a mixer channel (service_channel_parts.h). The EQ is what the strip's slot of
// the kind "Channel EQ" holds; the Pre section is a device of the channel itself, found through one of its values' names.
#include <algorithm>
#include <utility>
#include "cubase.h"
#include "log.h"
#include "service_chain_internal.h"
#include "service_channel_parts.h"
#include "service_checks.h"
#include "symbols.h"

namespace cucu::service::channel_parts {

namespace {

constexpr int32_t kMaxSlots = 32;
constexpr int     kMaxParents = 4;

using SlotKindFn = int32_t (__fastcall*)(void* slot);

struct {
    bool       checked = false, ok = false;
    std::string why;
    SlotKindFn slotKind = nullptr;
    int32_t    offStrips = 0, offController = 0, offOwner = 0, vsLookup = 0, vsParent = 0;
    int32_t    kinds[6]{};    // Cubase's numbers, in the order of kPlaces
} a;

constexpr int32_t kPlaces[6] = { CU_CHAIN_STRIP_GATE, CU_CHAIN_STRIP_COMPRESSOR, CU_CHAIN_STRIP_EQ,
                                 CU_CHAIN_STRIP_TOOLS, CU_CHAIN_STRIP_SATURATOR, CU_CHAIN_STRIP_LIMITER };

void* lookup(void* node, const char* name)
{
    void* v = cb::vcall<void*>(static_cast<char*>(node) + a.offController, a.vsLookup, name);
    return v && cb::isTypeOfCached(v, "Binding::Value") ? v : nullptr;
}

void* parentOf(void* node) { return cb::vcall<void*>(node, a.vsParent); }

void* folderOf(void* channel)
{
    void* folder = a.ok && channel && cb::isTypeOfCached(channel, "VSTChannel") ? cb::at(channel, a.offStrips) : nullptr;
    return folder && cb::guard(folder, "ASlotFolder") ? folder : nullptr;
}

bool check(std::string& why)
{
    const char* syms[] = { "APluginSlot::slotKind", "VSTChannel::lookupValue", "VstCtrlEQ::lookupValue", "VstCtrlInputFilter::lookupValue" };
    std::string missing;
    if (!sym::allResolved(syms, std::size(syms), missing)) { why = "missing symbols: " + missing; return false; }
    a.slotKind = sym::fn<SlotKindFn>(syms[0]);
    const std::pair<const char*, int32_t*> offs[] = {
        { "VSTChannel.strips", &a.offStrips }, { "Channel.icontroller", &a.offController }, { "BindingValue.owner", &a.offOwner },
        { "IController.vslot.lookupValue", &a.vsLookup }, { "FNode.vslot.getParent", &a.vsParent },
        { "SlotKind.gate", &a.kinds[0] }, { "SlotKind.compressor", &a.kinds[1] }, { "SlotKind.eq", &a.kinds[2] },
        { "SlotKind.tools", &a.kinds[3] }, { "SlotKind.saturator", &a.kinds[4] }, { "SlotKind.limiter", &a.kinds[5] },
    };
    for (const auto& [name, dst] : offs)
        if (!requireOff(name, *dst, why)) return false;
    return chain_internal::checkSlots({
        { ".?AVVSTChannel@Steinberg@@", a.offController, a.vsLookup, syms[1] },
        { ".?AVVstCtrlEQ@Steinberg@@", a.offController, a.vsLookup, syms[2] },
        { ".?AVVstCtrlInputFilter@Steinberg@@", a.offController, a.vsLookup, syms[3] },
        { ".?AVVstCtrlEQ@Steinberg@@", 0, a.vsParent, nullptr }, { ".?AVVstCtrlInputFilter@Steinberg@@", 0, a.vsParent, nullptr },
    }, why);
}

} // namespace

bool resolve(std::string& why)
{
    if (!a.checked) {
        a.checked = true;
        a.ok = check(a.why);
        if (!a.ok) CU_LOGW("services: no channel strip, EQ and Pre section: %s", a.why.c_str());
    }
    if (!a.ok) why = a.why;
    return a.ok;
}

std::vector<void*> stripSlots(void* channel)
{
    std::vector<void*> out;
    void* folder = folderOf(channel);
    const int32_t n = folder ? std::min(cb::nodeChildCount(folder), kMaxSlots) : 0;
    for (int32_t i = 0; i < n; ++i)
        if (void* s = cb::nodeChild(folder, i); s && cb::isTypeOfCached(s, "APluginSlot")) out.push_back(s);
    return out;
}

int32_t placeOf(void* stripSlot)
{
    const int32_t* found = std::find(std::begin(a.kinds), std::end(a.kinds), a.slotKind(stripSlot));
    return found == std::end(a.kinds) ? 0 : kPlaces[found - a.kinds];
}

int32_t cubaseKind(int32_t place)
{
    const int32_t* found = std::find(std::begin(kPlaces), std::end(kPlaces), place);
    return a.ok && found != std::end(kPlaces) ? a.kinds[found - kPlaces] : -1;
}

void* preSection(void* channel)
{
    void* v = a.ok && channel && cb::isTypeOfCached(channel, "VSTChannel") ? lookup(channel, "inputFilter:active") : nullptr;
    void* dev = v ? cb::at(v, a.offOwner) : nullptr;
    return dev && cb::isTypeOfCached(dev, "VstCtrlInputFilter") ? dev : nullptr;
}

int kindOf(void* device, void** channel)
{
    if (channel) *channel = nullptr;
    if (!a.ok || !device || !cb::isTypeOfCached(device, "VstCtrlEffect")) return CU_PDEV_NONE;
    void* parent = parentOf(device);
    int kind = CU_PDEV_NONE;
    void* ch = nullptr;
    if (cb::isTypeOfCached(device, "VstCtrlInputFilter")) {
        ch = parent;
        for (int i = 0; ch && i < kMaxParents && !cb::isTypeOfCached(ch, "VSTChannel"); ++i) ch = parentOf(ch);
        if (ch && preSection(ch) == device) kind = CU_PDEV_CHANNEL_PRE;
    } else if (parent && cb::isTypeOfCached(parent, "APluginSlot")) {
        void* folder = parentOf(parent);
        ch = folder ? parentOf(folder) : nullptr;
        if (ch && folderOf(ch) == folder) kind = cb::isTypeOfCached(device, "VstCtrlEQ") ? CU_PDEV_CHANNEL_EQ : CU_PDEV_CHANNEL_STRIP;
        else if (ch && cb::isTypeOfCached(ch, "VSTChannel")) {
            const std::vector<void*> slots = cb::modulatorSlots(ch);
            if (std::find(slots.begin(), slots.end(), parent) != slots.end()) kind = CU_PDEV_MODULATOR;
        }
    }
    if (channel && kind != CU_PDEV_NONE) *channel = ch;
    return kind;
}

void* namedValue(void* device, const char* name)
{
    const bool named = a.ok && (cb::isTypeOfCached(device, "VstCtrlEQ") || cb::isTypeOfCached(device, "VstCtrlInputFilter"));
    return named ? lookup(device, name) : nullptr;
}

} // namespace cucu::service::channel_parts
