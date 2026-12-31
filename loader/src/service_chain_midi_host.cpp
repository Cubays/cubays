// Core service "cubays.exp.chain": the output port and the channel of a MIDI track's channel (service_chain_internal.h). Both
// are values of it, written as the Inspector's fields do; an instrument track's channel hands them on to a MIDI channel of its own.
#include <algorithm>
#include <string>
#include <utility>
#include <vector>
#include "cubase.h"
#include "service_chain_internal.h"
#include "service_checks.h"
#include "service_mixer_internal.h"
#include "symbols.h"

namespace cucu::service::chain_internal {

namespace {

using FindPortFn = void* (__fastcall*)(void* registry, int32_t id);
using StringFn   = void* (__fastcall*)(void* fstring);

struct {
    FindPortFn findPort = nullptr;
    StringFn   makeString = nullptr, endString = nullptr;
    void**     ports = nullptr;
    void**     mouse = nullptr;
    int32_t    vsByTag = 0, vsTarget = 0, vsRebuild = 0, vsPortName = 0, vsGetInt = 0, vsSetInt = 0, vsEdit = 0, vsModifierMode = 0;
    int32_t    offIValue = 0, offMenu = 0, offMouseIface = 0, sizeString = 0, tagChannel = 0, tagOutput = 0;
} a;

void* valueOf(const Channel& ch, int32_t tag)
{
    void* v = cb::vcall<void*>(ch.dev, a.vsByTag, tag);
    return v && cb::isTypeOfCached(v, "Binding::Value") ? v : nullptr;
}

// The value behind the output's: it has the list.
void* portValue(const Channel& ch)
{
    void* proxy = valueOf(ch, a.tagOutput);
    void* v = proxy && cb::className(proxy) == "ValueProxy" ? cb::vcall<void*>(proxy, a.vsTarget) : nullptr;
    return v && cb::className(v) == "PPortValue" ? v : nullptr;
}

int32_t readInt(void* value) { return cb::vcall<int32_t>(static_cast<char*>(value) + a.offIValue, a.vsGetInt); }

void writeInt(void* value, int32_t to)
{
    char* v = static_cast<char*>(value) + a.offIValue;
    cb::vcall<void>(v, a.vsEdit, static_cast<uint8_t>(1));
    cb::vcall<void>(v, a.vsSetInt, to);
    cb::vcall<void>(v, a.vsEdit, static_cast<uint8_t>(0));
}

chain::logic::Port portWith(int32_t id)
{
    void* port = id && *a.ports ? a.findPort(*a.ports, id) : nullptr;
    if (!port || !cb::isTypeOfCached(port, "PPort")) return {};
    std::vector<void*> name(static_cast<size_t>(a.sizeString) / sizeof(void*) + 1);
    a.makeString(name.data());
    cb::vcall<void>(port, a.vsPortName, static_cast<void*>(name.data()));
    chain::logic::Port p{ static_cast<uint32_t>(id), cb::fstringText(name.data()) };
    a.endString(name.data());
    return p;
}

} // namespace

bool resolveMidiOut(std::string& why)
{
    const char* syms[] = { "PortRegistry::find", "gPortRegistry", "gMouseTool", "PMidiChannel::valueByTag", "VstInstrumentChannel::valueByTag", "PPortValue::rebuildMenu", "PPort::name",
                           "ValueProxy::target", "FString::ctor", "FString::dtor" };
    std::string missing;
    if (!sym::allResolved(syms, std::size(syms), missing)) { why = "missing symbols: " + missing; return false; }
    a.findPort = sym::fn<FindPortFn>("PortRegistry::find");
    a.makeString = sym::fn<StringFn>("FString::ctor");
    a.endString = sym::fn<StringFn>("FString::dtor");
    a.ports = reinterpret_cast<void**>(sym::get("gPortRegistry"));
    a.mouse = reinterpret_cast<void**>(sym::get("gMouseTool"));
    const std::pair<const char*, int32_t*> offs[] = {
        { "PDeviceNode.vslot.getValueByTag", &a.vsByTag }, { "ValueProxy.vslot.target", &a.vsTarget }, { "PPortValue.vslot.rebuildMenu", &a.vsRebuild },
        { "PPort.vslot.name", &a.vsPortName }, { "IValue.vslot.getInt", &a.vsGetInt }, { "IValue.vslot.setInt", &a.vsSetInt }, { "IValue.vslot.edit", &a.vsEdit },
        { "MouseTool.vslot.modifierMode", &a.vsModifierMode }, { "MouseTool.iface", &a.offMouseIface }, { "FString.size", &a.sizeString }, { "BindingValue.ivalue", &a.offIValue },
        { "PPortValue.menu", &a.offMenu }, { "PMidiChannel.tag.channel", &a.tagChannel }, { "PMidiChannel.tag.output", &a.tagOutput },
    };
    for (const auto& [name, dst] : offs)
        if (!requireOff(name, *dst, why)) return false;
    const char* proxy = ".?AVValueProxy@Binding@Steinberg@@";
    return checkSlots({
        { ".?AVPMidiChannel@Steinberg@@", 0, a.vsByTag, "PMidiChannel::valueByTag" }, { ".?AVVstInstrumentChannel@Steinberg@@", 0, a.vsByTag, "VstInstrumentChannel::valueByTag" },
        { proxy, 0, a.vsTarget, "ValueProxy::target" }, { proxy, a.offIValue, a.vsGetInt, nullptr }, { proxy, a.offIValue, a.vsSetInt, nullptr }, { proxy, a.offIValue, a.vsEdit, nullptr },
        { ".?AVPPortValue@Steinberg@@", 0, a.vsRebuild, "PPortValue::rebuildMenu" }, { ".?AVPPort@Steinberg@@", 0, a.vsPortName, "PPort::name" },
    }, why);
}

// Drum and Sampler tracks have a class of their own, and are left out.
bool playsMidi(const Channel& ch) { return ch.dev && (cb::className(ch.dev) == "PMidiChannel" || playsItsInstrument(ch)); }
bool playsItsInstrument(const Channel& ch) { return cb::className(ch.dev) == "VstInstrumentChannel"; }

bool readMidiOut(const Channel& ch, int32_t& channel, chain::logic::Port& port)
{
    void* c = valueOf(ch, a.tagChannel);
    void* p = valueOf(ch, a.tagOutput);
    if (!c || !p) return false;
    channel = readInt(c);
    port = portWith(readInt(p));
    return true;
}

bool midiPorts(const Channel& ch, std::vector<chain::logic::Port>& out)
{
    void* v = portValue(ch);
    if (!v) return false;
    cb::vcall<void>(v, a.vsRebuild);
    void* menu = cb::at(v, a.offMenu);
    if (!menu || !cb::guard(menu, "UMenu")) return false;
    std::vector<int32_t> tags;
    menuTags(menu, tags);
    for (int32_t tag : tags)
        if (chain::logic::Port p = portWith(tag); !tag || p.id) out.push_back(std::move(p));
    return true;
}

bool writesToAllSelected()
{
    void* tool = *a.mouse;
    return tool && cb::vcall<int32_t>(static_cast<char*>(tool) + a.offMouseIface, a.vsModifierMode) == 3;
}

void writeMidiChannel(const Channel& ch, int32_t channel) { if (void* v = valueOf(ch, a.tagChannel)) writeInt(v, channel); }
void writeMidiPort(const Channel& ch, uint32_t id) { if (void* v = valueOf(ch, a.tagOutput)) writeInt(v, static_cast<int32_t>(id)); }

} // namespace cucu::service::chain_internal
