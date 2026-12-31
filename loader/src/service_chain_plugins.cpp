// Core service "cubays.exp.chain": the installed plug-ins, the slots of a channel, Cubase's own loading, what hangs on a
// plug-in, and the MixConsole History (service_chain_internal.h). Every address, offset and vtable slot comes from the
// symbol map (symbols.cpp, "cubays.exp.chain") and is checked in resolvePlugins().
#include <algorithm>
#include <cstring>
#include <utility>
#include "cubase.h"
#include "hooks.h"
#include "log.h"
#include "model.h"
#include "qc.h"
#include "service_chain_internal.h"
#include "service_channel_parts.h"
#include "service_checks.h"
#include "service_plugins_internal.h"
#include "service_plugins_logic.h"
#include "symbols.h"

namespace cucu::service::chain_internal {

namespace {

constexpr int32_t kMaxPlugins = 20000;
constexpr int32_t kMaxLanes = 20000;
constexpr int32_t kMaxOutputs = 256;
constexpr int     kTrackQuickControls = 8;
constexpr int32_t kEffects = 0, kInstruments = 1, kModulators = 2;   // PluginManager's own numbers of the kinds
constexpr int32_t kKinds[] = { CU_CHAIN_EFFECT, CU_CHAIN_INSTRUMENT, CU_CHAIN_MODULATOR };

using ManagerFn    = void*   (__fastcall*)();
using RecordingFn  = uint8_t (__fastcall*)();
using OutChannelFn = void*   (__fastcall*)(void* synthSlot, int32_t index);
using HistoryFn    = void*   (__fastcall*)(void* root);
using DisabledFn   = uint8_t (__fastcall*)(void* trackEvent);
using JoinFn       = void (__fastcall*)(void* unused, void* mixerChannel);
using ProjectFn    = void*   (__fastcall*)(void* tracker);

struct Anchors {
    ManagerFn    manager = nullptr, components = nullptr, tracker = nullptr;
    RecordingFn  recording = nullptr;
    OutChannelFn outputChannel = nullptr;
    HistoryFn    history = nullptr;
    DisabledFn   trackDisabled = nullptr;
    JoinFn       joinLayers = nullptr;
    ProjectFn    projectData = nullptr;
    uintptr_t    fuidVtable = 0, historyVtable = 0;

    int32_t vsCount, vsFind, vsAt;
    int32_t vsName, vsVendor, vsCategories, vsClassId, vsActive, vsUseCount, vsAtLimit, vsLimit;
    int32_t vsSetFx, vsListCount, vsListAt, vsLookup, vsGetInt, vsTopAction, vsTopRedo, vsTransport, vsRecording;
    int32_t offComponent, offComponentIface;
    int32_t offFuidBytes, offActivate, offOpenEditor, offDontAsk, offDefaultPreset, offLastField;
    int32_t vsSlotDeactivated, flagDeactivated, flagConstrained, flagUnloaded;
    int32_t offSlotFlags, flagMissing, offAudioUnit, offOutBegin, offOutEnd;
    int32_t offController, offIValue, offAutomationNode, offTrack, offListNode, offValueOwner, offActionTitle, offCallDepth;
    int32_t offQueueBegin, offQueueEnd, offPending, offChanges, vsChangeCount;
};
Anchors a{};

std::wstring wide(const char16_t* s) { return s ? std::wstring(reinterpret_cast<const wchar_t*>(s)) : std::wstring(); }

int32_t cubaseKind(int32_t kind) { return kind == CU_CHAIN_INSTRUMENT ? kInstruments : kind == CU_CHAIN_MODULATOR ? kModulators : kEffects; }

// Cubase's own test for a slot's menu (0x1CB3880): the plug-in's categories begin with the kind.
bool ofKind(const std::string& category, int32_t kind)
{
    const std::string head = kind == CU_CHAIN_INSTRUMENT ? "Instrument" : kind == CU_CHAIN_MODULATOR ? "Modulator" : "Fx";
    return category.compare(0, head.size(), head) == 0;
}

bool describe(void* info, int32_t kind, Plugin& p)
{
    if (!info) return false;
    p.kind = kind;
    p.category = cb::fstringText(cb::vcall<void*>(info, a.vsCategories));
    if (!ofKind(p.category, kind)) return false;
    const void* fuid = cb::vcall<void*>(info, a.vsClassId);
    if (!fuid || !hooks::safeCopy(static_cast<const char*>(fuid) + a.offFuidBytes, p.id.data(), p.id.size())) return false;
    p.off = !cb::vcall<uint8_t>(info, a.vsActive);
    p.inUse = cb::vcall<int32_t>(info, a.vsUseCount);
    void* component = cb::at(info, a.offComponent);
    if (!component) return false;
    p.limit = cb::vcall<int32_t>(static_cast<char*>(component) + a.offComponentIface, a.vsLimit);   // what setFx compares inUse with
    p.name = wide(cb::vcall<const char16_t*>(info, a.vsName));
    p.maker = wide(cb::vcall<const char16_t*>(info, a.vsVendor));
    return true;
}

// A Steinberg::FUID, and the parameters of setFx that begin with one. All null but what is set here.
struct Fuid {
    std::vector<uint64_t> words;
    Fuid(size_t bytes, const ClassId* id) : words((bytes + 7) / 8)
    {
        words[0] = a.fuidVtable;
        if (id) std::memcpy(data() + a.offFuidBytes, id->data(), id->size());
    }
    char* data() { return reinterpret_cast<char*>(words.data()); }
};

int32_t namedInt(void* dev, const char* name)
{
    void* v = cb::vcall<void*>(static_cast<char*>(dev) + a.offController, a.vsLookup, name);
    return v && cb::isTypeOfCached(v, "Binding::Value")
        ? cb::vcall<int32_t>(static_cast<char*>(v) + a.offIValue, a.vsGetInt) : 0;
}

// The channel's track, in sight or not; an input or output channel has one too.
void* trackEventOf(const Channel& ch)
{
    if (void* ev = ch.track ? model::resolveTrackEvent(ch.track) : nullptr) return ev;
    std::vector<cb::ListedTrack> walk;
    if (model::everyTrack(walk))
        for (const auto& e : walk)
            if (cb::trackDeviceNode(e.track) == ch.dev) return e.trackEvent;
    return nullptr;
}

// A curve with points on a parameter of `dev`: the lanes of the channel's track, each with a track of its own that holds
// the device (or a unit of it) as a track holds its channel.
bool automated(const Channel& ch, void* dev)
{
    void* ev = trackEventOf(ch);
    void* node = ev ? cb::at(ev, a.offAutomationNode) : nullptr;
    if (!node || !cb::guard(node, "MAutomationNode")) return false;
    const int32_t n = std::min(cb::vcall<int32_t>(node, a.vsListCount), kMaxLanes);
    for (int32_t i = 0; i < n; ++i) {
        void* lane = cb::vcall<void*>(node, a.vsListAt, i);
        if (!lane || !cb::isTypeOfCached(lane, "MAutomationTrackEvent")) continue;
        void* track = cb::at(lane, a.offTrack);
        void* owner = track ? cb::trackDeviceNode(track) : nullptr;
        if (!owner || (owner != dev && !plugins_internal::isUnderNode(owner, dev))) continue;
        void* points = cb::at(lane, a.offListNode);
        if (points && cb::guard(points, "MListNode") && cb::vcall<int32_t>(points, a.vsListCount) > 0) return true;
    }
    return false;
}

int32_t outputsOn(void* slot)
{
    void* unit = cb::at(slot, a.offAudioUnit);
    if (!unit) return 0;
    const auto begin = cb::at<uintptr_t>(unit, a.offOutBegin), end = cb::at<uintptr_t>(unit, a.offOutEnd);
    const int32_t n = end > begin ? static_cast<int32_t>(std::min<size_t>((end - begin) / sizeof(void*), kMaxOutputs)) : 0;
    int32_t on = 0;
    for (int32_t i = 0; i < n; ++i) on += a.outputChannel(slot, i) != nullptr;
    return on;
}

bool onQuickControls(const Channel& ch, void* dev)
{
    for (int i = 0; i < kTrackQuickControls; ++i) {
        void* dest = qc::trackDestination(ch.dev, i);   // the value's IValue
        void* owner = nullptr;
        if (dest && hooks::safeCopy(static_cast<char*>(dest) - a.offIValue + a.offValueOwner, &owner, sizeof owner) && owner &&
            (owner == dev || (cb::isTypeOfCached(owner, "PDeviceNode") && plugins_internal::isUnderNode(owner, dev))))
            return true;
    }
    return false;
}

bool modulates(void* dev)
{
    std::vector<cb::ModParam> outputs;
    std::vector<cb::ModConnRec> made;
    if (!cb::modConnectionsAvailable() || channel_parts::kindOf(dev) != CU_PDEV_MODULATOR || !cb::modulatorSources(dev, outputs)) return false;
    return std::any_of(outputs.begin(), outputs.end(), [&](const cb::ModParam& o) { return cb::modConnectionsOf(&o, 0, made) && !made.empty(); });
}

bool leadsTo(uintptr_t fn, uintptr_t wanted)
{
    uint8_t code[chain::logic::kJumpBytes]{};
    if (!wanted || fn == wanted) return wanted != 0;
    return hooks::safeCopy(reinterpret_cast<const void*>(fn), code, sizeof code) && chain::logic::jumpEnd(code, fn) == wanted;
}

} // namespace

bool checkSlots(const std::vector<SlotNeed>& needs, std::string& why)
{
    std::vector<std::pair<std::string, uint32_t>> classes;
    for (const SlotNeed& n : needs) classes.push_back({ n.rtti, static_cast<uint32_t>(n.sub) });
    const std::vector<uintptr_t> vts = hooks::vtablesOf(classes);
    for (size_t i = 0; i < needs.size(); ++i) {
        const SlotNeed& n = needs[i];
        uintptr_t fn = 0;
        if (!checkVtable(vts[i], n.slot, n.rtti, why)) return false;
        if (n.fn && (!hooks::safeCopy(reinterpret_cast<const uintptr_t*>(vts[i]) + n.slot, &fn, sizeof fn) || !leadsTo(fn, sym::get(n.fn)))) {
            why = std::string("slot ") + std::to_string(n.slot) + " of " + n.rtti + " is not " + n.fn;
            return false;
        }
    }
    return true;
}

bool resolvePlugins(std::string& why)
{
    const char* syms[] = {
        "PluginManager::instance", "PAudioDevice::anyRecording", "ASynthSlot::getOutputChannel", "MixerHistory::undoManagerOf",
        "PluginManager::count", "PluginManager::find", "PluginManager::at", "PluginInformation::name", "PluginInformation::vendor",
        "PluginInformation::subCategories", "PluginInformation::classId", "PluginInformation::isActive", "PluginInformation::useCount",
        "PluginInformation::atLimit", "APluginSlot::setFx", "ASynthSlot::setFx", "MListNode::count", "MListNode::at",
        "GFilteredUndoManager::nextUndoAction", "GFilteredUndoManager::nextRedoAction", "Lego::components", "TGTransport::isRecording",
        "MTrackEvent::isDisabled", "MixerHistory::TrackedCallListener::instance", "MixerHistory::TrackedCallListener::getProjectData",
        "FolderGroupChannelService::joinLayers",
    };
    std::string missingSyms;
    if (!sym::allResolved(syms, std::size(syms), missingSyms)) { why = "missing symbols: " + missingSyms; return false; }
    a.manager       = sym::fn<ManagerFn>(syms[0]);
    a.recording     = sym::fn<RecordingFn>(syms[1]);
    a.outputChannel = sym::fn<OutChannelFn>(syms[2]);
    a.history       = sym::fn<HistoryFn>(syms[3]);
    a.components    = sym::fn<ManagerFn>("Lego::components");
    a.tracker       = sym::fn<ManagerFn>("MixerHistory::TrackedCallListener::instance");
    a.trackDisabled = sym::fn<DisabledFn>("MTrackEvent::isDisabled");
    a.projectData   = sym::fn<ProjectFn>("MixerHistory::TrackedCallListener::getProjectData");
    a.joinLayers    = sym::fn<JoinFn>("FolderGroupChannelService::joinLayers");
    if (!cb::trackWalkAvailable()) { why = "no track list on this build"; return false; }

    const std::pair<const char*, int32_t*> offs[] = {
        { "PluginManager.vslot.count", &a.vsCount }, { "PluginManager.vslot.find", &a.vsFind }, { "PluginManager.vslot.at", &a.vsAt },
        { "PluginInformation.vslot.name", &a.vsName }, { "PluginInformation.vslot.vendor", &a.vsVendor },
        { "PluginInformation.vslot.subCategories", &a.vsCategories }, { "PluginInformation.vslot.classId", &a.vsClassId },
        { "PluginInformation.vslot.isActive", &a.vsActive }, { "PluginInformation.vslot.useCount", &a.vsUseCount },
        { "PluginInformation.vslot.atLimit", &a.vsAtLimit },
        { "PluginInformation.component", &a.offComponent }, { "PluginComponent.iface", &a.offComponentIface },
        { "PluginComponent.vslot.limit", &a.vsLimit },
        { "APluginSlot.vslot.setFx", &a.vsSetFx }, { "MListNode.vslot.count", &a.vsListCount }, { "MListNode.vslot.at", &a.vsListAt },
        { "IController.vslot.lookupValue", &a.vsLookup }, { "IValue.vslot.getInt", &a.vsGetInt },
        { "IUndoManager.vslot.getTopAction", &a.vsTopAction }, { "IUndoManager.vslot.getTopRedo", &a.vsTopRedo },
        { "LegoContext.vslot.getTransport", &a.vsTransport }, { "TGTransport.vslot.isRecording", &a.vsRecording },
        { "FUID.bytes", &a.offFuidBytes }, { "SetFxParams.activate", &a.offActivate }, { "SetFxParams.openEditor", &a.offOpenEditor },
        { "SetFxParams.dontAsk", &a.offDontAsk }, { "SetFxParams.defaultPreset", &a.offDefaultPreset },
        { "SetFxParams.outArrangement", &a.offLastField },
        { "APluginSlot.flags", &a.offSlotFlags }, { "APluginSlot.flag.missing", &a.flagMissing },
        { "APluginSlot.flag.deactivated", &a.flagDeactivated }, { "APluginSlot.flag.constrained", &a.flagConstrained },
        { "APluginSlot.flag.unloaded", &a.flagUnloaded }, { "APluginSlot.vslot.isDeactivated", &a.vsSlotDeactivated },
        { "ASynthSlot.audioUnit", &a.offAudioUnit }, { "AudioUnit.outputsBegin", &a.offOutBegin }, { "AudioUnit.outputsEnd", &a.offOutEnd },
        { "Channel.icontroller", &a.offController }, { "BindingValue.ivalue", &a.offIValue },
        { "MTrackEvent.automationNode", &a.offAutomationNode }, { "MTrackEvent.track", &a.offTrack },
        { "MTrackEvent.listNode", &a.offListNode }, { "BindingValue.owner", &a.offValueOwner }, { "GAction.title", &a.offActionTitle },
        { "Tracker.callDepth", &a.offCallDepth }, { "Tracker.queueBegin", &a.offQueueBegin }, { "Tracker.queueEnd", &a.offQueueEnd },
        { "ProjectData.pendingStruct", &a.offPending }, { "GAction.targets", &a.offChanges }, { "TArray.vslot.count", &a.vsChangeCount },
    };
    for (const auto& [name, dst] : offs)
        if (!requireOff(name, *dst, why)) return false;
    int32_t undoIface = 0;
    if (!requireOff("GUndoManager.iundoManager", undoIface, why)) return false;

    const std::vector<uintptr_t> vts = hooks::vtablesOf(std::vector<std::pair<std::string, uint32_t>>{
        { ".?AVFUID@Steinberg@@", 0 }, { ".?AVGFilteredUndoManager@Steinberg@@", static_cast<uint32_t>(undoIface) } });
    a.fuidVtable = vts[0];
    a.historyVtable = vts[1];
    if (!a.fuidVtable) { why = "no vtable of FUID"; return false; }

    const char* manager = ".?AVPluginInformationOrganizer@PluginManager@Steinberg@@";
    const char* info = ".?AVPluginInformation@PluginManager@Steinberg@@";
    const char* history = ".?AVGFilteredUndoManager@Steinberg@@";
    return checkSlots({
        { manager, 0, a.vsCount, "PluginManager::count" }, { manager, 0, a.vsFind, "PluginManager::find" },
        { manager, 0, a.vsAt, "PluginManager::at" },
        { info, 0, a.vsName, "PluginInformation::name" }, { info, 0, a.vsVendor, "PluginInformation::vendor" },
        { info, 0, a.vsCategories, "PluginInformation::subCategories" }, { info, 0, a.vsClassId, "PluginInformation::classId" },
        { info, 0, a.vsActive, "PluginInformation::isActive" }, { info, 0, a.vsUseCount, "PluginInformation::useCount" },
        { info, 0, a.vsAtLimit, "PluginInformation::atLimit" },   // not called: its code is where the limit is read as here
        { ".?AVAPluginSlot@Steinberg@@", 0, a.vsSetFx, "APluginSlot::setFx" }, { ".?AVASynthSlot@Steinberg@@", 0, a.vsSetFx, "ASynthSlot::setFx" },
        { ".?AVAPluginSlot@Steinberg@@", 0, a.vsSlotDeactivated, nullptr }, { ".?AVASynthSlot@Steinberg@@", 0, a.vsSlotDeactivated, nullptr },
        { ".?AVMListNode@Steinberg@@", 0, a.vsListCount, "MListNode::count" }, { ".?AVMListNode@Steinberg@@", 0, a.vsListAt, "MListNode::at" },
        { ".?AVMAutomationNode@Steinberg@@", 0, a.vsListCount, "MListNode::count" }, { ".?AVMAutomationNode@Steinberg@@", 0, a.vsListAt, "MListNode::at" },
        { history, undoIface, a.vsTopAction, "GFilteredUndoManager::nextUndoAction" },
        { history, undoIface, a.vsTopRedo, "GFilteredUndoManager::nextRedoAction" },
        { ".?AVTGTransport@Transport@Steinberg@@", 0, a.vsRecording, "TGTransport::isRecording" },
    }, why);
}

// ---- installed plug-ins ----
void installed(uint32_t kinds, std::vector<Plugin>& out)
{
    void* m = a.manager();
    for (int32_t kind : kKinds) {
        if (!m || !(kinds & kind)) continue;
        const int32_t n = std::min(cb::vcall<int32_t>(m, a.vsCount, cubaseKind(kind)), kMaxPlugins);
        for (int32_t i = 0; i < n; ++i) {
            Plugin p;
            if (describe(cb::vcall<void*>(m, a.vsAt, cubaseKind(kind), i), kind, p)) out.push_back(std::move(p));
        }
    }
}

bool installedPlugin(const ClassId& id, int32_t kinds, Plugin& out)
{
    void* m = a.manager();
    Fuid fuid(a.offFuidBytes + id.size(), &id);
    for (int32_t kind : kKinds)
        if (m && (kinds & kind) && describe(cb::vcall<void*>(m, a.vsFind, cubaseKind(kind), static_cast<void*>(fuid.data())), kind, out)) return true;
    return false;
}

// ---- slots ----
int32_t modulatorCount(const Channel& ch) { return ch.midi ? 0 : static_cast<int32_t>(cb::modulatorSlots(ch.dev).size()); }

int32_t insertCount(const Channel& ch) { return ch.midi ? 0 : static_cast<int32_t>(cb::insertSlots(ch.dev).size()); }

void* instrumentSlot(const Channel& ch)
{
    if (!cb::isTypeOfCached(ch.dev, "VstInstrumentChannel") || cb::isTypeOfCached(ch.dev, "VstSamplerChannel") ||
        cb::isTypeOfCached(ch.dev, "VstDrumChannel"))
        return nullptr;   // the sampler and the drum track are bound to their own instrument
    const int n = cb::nodeChildCount(ch.dev);
    for (int i = 0; i < n; ++i)
        if (void* s = cb::nodeChild(ch.dev, i); s && cb::isTypeOfCached(s, "ASynthSlot")) return s;
    return nullptr;
}

void* slotOf(const Channel& ch, int32_t slot)
{
    if (ch.midi) return nullptr;
    if (slot == CU_CHAIN_INSTRUMENT_SLOT) return instrumentSlot(ch);
    if (chain::logic::isStripPlace(slot)) return stripSlotOf(ch, slot);
    const bool modulator = chain::logic::isModulatorPlace(slot);
    const std::vector<void*> slots = modulator ? cb::modulatorSlots(ch.dev) : cb::insertSlots(ch.dev);
    if (modulator) slot -= CU_CHAIN_MODULATOR_SLOT;
    return slot >= 0 && slot < static_cast<int32_t>(slots.size()) ? slots[slot] : nullptr;
}

bool missing(void* slot) { return (cb::at<uint32_t>(slot, a.offSlotFlags) & static_cast<uint32_t>(a.flagMissing)) != 0; }

bool deactivated(const Channel& ch, void* slot)
{
    const auto off = static_cast<uint32_t>(a.flagDeactivated | a.flagConstrained | a.flagUnloaded);
    if ((cb::at<uint32_t>(slot, a.offSlotFlags) & off) || cb::vcall<uint8_t>(slot, a.vsSlotDeactivated)) return true;
    void* ev = trackEventOf(ch);
    if (ev && cb::isTypeOfCached(ev, "MTrackEvent")) return a.trackDisabled(ev) != 0;
    return ch.track || cb::isTypeOfCached(ch.dev, "VstInstrumentChannel");   // it has a track, and that could not be asked
}

std::string identityIn(void* slot)
{
    void* dev = cb::slotDevice(slot);
    return dev ? plugins::logic::classIdFromNodeName(widen(cb::nodeName(dev))) : std::string();
}

uint32_t lossesOf(const Channel& ch, void* slot)
{
    void* dev = cb::slotDevice(slot);
    if (!dev) return 0;
    uint32_t lost = 0;
    if (automated(ch, dev)) lost |= CU_CHAIN_SLOT_AUTOMATED;
    if (cb::isTypeOfCached(slot, "ASynthSlot") && outputsOn(slot) > 1) lost |= CU_CHAIN_SLOT_EXTRA_OUTPUTS;
    if (sideChained(slot)) lost |= CU_CHAIN_SLOT_SIDECHAINED;
    if (sideChainOn(slot)) lost |= CU_CHAIN_SLOT_SIDECHAIN_ON;
    if (rerouted(slot)) lost |= CU_CHAIN_SLOT_ROUTED;
    if (missing(slot)) lost |= CU_CHAIN_SLOT_MISSING;
    if (onQuickControls(ch, dev)) lost |= CU_CHAIN_SLOT_QUICK_CONTROLS;
    uint64_t id = 0;
    std::vector<cb::ModConnRec> mods;
    if (cb::modConnectionsAvailable() && cb::deviceInstanceId(dev, &id) &&
        cb::modConnectionsOf(nullptr, static_cast<int64_t>(id), mods) && !mods.empty())
        lost |= CU_CHAIN_SLOT_MODULATED;
    if (modulates(dev)) lost |= CU_CHAIN_SLOT_MODULATES;
    return lost;
}

bool frozen(const Channel& ch) { return !ch.midi && namedInt(ch.dev, "freeze") != 0; }

// The audio device alone does not see a recording on MIDI tracks only.
bool recording()
{
    void* components = a.components();
    void* transport = components ? cb::vcall<void*>(components, a.vsTransport) : nullptr;
    return (transport && cb::vcall<uint8_t>(transport, a.vsRecording)) || a.recording();
}

void setFx(void* slot, const ClassId* id, bool defaultPreset)
{
    Fuid params(a.offLastField + sizeof(void*), id);
    char* p = params.data();
    p[a.offActivate] = id != nullptr;
    p[a.offOpenEditor] = 0;
    p[a.offDontAsk] = 1;
    p[a.offDefaultPreset] = defaultPreset;
    cb::vcall<void*>(slot, a.vsSetFx, static_cast<void*>(p));
}

void joinStack(const Channel& ch) { a.joinLayers(nullptr, ch.dev); }

// ---- MixConsole History ----
bool changing() { return cb::at<size_t>(a.tracker(), a.offCallDepth) != 0; }

bool emptySlotChange()
{
    void* t = a.tracker();
    void* project = a.projectData(t);
    void* change = project ? cb::at(project, a.offPending) : nullptr;
    return change && chain::logic::noEntryComes(cb::at<size_t>(t, a.offCallDepth), cb::at<uintptr_t>(t, a.offQueueBegin), cb::at<uintptr_t>(t, a.offQueueEnd),
                                                cb::vcall<int32_t>(static_cast<char*>(change) + a.offChanges, a.vsChangeCount));
}

bool historyTop(HistoryTop& out)
{
    void* root = cb::activeRoot();
    void* m = root ? a.history(root) : nullptr;
    if (!m || cb::at<uintptr_t>(m, 0) != a.historyVtable) return false;
    auto top = [&](int32_t slot, std::string& title) -> uint64_t {
        void* action = cb::vcall<void*>(m, slot);
        if (!action) return 0;
        title = cb::fstringText(static_cast<char*>(action) + a.offActionTitle);
        uint64_t h = 1469598103934665603ull ^ reinterpret_cast<uintptr_t>(action);   // the title too: memory is used again
        for (unsigned char c : title) h = (h ^ c) * 1099511628211ull;
        return h ? h : 1;
    };
    out.undo = top(a.vsTopAction, out.undoTitle);
    out.redo = top(a.vsTopRedo, out.redoTitle);
    return true;
}

} // namespace cucu::service::chain_internal
