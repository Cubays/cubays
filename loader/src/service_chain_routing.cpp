// Core service "cubays.exp.chain": sends, outputs and their destinations (service_chain_internal.h). The values are the
// named ones Cubase's own scripting uses ("sends:slot1:outputBus" ..); a destination is a VstOpBus of the project's
// VSTBusCollection, and the ones that can be chosen are those of the menu Cubase opens for the value. Every address,
// offset and vtable slot comes from the symbol map (symbols.cpp, "cubays.exp.chain") and is checked in resolveRouting().
#include <algorithm>
#include <map>
#include <utility>
#include "cubase.h"
#include "hooks.h"
#include "kept_walk.h"
#include "log.h"
#include "modulated_setting.h"
#include "service_chain_internal.h"
#include "service_checks.h"
#include "service_plugins_internal.h"
#include "symbols.h"

namespace cucu::service::chain_internal {

namespace {

constexpr int32_t kMaxSends = 64;
constexpr int32_t kMaxMenuItems = 4096;
constexpr int     kMaxMenuDepth = 8;
constexpr int32_t kMaxChannels = 4096;
constexpr int32_t kMaxSideChains = 64;
constexpr int32_t kMaxDirectRoutings = 64;
constexpr size_t  kMaxSpeakers = 256;

using FindBusFn = void* (__fastcall*)(void* buses, int32_t bus);
using GoesToFn  = uint8_t (__fastcall*)(void* wire, void* op, int32_t bus);

struct Anchors {
    FindBusFn findBus = nullptr;
    GoesToFn  goesTo = nullptr;
    uintptr_t outputWires = 0;

    int32_t vsLookup, vsGetInt, vsSetInt, vsEdit, vsIsEditing, vsGetGain, vsSetGain, vsGetNorm, vsDbToPos, vsPosToDb;
    int32_t vsBusNumber = -1;   // of resolveSideChain
    int32_t vsFillMenu, vsBusType, vsMenuCount, vsMenuAt, vsItemTag, vsSubMenu, vsOperator, vsSideCount, vsSideAt;
    int32_t offController, offIValue, offVolumeMath, offMenu, offBuses, offBusName, offBusParent, offInputBus;
    int32_t offMenuItems, offItemIface, offItemFlags, flagEnabled, flagSeparator;
    int32_t vsInputs, vsOutputs, vsInputWires, vsOutputWires, vsPluginOp, vsSourceOp, vsByTag;
    int32_t offPatcher, offWantedIn, offWantedOut, offWire, offWireSpeaker, tagSideChain;
    int32_t typeGroup, typeOutput, typeFx, typeSideChain;
};
Anchors a{};

template <class R, class... A> R sub(void* obj, int32_t off, int32_t slot, A... args)
{
    return cb::vcall<R>(static_cast<char*>(obj) + off, slot, args...);
}

void* named(void* dev, const char* name, const char* cls)
{
    void* v = sub<void*>(dev, a.offController, a.vsLookup, name);
    return v && cb::isTypeOfCached(v, cls) ? v : nullptr;
}

} // namespace

void* sendValue(const Channel& ch, int32_t number, uint32_t part)
{
    const char* what = part == CU_CHAIN_DESTINATION ? "outputBus" : part == CU_CHAIN_LEVEL ? "volume" : part == CU_CHAIN_PRE ? "prePost" : "on";
    const char* cls = part == CU_CHAIN_DESTINATION ? "VSTBusValue" : part == CU_CHAIN_LEVEL ? "VSTVolumeValue" : "Binding::Value";
    return named(ch.dev, ("sends:slot" + std::to_string(number + 1) + ":" + what).c_str(), cls);
}

namespace {

void* outputValue(const Channel& ch) { return named(ch.dev, "outputBus", "VSTBusValue"); }

int32_t getInt(void* v) { return sub<int32_t>(v, a.offIValue, a.vsGetInt); }
bool    editing(void* v) { return v && cb::vcall<uint8_t>(v, a.vsIsEditing) != 0; }

void* busOf(void* busValue)
{
    const int32_t id = getInt(busValue);
    void* buses = id ? cb::at(busValue, a.offBuses) : nullptr;
    return buses ? a.findBus(buses, id) : nullptr;
}

std::string busName(void* bus)
{
    const auto& name = *reinterpret_cast<const std::u16string*>(static_cast<char*>(bus) + a.offBusName);
    return narrow(std::wstring(name.begin(), name.end()));
}

// A child bus shows as "<its name> - <the bus's>", as Cubase writes the value's text (0x2C299B0).
void* parentBus(void* bus)
{
    return cb::className(bus).find("VstOpChildBus") != std::string::npos ? cb::at(bus, a.offBusParent) : nullptr;
}

int32_t kindOf(void* bus)
{
    const int32_t t = cb::vcall<int32_t>(bus, a.vsBusType);
    return t == a.typeOutput ? CU_CHAIN_DEST_OUTPUT : t == a.typeGroup ? CU_CHAIN_DEST_GROUP : t == a.typeFx ? CU_CHAIN_DEST_FX
         : t == a.typeSideChain ? CU_CHAIN_DEST_SIDECHAIN : CU_CHAIN_DEST_OTHER;
}

template <class F> void eachChannel(F f)
{
    void* node = plugins_internal::activeMixerChannelsNode();
    const int32_t n = node ? std::min(cb::nodeChildCount(node), kMaxChannels) : 0;
    for (int32_t i = 0; i < n; ++i)
        if (void* c = cb::nodeChild(node, i); c && cb::isTypeOfCached(c, "VSTChannel")) f(c);
}

// The channels by the bus they take in.
std::map<void*, uint64_t> channelsByBus()
{
    static kept::List<std::pair<void*, uint64_t>> last;
    std::vector<std::pair<void*, uint64_t>> all;
    void* project = cb::activeRoot();
    if (!last.get(project, all)) {
        eachChannel([&](void* c) {
            uint64_t id = 0;
            if (void* bus = cb::at(c, a.offInputBus); bus && cb::deviceInstanceId(c, &id)) all.push_back({ bus, id });
        });
        last.put(project, all);
    }
    std::map<void*, uint64_t> m;
    for (const auto& [bus, id] : all) m[bus] = id;
    return m;
}

Dest destOf(void* bus, int32_t id, const std::map<void*, uint64_t>& channels)
{
    Dest d;
    if (!bus) return d;   // "No Bus", also for a bus that is gone
    d.kind = kindOf(bus);
    d.bus = id;
    d.name = busName(bus);
    void* parent = parentBus(bus);
    if (parent) d.name += " - " + busName(parent);
    if (auto it = channels.find(parent ? parent : bus); it != channels.end()) d.channel = it->second;
    return d;
}

Dest destOfValue(void* busValue)
{
    void* bus = busOf(busValue);
    return bus ? destOf(bus, getInt(busValue), channelsByBus()) : Dest{};
}

double dbOfPosition(void* volume, float position)
{
    return sub<float>(volume, a.offVolumeMath, a.vsPosToDb, position);
}

void edit(void* v, bool on) { sub<void>(v, a.offIValue, a.vsEdit, static_cast<uint8_t>(on)); }

void writeInt(void* v, int32_t to)
{
    edit(v, true);
    sub<void>(v, a.offIValue, a.vsSetInt, to);
    edit(v, false);
}

// { const int32_t* begin, *end }: an arrangement, also the ones a slot asks for.
std::vector<int32_t> speakers(void* arrangement)
{
    if (!arrangement) return {};
    const auto* begin = cb::at<const int32_t*>(arrangement, 0);
    const auto* end = cb::at<const int32_t*>(arrangement, sizeof(void*));
    if (!begin || end <= begin || static_cast<size_t>(end - begin) > kMaxSpeakers) return {};
    return { begin, end };
}

// The speakers of `plugin` that `speaker` of the patcher (or of the source) is wired to.
void wiresTo(void* op, int32_t slot, int32_t speaker, void* plugin, std::vector<int32_t>& out)
{
    void* list = cb::vcall<void*>(op, slot, static_cast<const int32_t*>(&speaker));
    void* head = list ? cb::at(list, 0) : nullptr;
    void* node = head ? cb::at(head, 0) : nullptr;
    for (size_t i = 0; node && node != head && i < kMaxSpeakers; ++i, node = cb::at(node, 0))
        if (a.goesTo(static_cast<char*>(node) + a.offWire, plugin, 0)) out.push_back(cb::at<int32_t>(node, a.offWireSpeaker));
}

} // namespace

void menuTags(void* menu, std::vector<int32_t>& tags, int depth)
{
    if (!menu || depth > kMaxMenuDepth) return;
    const int32_t n = std::min(sub<int32_t>(menu, a.offMenuItems, a.vsMenuCount), kMaxMenuItems);
    for (int32_t i = 0; i < n; ++i) {
        void* iface = sub<void*>(menu, a.offMenuItems, a.vsMenuAt, i);
        if (!iface) continue;
        char* item = static_cast<char*>(iface) - a.offItemIface;
        const auto flags = cb::at<uint32_t>(item, a.offItemFlags);
        if (void* m = cb::vcall<void*>(item, a.vsSubMenu)) menuTags(m, tags, depth + 1);
        else if ((flags & a.flagEnabled) && !(flags & a.flagSeparator)) tags.push_back(cb::vcall<int32_t>(iface, a.vsItemTag));
    }
}

bool resolveRouting(std::string& why)
{
    const char* syms[] = { "VSTBusCollection::find", "VstOpBus::type", "VSTBusValue::fillMenu", "UMenu::itemAt", "UMenu::asSubMenu",
                           "UCommandMenuItem::getTag", "APluginSlot::getOperator", "VstOpEffect::sideChainCount", "VstOpEffect::sideChainAt",
                           "VstOpWire::goesTo", "VstOperator::inputArrangement", "VstOperator::outputArrangement", "VstOpPatcher::inputWires",
                           "VstOpPatcher::outputWires", "VstOpPatcher::pluginOp", "VstOpPatcher::sourceOp" };
    std::string missingSyms;
    if (!sym::allResolved(syms, std::size(syms), missingSyms)) { why = "missing symbols: " + missingSyms; return false; }
    a.findBus = sym::fn<FindBusFn>(syms[0]);
    a.goesTo = sym::fn<GoesToFn>("VstOpWire::goesTo");
    a.outputWires = sym::get("VstOpPatcher::outputWires");

    const std::pair<const char*, int32_t*> offs[] = {
        { "IController.vslot.lookupValue", &a.vsLookup }, { "IValue.vslot.getInt", &a.vsGetInt }, { "IValue.vslot.setInt", &a.vsSetInt },
        { "IValue.vslot.edit", &a.vsEdit }, { "BindingValue.vslot.isEditing", &a.vsIsEditing },
        { "VSTVolumeValue.vslot.getGain", &a.vsGetGain }, { "VSTVolumeValue.vslot.setGain", &a.vsSetGain },
        { "VSTVolumeMath.vslot.dbToPosition", &a.vsDbToPos }, { "VSTVolumeMath.vslot.positionToDb", &a.vsPosToDb },
        { "VSTBusValue.vslot.fillMenu", &a.vsFillMenu }, { "VstOpBus.vslot.type", &a.vsBusType },
        { "UMenu.vslot.countItems", &a.vsMenuCount }, { "UMenu.vslot.itemAt", &a.vsMenuAt },
        { "UMenuItem.vslot.getTag", &a.vsItemTag }, { "UMenuItem.vslot.getSubMenu", &a.vsSubMenu },
        { "APluginSlot.vslot.getOperator", &a.vsOperator }, { "VstOpEffect.vslot.sideChainCount", &a.vsSideCount },
        { "VstOpEffect.vslot.sideChainAt", &a.vsSideAt },
        { "VstOperator.vslot.inputArrangement", &a.vsInputs }, { "VstOperator.vslot.outputArrangement", &a.vsOutputs },
        { "VstOpPatcher.vslot.inputWires", &a.vsInputWires }, { "VstOpPatcher.vslot.outputWires", &a.vsOutputWires },
        { "VstOpPatcher.vslot.pluginOp", &a.vsPluginOp }, { "VstOpPatcher.vslot.sourceOp", &a.vsSourceOp },
        { "PDeviceNode.vslot.getValueByTag", &a.vsByTag }, { "Effect.tag.sideChain", &a.tagSideChain },
        { "APluginSlot.patcher", &a.offPatcher }, { "APluginSlot.wantedInputs", &a.offWantedIn },
        { "APluginSlot.wantedOutputs", &a.offWantedOut }, { "WireNode.wire", &a.offWire }, { "WireNode.speaker", &a.offWireSpeaker },
        { "Channel.icontroller", &a.offController }, { "BindingValue.ivalue", &a.offIValue }, { "IValue.vslot.getNormalized", &a.vsGetNorm }, { "VSTVolumeValue.math", &a.offVolumeMath },
        { "VSTBusValue.menu", &a.offMenu }, { "VSTBusValue.buses", &a.offBuses },
        { "VstOpBus.name", &a.offBusName }, { "VstOpBus.parent", &a.offBusParent }, { "VSTChannel.inputBus", &a.offInputBus },
        { "UMenu.itemsSubobj", &a.offMenuItems }, { "UMenuItem.iface", &a.offItemIface }, { "UMenuItem.flags", &a.offItemFlags },
        { "UMenuItem.flag.enabled", &a.flagEnabled }, { "UMenuItem.flag.separator", &a.flagSeparator },
        { "VstOpBus.type.group", &a.typeGroup }, { "VstOpBus.type.output", &a.typeOutput }, { "VstOpBus.type.fx", &a.typeFx },
        { "VstOpBus.type.sideChain", &a.typeSideChain },
    };
    for (const auto& [name, dst] : offs)
        if (!requireOff(name, *dst, why)) return false;

    const char* bus = ".?AVVstOpBus@AudioEngine@Steinberg@@";
    const char* effect = ".?AVVstOpEffect@AudioEngine@Steinberg@@";
    const char* busValue = ".?AVVSTBusValue@Steinberg@@";
    const char* patcher = ".?AVVstOpPatcher@AudioEngine@Steinberg@@";
    return checkSlots({
        { patcher, 0, a.vsInputs, "VstOperator::inputArrangement" }, { patcher, 0, a.vsOutputs, "VstOperator::outputArrangement" },
        { patcher, 0, a.vsInputWires, "VstOpPatcher::inputWires" }, { patcher, 0, a.vsOutputWires, "VstOpPatcher::outputWires" },
        { patcher, 0, a.vsPluginOp, "VstOpPatcher::pluginOp" }, { patcher, 0, a.vsSourceOp, "VstOpPatcher::sourceOp" },
        { effect, 0, a.vsInputs, nullptr }, { effect, 0, a.vsOutputs, "VstOperator::outputArrangement" },
        { bus, 0, a.vsBusType, "VstOpBus::type" }, { effect, 0, a.vsSideCount, "VstOpEffect::sideChainCount" },
        { effect, 0, a.vsSideAt, "VstOpEffect::sideChainAt" },
        { ".?AVAPluginSlot@Steinberg@@", 0, a.vsOperator, "APluginSlot::getOperator" },
        { ".?AVASynthSlot@Steinberg@@", 0, a.vsOperator, "APluginSlot::getOperator" },
        { busValue, 0, a.vsFillMenu, "VSTBusValue::fillMenu" }, { busValue, 0, a.vsIsEditing, nullptr },
        { busValue, a.offIValue, a.vsGetInt, nullptr }, { busValue, a.offIValue, a.vsSetInt, nullptr }, { busValue, a.offIValue, a.vsEdit, nullptr },
        { ".?AVUMenu@Steinberg@@", a.offMenuItems, a.vsMenuCount, nullptr }, { ".?AVUMenu@Steinberg@@", a.offMenuItems, a.vsMenuAt, "UMenu::itemAt" },
        { ".?AVUMenu@Steinberg@@", 0, a.vsSubMenu, "UMenu::asSubMenu" }, { ".?AVUCommandMenuItem@Steinberg@@", 0, a.vsSubMenu, nullptr },
        { ".?AVUCommandMenuItem@Steinberg@@", a.offItemIface, a.vsItemTag, "UCommandMenuItem::getTag" },
    }, why);
}

int32_t sendCount(const Channel& ch)
{
    if (ch.midi) return 0;
    int32_t n = 0;
    while (n < kMaxSends && sendValue(ch, n, CU_CHAIN_DESTINATION)) ++n;
    return n;
}

bool hasOutput(const Channel& ch) { return !ch.midi && !cb::isTypeOfCached(ch.dev, "VSTOutputChannel") && outputValue(ch); }

double sendTopDb(const Channel& ch, int32_t number)
{
    void* v = sendValue(ch, number, CU_CHAIN_LEVEL);
    return v ? mixer::logic::topDb(dbOfPosition(v, 1.0f)) : 0;
}

void readSend(const Channel& ch, int32_t number, SendValues& out, std::string* levelText)
{
    if (void* v = sendValue(ch, number, CU_CHAIN_DESTINATION)) out.dest = destOfValue(v);
    if (void* v = sendValue(ch, number, CU_CHAIN_LEVEL)) {
        out.levelDb = mixer::logic::dbOfGain(cb::vcall<float>(v, a.vsGetGain));
        if (levelText) *levelText = cb::valueToString(v);
    }
    if (void* v = sendValue(ch, number, CU_CHAIN_PRE)) out.pre = getInt(v) != 0;
    if (void* v = sendValue(ch, number, CU_CHAIN_ON)) out.on = getInt(v) != 0;
}

Dest readOutput(const Channel& ch)
{
    void* v = outputValue(ch);
    return v ? destOfValue(v) : Dest{};
}

uint32_t sendBusy(const Channel& ch, int32_t number)
{
    uint32_t busy = 0;
    for (uint32_t part : { CU_CHAIN_DESTINATION, CU_CHAIN_LEVEL, CU_CHAIN_PRE, CU_CHAIN_ON })
        if (editing(sendValue(ch, number, part))) busy |= part;
    return busy;
}

bool outputBusy(const Channel& ch) { return editing(outputValue(ch)); }

void destinations(const Channel& ch, int32_t number, std::vector<Dest>& out)
{
    void* v = number < 0 ? outputValue(ch) : sendValue(ch, number, CU_CHAIN_DESTINATION);
    if (!v) return;
    cb::vcall<void>(v, a.vsFillMenu);
    void* menu = cb::at(v, a.offMenu);
    if (!menu || !cb::guard(menu, "UMenu")) return;
    std::vector<int32_t> tags;
    menuTags(menu, tags);
    const auto channels = channelsByBus();
    void* buses = cb::at(v, a.offBuses);
    for (int32_t tag : tags) {
        void* bus = tag && buses ? a.findBus(buses, tag) : nullptr;
        if (!tag || bus) out.push_back(destOf(bus, tag, channels));
    }
}

namespace {

std::vector<void*> sideBuses(void* slot)
{
    std::vector<void*> buses;
    void* op = cb::vcall<void*>(slot, a.vsOperator);
    if (!op || cb::className(op).find("VstOpEffect") == std::string::npos) return buses;
    const int32_t n = std::min(cb::vcall<int32_t>(op, a.vsSideCount), kMaxSideChains);
    for (int32_t i = 0; i < n; ++i)
        if (void* bus = cb::vcall<void*>(op, a.vsSideAt, i)) buses.push_back(bus);
    return buses;
}

// f(channel, number as in CuChainSource, input, the send or null) for everything that goes into one of `buses`.
template <class F> void eachSource(const std::vector<void*>& buses, F f)
{
    if (buses.empty()) return;
    eachChannel([&](void* c) {
        Channel ch;
        ch.dev = c;
        auto look = [&](void* v, int32_t number) {
            const auto at = v ? std::find(buses.begin(), buses.end(), busOf(v)) : buses.end();
            if (at != buses.end()) f(ch, number, static_cast<int32_t>(at - buses.begin()));
            return v != nullptr;
        };
        look(outputValue(ch), -1);
        for (int32_t i = 0; i < kMaxSends && look(sendValue(ch, i, CU_CHAIN_DESTINATION), i); ++i) {}
        for (int32_t i = 0; i < kMaxDirectRoutings; ++i)
            if (!look(named(c, ("directRouting:slot" + std::to_string(i + 1) + ":outputBus").c_str(), "VSTBusValue"), chain::logic::numberOfDirect(i))) break;
    });
}

void* sideValue(void* slot)
{
    void* dev = cb::slotDevice(slot);
    void* v = dev ? cb::vcall<void*>(dev, a.vsByTag, a.tagSideChain) : nullptr;
    return v && cb::isTypeOfCached(v, "Binding::Value") ? v : nullptr;
}

} // namespace

bool sideChained(void* slot)
{
    bool found = false;
    eachSource(sideBuses(slot), [&](const Channel&, int32_t, int32_t) { found = true; });
    return found;
}

bool sideChainOn(void* slot) { return sideSwitch(slot) == 1; }

bool resolveSideChain(std::string& why)
{
    return requireOff("VstOpBus.vslot.number", a.vsBusNumber, why) &&
           checkSlots({ { ".?AVVstOpBus@AudioEngine@Steinberg@@", 0, a.vsBusNumber, "VstOpBus::number" } }, why);
}

void sideInputs(void* slot, std::vector<Dest>& out)
{
    for (void* bus : sideBuses(slot)) out.push_back(destOf(bus, cb::vcall<int32_t>(bus, a.vsBusNumber), {}));
}

void sideSources(void* slot, std::vector<Source>& out)
{
    eachSource(sideBuses(slot), [&](const Channel& ch, int32_t number, int32_t input) {
        Source s{ 0, number, input, true };
        cb::deviceInstanceId(ch.dev, &s.channel);
        if (void* v = number >= 0 ? sendValue(ch, number, CU_CHAIN_ON) : nullptr) s.on = getInt(v) != 0;
        out.push_back(s);
    });
}

int32_t sideSwitch(void* slot)
{
    void* v = sideBuses(slot).empty() ? nullptr : sideValue(slot);   // Cubase gives every plug-in the value, and an input also while it is off
    return v ? getInt(v) != 0 : -1;
}

bool rerouted(void* slot)
{
    if (!speakers(static_cast<char*>(slot) + a.offWantedIn).empty() || !speakers(static_cast<char*>(slot) + a.offWantedOut).empty()) return true;
    void* patcher = cb::at(slot, a.offPatcher);
    if (!patcher || cb::className(patcher).find("VstOpPatcher") == std::string::npos) return false;
    void* plugin = cb::vcall<void*>(patcher, a.vsPluginOp);
    void* source = cb::vcall<void*>(patcher, a.vsSourceOp);   // null for an instrument: it has no pins to connect
    // Only an operator with a patcher's list of wires has them in this vtable slot.
    if (!plugin || !source || cb::at<uintptr_t*>(source, 0)[a.vsOutputWires] != a.outputWires) return false;

    std::vector<int32_t> ends;
    chain::logic::Side in{ speakers(cb::vcall<void*>(source, a.vsOutputs, 0)), speakers(cb::vcall<void*>(plugin, a.vsInputs, 0)), {} };
    for (int32_t s : in.from) {
        ends.clear();
        wiresTo(source, a.vsOutputWires, s, plugin, ends);
        for (int32_t e : ends) in.wires.push_back({ s, e });
    }
    chain::logic::Side out{ speakers(cb::vcall<void*>(plugin, a.vsOutputs, 0)), speakers(cb::vcall<void*>(patcher, a.vsInputs, 0)), {} };
    for (int32_t s : out.to) {
        ends.clear();
        wiresTo(patcher, a.vsInputWires, s, plugin, ends);
        for (int32_t e : ends) out.wires.push_back({ e, s });
    }
    return chain::logic::rewired(in) || chain::logic::rewired(out);
}

// ---- writes ----
void writeSend(const Channel& ch, int32_t number, uint32_t part, const SendValues& to)
{
    void* v = sendValue(ch, number, part);
    if (!v) return;
    if (part != CU_CHAIN_LEVEL) {
        writeInt(v, part == CU_CHAIN_DESTINATION ? to.dest.bus : part == CU_CHAIN_PRE ? to.pre : to.on);
        return;
    }
    double db = to.levelDb;
    if (db > CU_CHAIN_SILENCE_DB && db < -90)   // as for a channel's volume
        db = mixer::logic::aimAt(db, dbOfPosition(v, sub<float>(v, a.offVolumeMath, a.vsDbToPos, static_cast<float>(db))));
    edit(v, true);
    cb::vcall<void>(v, a.vsSetGain, static_cast<float>(mixer::logic::gainOfDb(db)));
    const double setting = sub<float>(v, a.offIValue, a.vsGetNorm);
    edit(v, false);
    modulated_setting::written(v, setting);
}

void writeSideSwitch(void* slot, bool on)
{
    if (void* v = sideValue(slot)) writeInt(v, on);
}

void writeOutput(const Channel& ch, const Dest& to)
{
    if (void* v = outputValue(ch)) writeInt(v, to.bus);
}

} // namespace cucu::service::chain_internal
