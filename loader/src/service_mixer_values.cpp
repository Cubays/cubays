// Core service "cubays.exp.mixer": the values of a mixer channel, its solo flags, automation lanes and links in Cubase
// (service_mixer_internal.h). Every address, offset and vtable slot comes from the symbol map (symbols.cpp, "MixConsole
// channel values") and is checked in resolve().
#include <algorithm>
#include <cmath>
#include <utility>
#include "cubase.h"
#include "hooks.h"
#include "model.h"
#include "modulated_setting.h"
#include "service_checks.h"
#include "service_mixer_internal.h"
#include "service_plugins_internal.h"
#include "symbols.h"

namespace cucu::service::mixer_internal {

namespace {

using namespace cucu::service::mixer::logic;

constexpr int32_t kMaxChannels = 4096;

using SuspendLinksFn = int32_t* (__fastcall*)(int32_t* savedMode);   // saves the synchroniser's mode and switches it off
using SetLinkModeFn  = void     (__fastcall*)(int32_t mode);
using LinksValueFn   = uint8_t  (__fastcall*)(void* group, const char* category);

struct Anchors {
    SuspendLinksFn suspendLinks = nullptr;
    SetLinkModeFn  setLinkMode = nullptr;
    LinksValueFn   groupLinks = nullptr;
    void* const*   synchronizer = nullptr;   // null until a project uses linking
    void* const*   soloManager = nullptr;
    const uint8_t* muteSources = nullptr;    // Preferences: Mute Sources when Muting Group Channels

    int32_t vsChildCount, vsChildAt, vsParent, vsByTag, vsLookup, vsGroup;
    int32_t vsIsEditing, vsGetInt, vsSetInt, vsEdit, vsGetNorm, vsSetNorm, vsGetGain, vsSetGain, vsDbToPos, vsPosToDb;
    int32_t vsSoloed, vsDefeated, vsContains, vsArrayCount, vsArrayAt, vsLane, vsListCount;
    int32_t offController, offIValue, offVolumeMath, offSoloHandler, offSoloFlags, offSoloCount, offSoloExempt;
    int32_t offSources, offSoloChannels, offDeviceName, offString;
    int32_t offLinkMode, offHeld, offMembers, offVcaGroup, offAutomationNode, offAutomation, offLaneIface, offListNode;
    int32_t linkModeQLink, tagSelected, flagOwnMute;
    int32_t oneHandle, monoToStereo, stereoToMono;   // the panner types with one handle
};
Anchors a{};

template <class R, class... A> R sub(void* obj, int32_t off, int32_t slot, A... args)
{
    return cb::vcall<R>(static_cast<char*>(obj) + off, slot, args...);
}

int32_t linkMode()
{
    void* sync = *a.synchronizer;
    return sync ? cb::at<int32_t>(sync, a.offLinkMode) : 0;
}

void* groupOf(void* channel) { return cb::vcall<void*>(channel, a.vsGroup); }

// What a Link Group calls the value; solo goes with "Mute & Solo".
const char* categoryOf(uint32_t which)
{
    return which == CU_MIX_VOLUME ? "volume" : which == CU_MIX_PAN ? "pan" : "mute";
}

template <class F> void eachMember(void* group, F f)
{
    const int32_t n = std::min(sub<int32_t>(group, a.offMembers, a.vsArrayCount), kMaxChannels);
    for (int32_t i = 0; i < n; ++i) {
        void** at = sub<void**>(group, a.offMembers, a.vsArrayAt, i);
        if (at && *at && cb::isTypeOfCached(*at, "PMixerChannel")) f(*at);
    }
}

bool selected(void* channel)
{
    void* v = cb::vcall<void*>(channel, a.vsByTag, a.tagSelected);
    return v && sub<int32_t>(v, a.offIValue, a.vsGetInt) > 0;
}

void* vcaGroup(void* channel)
{
    return cb::isTypeOfCached(channel, "VSTVCAChannel") ? cb::at<void*>(channel, a.offVcaGroup) : nullptr;
}

void* soloHandler(void* channel) { return static_cast<char*>(channel) + a.offSoloHandler; }

bool solosDefeated(void* channel) { return cb::vcall<uint8_t>(soloHandler(channel), a.vsDefeated) != 0; }
bool ownMuteKept(void* channel) { return (cb::at<int32_t>(soloHandler(channel), a.offSoloFlags) & a.flagOwnMute) != 0; }

// The list of solo handlers has this channel's.
bool listed(void* list, void* channel)
{
    void* h = soloHandler(channel);
    return cb::vcall<uint8_t>(list, a.vsContains, static_cast<void*>(&h)) != 0;
}

// The solo handlers of the channels routed into this one, which its mute takes along (0x29FBFA0); nullptr: none, or not so
// in the Preferences.
void* mutedSources(void* channel) { return *a.muteSources ? cb::at(soloHandler(channel), a.offSources) : nullptr; }

// The value itself, whatever panner it belongs to.
void* lookup(void* channel, const char* name) { return sub<void*>(channel, a.offController, a.vsLookup, name); }

bool isOn(void* channel, const char* name)
{
    void* v = lookup(channel, name);
    return v && cb::isTypeOfCached(v, "Binding::Value") && sub<int32_t>(v, a.offIValue, a.vsGetInt) != 0;
}

const char* pathOf(uint32_t which)
{
    return which == CU_MIX_VOLUME ? "volume" : which == CU_MIX_PAN ? "panner:panX" : which == CU_MIX_MUTE ? "mute" : "solo";
}

} // namespace

bool resolve(std::string& why)
{
    if (!plugins_internal::resolveSharedPrereqs(why)) return false;
    const char* syms[] = { "MixerLinkSuspender::ctor", "MixerValueSynchronizer::setMode", "PMixerGroup::linksCategory",
                           "gMixerValueSynchronizer", "gSoloManager", "gMuteSourcesWithGroup" };
    std::string missing;
    if (!sym::allResolved(syms, std::size(syms), missing)) { why = "missing symbols: " + missing; return false; }
    a.suspendLinks = sym::fn<SuspendLinksFn>(syms[0]);
    a.setLinkMode  = sym::fn<SetLinkModeFn>(syms[1]);
    a.groupLinks   = sym::fn<LinksValueFn>(syms[2]);
    a.synchronizer = reinterpret_cast<void* const*>(sym::get(syms[3]));
    a.soloManager  = reinterpret_cast<void* const*>(sym::get(syms[4]));
    a.muteSources  = reinterpret_cast<const uint8_t*>(sym::get(syms[5]));

    const std::pair<const char*, int32_t*> offs[] = {
        { "FNode.vslot.countChildren", &a.vsChildCount },
        { "FNode.vslot.getChild", &a.vsChildAt },
        { "FNode.vslot.getParent", &a.vsParent },
        { "PDeviceNode.vslot.getValueByTag", &a.vsByTag },
        { "IController.vslot.lookupValue", &a.vsLookup },
        { "PMixerChannel.vslot.getGroup", &a.vsGroup },
        { "BindingValue.vslot.isEditing", &a.vsIsEditing },
        { "IValue.vslot.getInt", &a.vsGetInt },
        { "IValue.vslot.setInt", &a.vsSetInt },
        { "IValue.vslot.edit", &a.vsEdit },
        { "IValue.vslot.getNormalized", &a.vsGetNorm },
        { "IValue.vslot.setNormalized", &a.vsSetNorm },
        { "VSTVolumeValue.vslot.getGain", &a.vsGetGain },
        { "VSTVolumeValue.vslot.setGain", &a.vsSetGain },
        { "VSTVolumeMath.vslot.dbToPosition", &a.vsDbToPos },
        { "VSTVolumeMath.vslot.positionToDb", &a.vsPosToDb },
        { "PSoloHandler.vslot.isSoloed", &a.vsSoloed },
        { "PSoloHandler.vslot.isDefeated", &a.vsDefeated },
        { "TLinkedList.vslot.contains", &a.vsContains },
        { "TArray.vslot.count", &a.vsArrayCount },
        { "TArray.vslot.at", &a.vsArrayAt },
        { "IAutomation.vslot.lane", &a.vsLane },
        { "MListNode.vslot.count", &a.vsListCount },
        { "Channel.icontroller", &a.offController },
        { "BindingValue.ivalue", &a.offIValue },
        { "VSTVolumeValue.math", &a.offVolumeMath },
        { "PMixerChannel.soloHandler", &a.offSoloHandler },
        { "PSoloHandler.flags", &a.offSoloFlags },
        { "PSoloHandler.flag.ownMute", &a.flagOwnMute },
        { "PSoloManager.soloCount", &a.offSoloCount },
        { "PSoloManager.exempt", &a.offSoloExempt },
        { "PSoloManager.channels", &a.offSoloChannels },
        { "PSoloHandler.sources", &a.offSources },
        { "VSTPanner.type.oneHandle", &a.oneHandle },
        { "VSTPanner.type.monoToStereo", &a.monoToStereo },
        { "VSTPanner.type.stereoToMono", &a.stereoToMono },
        { "PDeviceNode.deviceName", &a.offDeviceName },
        { "StringValue.string", &a.offString },
        { "MixerValueSynchronizer.mode", &a.offLinkMode },
        { "MixerValueSynchronizer.mode.qLink", &a.linkModeQLink },
        { "MixerValueSynchronizer.held", &a.offHeld },
        { "PMixerChannel.tag.selected", &a.tagSelected },
        { "PMixerGroup.members", &a.offMembers },
        { "VSTVCAChannel.controlledGroup", &a.offVcaGroup },
        { "MTrackEvent.automationNode", &a.offAutomationNode },
        { "MAutomationNode.iautomation", &a.offAutomation },
        { "MAutomationTrackEvent.laneIface", &a.offLaneIface },
        { "MTrackEvent.listNode", &a.offListNode },
    };
    for (const auto& [name, dst] : offs)
        if (!requireOff(name, *dst, why)) return false;
    int32_t dummy = -1;
    for (const char* name : { "MDataNode.name", "FString.buffer", "FString.flags", "IValue.vslot.toString", "Track.vslot.getDeviceNode" })
        if (!requireOff(name, dummy, why)) return false;   // used through cb::

    struct Slots { const char* rtti; int32_t off; std::vector<int32_t> slots; };
    std::vector<Slots> checks;
    for (const char* cls : { ".?AVVSTChannel@Steinberg@@", ".?AVPMidiChannel@Steinberg@@", ".?AVVSTOutputChannel@Steinberg@@",
                             ".?AVVSTVCAChannel@Steinberg@@" }) {
        checks.push_back({ cls, 0, { a.vsChildAt, a.vsParent, a.vsByTag, a.vsGroup } });
        checks.push_back({ cls, a.offController, { a.vsLookup } });
        checks.push_back({ cls, a.offSoloHandler, { a.vsSoloed, a.vsDefeated } });
    }
    for (const char* cls : { ".?AVValue@Binding@Steinberg@@", ".?AVValueProxy@Binding@Steinberg@@", ".?AVVSTVolumeValue@Steinberg@@",
                             ".?AVPMidiVolumeValue@Steinberg@@", ".?AVPMidiPanValue@Steinberg@@", ".?AVMixerSoloValue@Steinberg@@" }) {
        checks.push_back({ cls, 0, { a.vsIsEditing } });
        checks.push_back({ cls, a.offIValue, { a.vsGetInt, a.vsSetInt, a.vsEdit, a.vsGetNorm, a.vsSetNorm } });
    }
    checks.push_back({ ".?AVVSTVolumeValue@Steinberg@@", 0, { a.vsGetGain, a.vsSetGain } });
    checks.push_back({ ".?AVVSTVolumeValue@Steinberg@@", a.offVolumeMath, { a.vsDbToPos, a.vsPosToDb } });
    checks.push_back({ ".?AV?$TLinkedList@PEAVPSoloHandler@Steinberg@@@Steinberg@@", 0, { a.vsContains } });
    checks.push_back({ ".?AV?$TArray@PEAVPMixerChannel@Steinberg@@@Steinberg@@", 0, { a.vsArrayCount, a.vsArrayAt } });
    checks.push_back({ ".?AV?$TArray@V?$OPtr@VPLinkValueSet@Steinberg@@@Steinberg@@@Steinberg@@", 0, { a.vsArrayCount } });
    checks.push_back({ ".?AVMAutomationNode@Steinberg@@", a.offAutomation, { a.vsLane } });
    checks.push_back({ ".?AVMAutomationTrackEvent@Steinberg@@", a.offLaneIface, {} });
    checks.push_back({ ".?AVMListNode@Steinberg@@", 0, { a.vsListCount } });

    std::vector<std::pair<std::string, uint32_t>> specs;
    for (const Slots& c : checks) specs.push_back({ c.rtti, static_cast<uint32_t>(c.off) });
    const std::vector<uintptr_t> vts = hooks::vtablesOf(specs);
    for (size_t i = 0; i < checks.size(); ++i) {
        if (checks[i].slots.empty() && !checkVtable(vts[i], 0, checks[i].rtti, why)) return false;
        for (int32_t s : checks[i].slots)
            if (!checkVtable(vts[i], s, checks[i].rtti, why)) return false;
    }
    return true;
}

// ---- channels ----
Channel channelOfDevice(void* dev)
{
    Channel ch;
    if (!dev || !cb::isTypeOfCached(dev, "PMixerChannel")) return ch;
    const bool midi = cb::isTypeOfCached(dev, "PMidiChannel");
    if (!midi && !cb::isTypeOfCached(dev, "VSTChannel")) return ch;
    CuTrack track = model::trackOfChannel(dev);
    if (!track && (midi || !plugins_internal::isUnderNode(dev, plugins_internal::activeMixerChannelsNode()))) return ch;
    ch.dev = dev;
    ch.track = track;
    ch.midi = midi;
    return ch;
}

void* channelDeviceOfTrack(CuTrack track)
{
    if (void* ch = model::channelOfTrack(track)) return ch;
    void* ev = model::resolveTrackEvent(track);
    if (!ev) return nullptr;
    std::vector<cb::ListedTrack> walk;
    if (!model::everyTrack(walk)) return nullptr;
    for (const auto& e : walk) {
        if (e.trackEvent != ev) continue;
        void* dev = cb::trackDeviceNode(e.track);
        return dev && cb::isTypeOfCached(dev, "PMidiChannel") ? dev : nullptr;
    }
    return nullptr;
}

// The channel of a MIDI track that was deleted and came back with an Undo keeps its id, but Cubase's own list of ids does
// not have it any more.
void* channelDeviceById(uint64_t id)
{
    if (void* dev = plugins_internal::resolveDeviceById(id)) return dev;
    std::vector<cb::ListedTrack> walk;
    if (!model::everyTrack(walk)) return nullptr;
    for (const auto& e : walk) {
        void* dev = cb::trackDeviceNode(e.track);
        uint64_t own = 0;
        if (dev && cb::isTypeOfCached(dev, "PMidiChannel") && cb::deviceInstanceId(dev, &own) && own == id) return dev;
    }
    return nullptr;
}

void audioChannels(std::vector<void*>& out)
{
    void* node = cb::activeRoot() ? plugins_internal::activeMixerChannelsNode() : nullptr;
    if (!node) return;
    const int32_t n = std::min(cb::vcall<int32_t>(node, a.vsChildCount), kMaxChannels);
    for (int32_t i = 0; i < n; ++i)
        if (void* ch = cb::vcall<void*>(node, a.vsChildAt, i); ch && cb::isTypeOfCached(ch, "VSTChannel")) out.push_back(ch);
}

void outputChannels(std::vector<void*>& out)
{
    std::vector<void*> all;
    audioChannels(all);
    for (void* ch : all) if (cb::isTypeOfCached(ch, "VSTOutputChannel")) out.push_back(ch);
}

std::string nameOf(const Channel& ch)
{
    if (void* ev = ch.track ? model::resolveTrackEvent(ch.track) : nullptr) return cb::trackDisplayName(ev, ch.dev);
    std::string name = cb::fstringText(static_cast<char*>(ch.dev) + a.offDeviceName + a.offString);
    return name.empty() ? cb::nodeName(ch.dev) : name;
}

// ---- values ----
void* valueOf(const Channel& ch, uint32_t which)
{
    if (which == CU_MIX_PAN && otherPanner(ch)) return nullptr;
    void* v = lookup(ch.dev, pathOf(which));
    const bool audioVolume = which == CU_MIX_VOLUME && !ch.midi;
    return v && cb::isTypeOfCached(v, audioVolume ? "VSTVolumeValue" : "Binding::Value") ? v : nullptr;
}

// panX is the only handle of a panner of these types; with the others it is the left of two, an axis, or without a target.
bool otherPanner(const Channel& ch)
{
    if (ch.midi || !lookup(ch.dev, pathOf(CU_MIX_PAN))) return false;
    void* value = lookup(ch.dev, "panner:pannerType");
    if (!value || !cb::isTypeOfCached(value, "Binding::Value")) return true;
    const int32_t type = sub<int32_t>(value, a.offIValue, a.vsGetInt);
    return type != a.oneHandle && type != a.monoToStereo && type != a.stereoToMono;
}

double readNormalized(const Channel& ch, uint32_t which)
{
    return sub<float>(valueOf(ch, which), a.offIValue, a.vsGetNorm);
}

double read(const Channel& ch, uint32_t which)
{
    void* v = valueOf(ch, which);
    switch (scaleOf(which, ch.midi)) {
    case Scale::Db:  return dbOfGain(cb::vcall<float>(v, a.vsGetGain));
    case Scale::Pan: return panOfNorm(sub<float>(v, a.offIValue, a.vsGetNorm));
    default:         return sub<int32_t>(v, a.offIValue, a.vsGetInt);
    }
}

std::string readText(const Channel& ch, uint32_t which) { return cb::valueToString(valueOf(ch, which)); }

bool editing(const Channel& ch, uint32_t which) { return cb::vcall<uint8_t>(valueOf(ch, which), a.vsIsEditing) != 0; }

double normOfDb(const Channel& ch, double db)
{
    if (db <= CU_MIX_SILENCE_DB) return 0;
    return sub<float>(valueOf(ch, CU_MIX_VOLUME), a.offVolumeMath, a.vsDbToPos, static_cast<float>(db));
}

double dbOfNorm(const Channel& ch, double normalized)
{
    return sub<float>(valueOf(ch, CU_MIX_VOLUME), a.offVolumeMath, a.vsPosToDb, static_cast<float>(normalized));
}

double topDb(const Channel& ch)
{
    return ch.midi || !valueOf(ch, CU_MIX_VOLUME) ? 0 : mixer::logic::topDb(dbOfNorm(ch, 1.0));
}

// ---- solo ----
CuMixSoloState soloState(const Channel& ch)
{
    void* h = soloHandler(ch.dev);
    void* mgr = *a.soloManager;   // made with the first channel
    SoloBits b{};
    b.soloed = cb::vcall<uint8_t>(h, a.vsSoloed) != 0;
    b.defeated = solosDefeated(ch.dev);
    b.muted = valueOf(ch, CU_MIX_MUTE) && read(ch, CU_MIX_MUTE) != 0;
    b.own = ownMuteKept(ch.dev);
    char* lists = static_cast<char*>(mgr);
    const bool exempt = listed(lists + a.offSoloExempt, ch.dev) || !listed(lists + a.offSoloChannels, ch.dev);
    return soloFacts(cb::at<int32_t>(mgr, a.offSoloCount), b, exempt, leads(ch, CU_MIX_MUTE));
}

// ---- automation ----
bool lane(const Channel& ch, uint32_t which, bool& exists, int32_t& points)
{
    exists = false;
    points = 0;
    void* ev = ch.track ? model::resolveTrackEvent(ch.track) : nullptr;
    if (!ev) return false;
    void* node = cb::at(ev, a.offAutomationNode);
    if (!node) return true;   // nothing automated yet
    if (!cb::guard(node, "MAutomationNode")) return false;
    const int32_t kind = which == CU_MIX_VOLUME ? 0 : which == CU_MIX_PAN ? 1 : 2;   // IAutomation's own numbers
    void* iface = sub<void*>(node, a.offAutomation, a.vsLane, kind, static_cast<uint8_t>(0));   // 0: do not make one
    if (!iface) return true;
    void* laneEvent = static_cast<char*>(iface) - a.offLaneIface;
    if (!cb::guard(laneEvent, "MAutomationTrackEvent")) return false;
    void* list = cb::at(laneEvent, a.offListNode);
    if (!list || !cb::guard(list, "MListNode")) return false;
    exists = true;
    points = cb::vcall<int32_t>(list, a.vsListCount);
    return true;
}

bool automationSwitch(const Channel& ch, const char* name)
{
    return isOn(ch.dev, name);
}

// ---- links ----
Links linksOf(const Channel& ch)
{
    Links l;
    l.inGroup = groupOf(ch.dev) != nullptr;
    l.qLink = linkMode() == a.linkModeQLink;
    l.vca = cb::isTypeOfCached(ch.dev, "VSTVCAChannel");
    return l;
}

bool leads(const Channel& ch, uint32_t which)
{
    void* group = which == CU_MIX_PAN ? nullptr : vcaGroup(ch.dev);
    if (group && sub<int32_t>(group, a.offMembers, a.vsArrayCount) > 0) return true;
    return which == CU_MIX_MUTE && mutedSources(ch.dev);
}

uint32_t leadsOf(const Channel& ch, uint32_t values)
{
    uint32_t those = 0;
    for (uint32_t w : kOrder)
        if ((values & w) && leads(ch, w)) those |= w;
    return those;
}

// Counted as the synchroniser itself does before it looks a changed value up (0x29DCC80). A set counts from the begin to
// the end of the edit, so nothing is left of a write of our own.
bool linkHeld()
{
    void* sync = *a.synchronizer;
    return sync && sub<int32_t>(sync, a.offHeld, a.vsArrayCount) > 0;
}

// Cubase's collector (0x29D59C0): the others of the channel's Link Group for a value the group links; with Q-Link on and
// this channel selected, the other selected channels of the mixer too, each with its group; of all these the ones that have
// the value. A VCA fader among them, or this one, moves the channels it controls (0x2CA7A70: a solo passes by those with a
// mute of their own, and one with Solo Defeat takes it back); one that follows takes the rest of that group along when the
// group links the value, the passed-by ones too. The mute of a group, FX or output channel goes on to the channels routed
// into it.
void linkedChannels(const Channel& ch, uint32_t which, std::vector<void*>& out)
{
    auto add = [&](void* c) {
        if (c != ch.dev && lookup(c, pathOf(which)) && std::find(out.begin(), out.end(), c) == out.end()) out.push_back(c);
    };
    auto addGroup = [&](void* c) {
        void* group = groupOf(c);
        if (group && a.groupLinks(group, categoryOf(which))) eachMember(group, add);
    };
    auto eachChannel = [&](auto f) {
        void* mixer = cb::vcall<void*>(ch.dev, a.vsParent);
        const int32_t n = mixer ? std::min(cb::vcall<int32_t>(mixer, a.vsChildCount), kMaxChannels) : 0;
        for (int32_t i = 0; i < n; ++i)
            if (void* c = cb::vcall<void*>(mixer, a.vsChildAt, i); c && cb::isTypeOfCached(c, "PMixerChannel")) f(c);
    };
    const int32_t mode = linkMode();
    if (mode != 0) addGroup(ch.dev);
    if (mode == a.linkModeQLink && selected(ch.dev))
        eachChannel([&](void* c) {
            if (c == ch.dev || !selected(c)) return;
            add(c);
            addGroup(c);
        });
    if (which == CU_MIX_PAN) return;
    auto addLed = [&](void* c) {
        if (void* group = vcaGroup(c)) {
            // A solo of a muted VCA fader first lifts its mute, and with it those it put on its channels.
            const bool lifts = which == CU_MIX_SOLO && isOn(c, pathOf(CU_MIX_MUTE));
            bool follows = false;
            eachMember(group, [&](void* m) {
                if (which == CU_MIX_SOLO && (solosDefeated(m) || (!lifts && ownMuteKept(m)))) return;
                add(m);
                follows = true;
            });
            if (follows && mode != 0 && a.groupLinks(group, categoryOf(which))) eachMember(group, add);
        }
        if (void* sources = which == CU_MIX_MUTE ? mutedSources(c) : nullptr)
            eachChannel([&](void* s) { if (listed(sources, s)) add(s); });
    };
    addLed(ch.dev);
    for (size_t i = 0; i < out.size(); ++i) addLed(out[i]);
}

// ---- edits ----
void write(const Channel& ch, uint32_t which, double value)
{
    void* v = valueOf(ch, which);
    // Solo without begin and end, as the S button writes it: it cannot be automated, so Cubase does not tell the linked
    // channels of the end, and their solo would stay "being edited" (the synchroniser begins it there, 0x29DD3E0).
    const bool gesture = which != CU_MIX_SOLO;
    // No end after a fault: it would run the links, the automation and the MixConsole History on data that is half changed.
    if (gesture) sub<void>(v, a.offIValue, a.vsEdit, static_cast<uint8_t>(1));
    switch (scaleOf(which, ch.midi)) {
    case Scale::Db: {
        double db = value;
        if (db > CU_MIX_SILENCE_DB && db < -90) db = aimAt(db, dbOfNorm(ch, normOfDb(ch, db)));
        cb::vcall<void>(v, a.vsSetGain, static_cast<float>(gainOfDb(db)));
        break;
    }
    case Scale::Pan:
        sub<void>(v, a.offIValue, a.vsSetNorm, static_cast<float>(normOfPan(value)), static_cast<uint8_t>(1));
        break;
    default:
        sub<void>(v, a.offIValue, a.vsSetInt, static_cast<int32_t>(value));
        break;
    }
    const Scale scale = scaleOf(which, ch.midi);
    const double setting = scale == Scale::Pan ? normOfPan(value) : scale == Scale::Db ? sub<float>(v, a.offIValue, a.vsGetNorm) : 0;
    if (gesture) sub<void>(v, a.offIValue, a.vsEdit, static_cast<uint8_t>(0));
    if (scale == Scale::Pan || scale == Scale::Db) modulated_setting::written(v, setting);
}

void withoutLinks(void (*fn)(void*), void* ctx)
{
    int32_t saved = 0;
    a.suspendLinks(&saved);
    __try { fn(ctx); }
    __finally { a.setLinkMode(saved); }
}

} // namespace cucu::service::mixer_internal
