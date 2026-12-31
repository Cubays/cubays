// cubays.exp.automation: the calls into Cubase. A track event has an automation node, the node a list of lanes
// (MAutomationTrackEvent), a lane a list of points (MParamEvent). A lane belongs to the device that has the value and to the
// number (tag) of the value there. Points are Cubase's project objects as notes are, so they are put in and taken out by the
// edit object of cubays.exp.arrange. The slots are checked at start against the functions that were read (resolveHost).
#include <windows.h>
#include <algorithm>
#include "cubase.h"
#include "hooks.h"
#include "modulated_setting.h"
#include "service_automation_internal.h"
#include "service_chain_internal.h"
#include "service_checks.h"
#include "service_curve.h"
#include "service_mixer_internal.h"
#include "service_plugins_internal.h"
#include "symbols.h"

namespace cucu::service::automation {

namespace {

namespace mi = mixer_internal;
namespace ch = chain_internal;
namespace pi = plugins_internal;

constexpr GUID kProjectObject { 0x744BD8D2, 0x5042, 0x4DB1, { 0xB1, 0x82, 0xEE, 0x91, 0x03, 0x92, 0x87, 0x74 } };
constexpr GUID kPoint         { 0x501B33DD, 0xB717, 0x4533, { 0xB7, 0x93, 0xE1, 0x40, 0x84, 0x25, 0x37, 0x5F } };   // class and interface
constexpr GUID kCurvePoint    { 0x67567F0F, 0xE7B1, 0x4724, { 0x9C, 0xB7, 0x1C, 0xE8, 0x2D, 0x71, 0x71, 0x2A } };

constexpr int32_t kMaxLanes = 65536;

struct Anchors {
    int32_t count, at, lane, laneByPath, position, setStart, locked, muted;
    int32_t value, setValue, ends, setEnds;
    int32_t path, automatable, write, setWrite, read, setRead, byTag;
    int32_t normalized, valueType, dbToPosition, positionToDb;
    int32_t node, iAutomation, iAutomationEx, track, points, format, tag, laneType, session;
    int32_t object, curvePoint, pointIface;
    int32_t valueOwner, valueTag, ivalue, volumeMath, projectEdit, commandSize, recorderFlags, openEnds, stringSize;
    void* const* recorder;
    bool  curves;                         // service_curve.h can be used
};
Anchors a{};

struct Offset { int32_t Anchors::*to; const char* name; };
constexpr Offset kOffsets[] = {
    { &Anchors::count, "MListNode.vslot.count" }, { &Anchors::at, "MListNode.vslot.at" },
    { &Anchors::lane, "IAutomation.vslot.lane" }, { &Anchors::laneByPath, "IAutomationEx.vslot.lane" },
    { &Anchors::laneType, "MAutomationTrackEvent.curveType" }, { &Anchors::position, "MEvent.vslot.position" },
    { &Anchors::setStart, "IProjectObject.vslot.setStart" }, { &Anchors::locked, "MEvent.vslot.isEditLocked" },
    { &Anchors::muted, "MEvent.vslot.isMuted" },
    { &Anchors::value, "ICurvePoint.vslot.getValue" }, { &Anchors::setValue, "ICurvePoint.vslot.setValue" },
    { &Anchors::ends, "ICurvePoint.vslot.isEndPoint" }, { &Anchors::setEnds, "ICurvePoint.vslot.setEndPoint" },
    { &Anchors::path, "FNode.vslot.getPath" }, { &Anchors::automatable, "PDeviceNode.vslot.canAutomate" },
    { &Anchors::write, "PDeviceNode.vslot.automationWrite" }, { &Anchors::setWrite, "PDeviceNode.vslot.setAutomationWrite" },
    { &Anchors::read, "PDeviceNode.vslot.automationRead" }, { &Anchors::setRead, "PDeviceNode.vslot.setAutomationRead" },
    { &Anchors::byTag, "PDeviceNode.vslot.getValueByTag" }, { &Anchors::normalized, "IValue.vslot.getNormalized" },
    { &Anchors::valueType, "BindingValue.vslot.type" },
    { &Anchors::dbToPosition, "VSTVolumeMath.vslot.dbToPosition" }, { &Anchors::positionToDb, "VSTVolumeMath.vslot.positionToDb" },
    { &Anchors::node, "MTrackEvent.automationNode" }, { &Anchors::iAutomation, "MAutomationNode.iautomation" },
    { &Anchors::iAutomationEx, "MAutomationNode.iautomationEx" },
    { &Anchors::track, "MTrackEvent.track" }, { &Anchors::points, "MTrackEvent.listNode" },
    { &Anchors::format, "MListNode.vslot.timeFormat" }, { &Anchors::tag, "MAutomationTrackEvent.tag" },
    { &Anchors::session, "MAutomationTrackEvent.writeSession" }, { &Anchors::object, "MEvent.projectObject" },
    { &Anchors::curvePoint, "MParamEvent.curvePoint" }, { &Anchors::pointIface, "MParamEvent.iface" },
    { &Anchors::valueOwner, "BindingValue.owner" }, { &Anchors::valueTag, "BindingValue.tag" }, { &Anchors::ivalue, "BindingValue.ivalue" },
    { &Anchors::volumeMath, "VSTVolumeValue.math" }, { &Anchors::projectEdit, "PProjectEdit.iface" },
    { &Anchors::commandSize, "MInsertParamEventCommand.size" }, { &Anchors::recorderFlags, "MAutomationRecorder.flags" },
    { &Anchors::openEnds, "MAutomationRecorder.flag.virginTerritory" }, { &Anchors::stringSize, "FString.size" },
};

// The offsets are read by now, so a need names its slot and its sub-object by field. Sub 0: the class itself.
struct Need { const char* cls; int32_t Anchors::*sub; int32_t Anchors::*slot; const char* fn; };
constexpr const char* kNode = ".?AVMAutomationNode@Steinberg@@";
constexpr const char* kLane = ".?AVMAutomationTrackEvent@Steinberg@@";
constexpr const char* kParam = ".?AVMParamEvent@Steinberg@@";
constexpr const char* kChannel = ".?AVVSTChannel@Steinberg@@";
constexpr const char* kMidiChannel = ".?AVPMidiChannel@Steinberg@@";
constexpr const char* kPlugin = ".?AVVstCtrlInternalEffect@Steinberg@@";
constexpr const char* kPanner = ".?AVVstCtrlPanner@Steinberg@@";
constexpr const char* kSend = ".?AVASendSlot@Steinberg@@";
constexpr Need kNeeds[] = {
    { kNode,  &Anchors::iAutomation,   &Anchors::lane,       "MAutomationNode::laneOfKind" },
    { kNode,  &Anchors::iAutomationEx, &Anchors::laneByPath, "MAutomationNode::laneOfPath" },
    { ".?AVMListNode@Steinberg@@", nullptr, &Anchors::count, "MListNode::count" },
    { ".?AVMListNode@Steinberg@@", nullptr, &Anchors::at,    "MListNode::at" },
    { kNode,  nullptr,                 &Anchors::count,      "MListNode::count" },
    { kNode,  nullptr,                 &Anchors::at,         "MListNode::at" },
    { kNode,  nullptr,                 &Anchors::format,     "MListNode::timeFormat" },
    { ".?AVMAutoListNode@Steinberg@@", nullptr, &Anchors::count, "MListNode::count" },
    { ".?AVMAutoListNode@Steinberg@@", nullptr, &Anchors::at, "MListNode::at" },
    { kLane,  nullptr,                 &Anchors::locked,     "MTrackEvent::isEditLocked" },
    { kLane,  nullptr,                 &Anchors::muted,      "MEvent::isMuted" },
    { kParam, nullptr,                 &Anchors::position,   "MEvent::position" },
    { kParam, &Anchors::object,        &Anchors::setStart,   "MEvent::objectSetStart" },
    { kParam, &Anchors::curvePoint,    &Anchors::value,      "MParamEvent::getValue" },
    { kParam, &Anchors::curvePoint,    &Anchors::setValue,   "MParamEvent::setValue" },
    { kParam, &Anchors::curvePoint,    &Anchors::ends,       "MParamEvent::isEndPoint" },
    { kParam, &Anchors::curvePoint,    &Anchors::setEnds,    "MParamEvent::setEndPoint" },
    { kChannel, nullptr,     &Anchors::path,        "FNode::path" },
    { kSend, nullptr,        &Anchors::path,        "FNode::path" },
    { kPlugin, nullptr,      &Anchors::path,        "FNode::path" },
    { kChannel, nullptr,     &Anchors::automatable, "PDeviceNode::canAutomate" },
    { kSend, nullptr,        &Anchors::automatable, "ASendSlot::canAutomate" },
    { kPlugin, nullptr,      &Anchors::automatable, "VstCtrlInternalEffect::canAutomate" },
    { kPanner, nullptr,      &Anchors::automatable, "VstCtrlInternalEffect::canAutomate" },
    { kMidiChannel, nullptr, &Anchors::automatable, "PMidiChannel::canAutomate" },
    { kChannel, nullptr,     &Anchors::read,        "PDeviceNode::automationRead" },
    { kSend, nullptr,        &Anchors::read,        "PDeviceNode::automationRead" },
    { kPlugin, nullptr,      &Anchors::read,        "PDeviceNode::automationRead" },
    { kPanner, nullptr,      &Anchors::read,        "PDeviceNode::automationRead" },
    { kMidiChannel, nullptr, &Anchors::read,        "PDeviceNode::automationRead" },
    { kChannel, nullptr,     &Anchors::write,       "PDeviceNode::automationWrite" },
    { kSend, nullptr,        &Anchors::write,       "PDeviceNode::automationWrite" },
    { kPlugin, nullptr,      &Anchors::write,       "PDeviceNode::automationWrite" },
    { kPanner, nullptr,      &Anchors::write,       "PDeviceNode::automationWrite" },
    { kMidiChannel, nullptr, &Anchors::write,       "PDeviceNode::automationWrite" },
    { kChannel, nullptr,     &Anchors::setRead,     "PDeviceNode::setAutomationRead" },
    { kSend, nullptr,        &Anchors::setRead,     "PDeviceNode::setAutomationRead" },
    { kPlugin, nullptr,      &Anchors::setRead,     "VstCtrlInternalEffect::setAutomationRead" },
    { kPanner, nullptr,      &Anchors::setRead,     "VstCtrlInternalEffect::setAutomationRead" },
    { kMidiChannel, nullptr, &Anchors::setRead,     "PDeviceNode::setAutomationRead" },
    { kChannel, nullptr,     &Anchors::setWrite,    "PDeviceNode::setAutomationWrite" },
    { kSend, nullptr,        &Anchors::setWrite,    "PDeviceNode::setAutomationWrite" },
    { kPlugin, nullptr,      &Anchors::setWrite,    "VstCtrlInternalEffect::setAutomationWrite" },
    { kPanner, nullptr,      &Anchors::setWrite,    "VstCtrlInternalEffect::setAutomationWrite" },
    { kMidiChannel, nullptr, &Anchors::setWrite,    "PDeviceNode::setAutomationWrite" },
    { ".?AVValue@Binding@Steinberg@@", nullptr, &Anchors::valueType, "BindingValue::type" },
};

template <class R, class... X> R sub(void* object, int32_t off, int32_t slot, X... args)
{
    return cb::vcall<R>(static_cast<char*>(object) + off, slot, args...);
}

int32_t countOf(void* list) { return std::clamp(cb::vcall<int32_t>(list, a.count), 0, INT32_MAX); }
void*   pointList(void* lane) { void* l = cb::at(lane, a.points); return l && cb::isTypeOfCached(l, "MListNode") ? l : nullptr; }
void*   ownerOf(void* lane) { void* track = cb::at(lane, a.track); return track ? cb::trackDeviceNode(track) : nullptr; }
int32_t tagOf(void* lane) { return cb::at<int32_t>(lane, a.tag); }

void* nodeOf(void* track)
{
    void* node = track ? cb::at(track, a.node) : nullptr;
    return node && cb::isTypeOfCached(node, "MAutomationNode") ? node : nullptr;
}

// The track that has the device as its channel. The Track List shows a track made in the running edit only later.
void* trackWithChannel(void* device)
{
    void* project = arrange::activeProject();
    if (project && device)
        for (void* object : arrange::allTracks(project))
            if (void* event = arrange::eventOfObject(object); cb::trackDeviceNode(arrange::trackOf(event)) == device) return event;
    return nullptr;
}

mi::Channel channelOf(void* device, void* track)
{
    mi::Channel c = mi::channelOfDevice(device);
    if (c.dev || !device || !track || !cb::isTypeOfCached(device, "PMixerChannel")) return c;
    c.midi = cb::isTypeOfCached(device, "PMidiChannel");
    if (!c.midi && !cb::isTypeOfCached(device, "VSTChannel")) return c;
    c.dev = device;                                   // a track of the running edit
    return c;
}

void* valueOfKind(const mi::Channel& c, int32_t kind, int32_t number)
{
    switch (kind) {
    case CU_AUTO_VOLUME:     return mi::valueOf(c, CU_MIX_VOLUME);
    case CU_AUTO_PAN:        return mi::valueOf(c, CU_MIX_PAN);
    case CU_AUTO_MUTE:       return mi::valueOf(c, CU_MIX_MUTE);
    case CU_AUTO_SEND_LEVEL: return c.midi ? nullptr : ch::sendValue(c, number, CU_CHAIN_LEVEL);
    case CU_AUTO_SEND_ON:    return c.midi ? nullptr : ch::sendValue(c, number, CU_CHAIN_ON);
    }
    return nullptr;
}

void setTarget(Target& t, void* value, int32_t kind)
{
    t.value = value;
    t.owner = cb::at(value, a.valueOwner);
    t.tag = cb::at<int32_t>(value, a.valueTag);
    t.kind = kind;
}

std::string pathBelow(void* device, void* channel)
{
    std::vector<uint64_t> room((static_cast<size_t>(a.stringSize) + 7) / 8);
    void* text = room.data();
    sym::fn<void*(__fastcall*)(void*)>("FString::ctor")(text);
    cb::vcall<uint8_t>(device, a.path, text, channel);
    std::string path = cb::fstringText(text);
    sym::fn<void(__fastcall*)(void*)>("FString::dtor")(text);
    return path;
}

} // namespace

bool resolveHost(std::string& why)
{
    std::vector<const char*> symbols{ "FString::ctor", "FString::dtor", "Cubase::operatorNew", "MAutomationTrackEvent::hasTrim",
                                      "MInsertParamEventCommand::ctor", "PProjectEdit::addCommand", "gAutomationRecorder" };
    for (const Need& n : kNeeds) symbols.push_back(n.fn);
    std::string missing;
    if (!sym::allResolved(symbols.data(), symbols.size(), missing)) { why = "missing symbols: " + missing; return false; }
    for (const Offset& o : kOffsets)
        if (!requireOff(o.name, a.*o.to, why)) return false;

    std::vector<ch::SlotNeed> slots;
    for (const Need& n : kNeeds) slots.push_back({ n.cls, n.sub ? a.*n.sub : 0, a.*n.slot, n.fn });
    if (!ch::checkSlots(slots, why)) return false;
    a.recorder = reinterpret_cast<void* const*>(sym::get("gAutomationRecorder"));

    // One point that never gets into a project: it answers the interfaces where the offsets say, and keeps a value.
    Ref point = arrange::createInstance(kPoint);
    const Ref object = arrange::query(point.p, kProjectObject), curve = arrange::query(point.p, kCurvePoint);
    char* event = point ? static_cast<char*>(point.p) - a.pointIface : nullptr;
    if (!event || cb::className(event) != "MParamEvent" || object.p != event + a.object || curve.p != event + a.curvePoint) {
        why = "Cubase makes no automation point, or another one than expected";
        return false;
    }
    cb::vcall<void>(curve.p, a.setValue, 0.25);
    if (cb::vcall<double>(curve.p, a.value) != 0.25) { why = "an automation point does not keep its value"; return false; }

    std::string noCurves;
    a.curves = curve::resolve(noCurves);
    return true;
}

bool curvesWritable() { return a.curves; }

// ------------------------------------------------------------------ targets
Verdict findTarget(const CuAutoTarget& want, Target& out)
{
    out = {};
    const bool byTrack = !want.device && want.track && want.kind != CU_AUTO_PARAMETER;
    if (want.kind < CU_AUTO_VOLUME || want.kind > CU_AUTO_PARAMETER || (!want.device && !byTrack)) return refuse(CU_ARR_BAD_ARG, -1, "the target names no value");
    void* device = nullptr;
    if (byTrack) {
        if (Verdict v = findChannel(want.track, out); !v.ok()) return v;
        device = out.channel;
        if (!device) return refuse(CU_AUTO_CANNOT, -1, "the track has no channel");
    } else {
        device = pi::resolveDeviceById(want.device);
        if (!device) return refuse(CU_ARR_GONE, -1, "the device of the target is not in Cubase any more");
    }
    void* value = nullptr;
    if (want.kind == CU_AUTO_PARAMETER) {
        // A rack instrument has a track of its own for its parameters, everything else is on the track of its channel.
        const bool plugin = cb::isTypeOfCached(device, "VstCtrlEffect");
        out.track = plugin ? trackWithChannel(device) : nullptr;
        out.channel = out.track ? device : plugin ? pi::channelOfDevice(device) : nullptr;
        if (!out.channel) return refuse(CU_ARR_GONE, -1, "the plug-in is not on a channel of the active project");
        const auto tag = static_cast<int32_t>(pi::paramTagBase() + want.paramId);
        value = cb::vcall<void*>(device, a.byTag, tag);
        if (value && cb::at<int32_t>(value, a.valueTag) != tag) value = nullptr;
        if (!value) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the plug-in has no parameter %u", want.paramId);
    } else {
        void* track = byTrack ? out.track : trackWithChannel(device);
        const mi::Channel c = channelOf(device, track);
        if (!c.dev) return refuse(CU_ARR_GONE, -1, "the channel is not in the active project");
        const bool send = want.kind == CU_AUTO_SEND_LEVEL || want.kind == CU_AUTO_SEND_ON;
        if (send && (want.number < 0 || want.number >= ch::sendCount(c))) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the channel has no send %d", want.number);
        value = valueOfKind(c, want.kind, want.number);
        if (!value) return refuse(CU_AUTO_CANNOT, -1, "the channel has no value of this kind that one curve can move");
        out.channel = c.dev;
        out.track = track;
    }
    setTarget(out, value, want.kind);
    if (!out.track) out.track = trackWithChannel(out.channel);
    return {};
}

Verdict findChannel(CuTrack track, Target& onTrack)
{
    arrange::TrackRef t;
    if (Verdict v = arrange::findTrack(track, t); !v.ok()) return v;
    onTrack = {};
    onTrack.track = t.event;
    onTrack.channel = cb::trackDeviceNode(arrange::trackOf(t.event));
    return {};
}

bool nameOf(const Target& onTrack, void* lane, CuAutoTarget& out)
{
    void* owner = ownerOf(lane);
    const int32_t tag = tagOf(lane);
    if (!owner) return false;
    const mi::Channel c = channelOf(onTrack.channel, onTrack.track);   // none on the track of a rack instrument
    auto is = [&](int32_t kind, int32_t number) {
        void* v = valueOfKind(c, kind, number);
        if (!v || cb::at(v, a.valueOwner) != owner || cb::at<int32_t>(v, a.valueTag) != tag) return false;
        uint64_t id = 0;
        if (!cb::deviceInstanceId(c.dev, &id) || !id) return false;
        out.kind = kind;
        out.number = number;
        out.device = id;
        out.paramId = 0;
        return true;
    };
    for (int32_t kind : { CU_AUTO_VOLUME, CU_AUTO_PAN, CU_AUTO_MUTE })
        if (c.dev && is(kind, 0)) return true;
    for (int32_t i = 0, n = c.dev && cb::isTypeOfCached(owner, "ASendSlot") ? ch::sendCount(c) : 0; i < n; ++i)
        if (is(CU_AUTO_SEND_LEVEL, i) || is(CU_AUTO_SEND_ON, i)) return true;
    uint64_t id = 0;
    const auto base = static_cast<int32_t>(pi::paramTagBase());
    if (tag < base || !cb::isTypeOfCached(owner, "VstCtrlEffect") || pi::classifyDevice(owner) == CU_PDEV_NONE ||
        !cb::deviceInstanceId(owner, &id) || !id) return false;
    out.kind = CU_AUTO_PARAMETER;
    out.number = 0;
    out.device = id;
    out.paramId = static_cast<uint32_t>(tag - base);
    return true;
}

bool automatable(const Target& t) { return t.owner && t.track && nodeOf(t.track) && cb::vcall<uint8_t>(t.owner, a.automatable, t.tag) != 0; }
// Under a modulator the value as it is now is what the modulator made of it: a curve goes around the setting.
double presentValue(const Target& t)
{
    uint64_t id = 0;
    double v = 0;
    if (cb::deviceInstanceId(t.owner, &id) && id && modulated_setting::read(t.owner, { static_cast<int64_t>(id), t.tag, 0 }, &v) == 1)
        return std::clamp(v, 0.0, 1.0);
    return std::clamp<double>(sub<float>(t.value, a.ivalue, a.normalized), 0, 1);
}
bool decibels(const Target& t) { return cb::isTypeOfCached(t.value, "VSTVolumeValue"); }

double normOfDb(const Target& t, double db)
{
    return db <= CU_MIX_SILENCE_DB ? 0 : std::clamp<double>(sub<float>(t.value, a.volumeMath, a.dbToPosition, static_cast<float>(db)), 0, 1);
}
double dbOfNorm(const Target& t, double norm)
{
    return norm <= 0 ? CU_MIX_SILENCE_DB : sub<float>(t.value, a.volumeMath, a.positionToDb, static_cast<float>(norm));
}

Switches switchesOf(const Target& t)
{
    return { cb::vcall<uint8_t>(t.owner, a.read) != 0, cb::vcall<uint8_t>(t.owner, a.write) != 0 };
}
void setRead(const Target& t, bool on) { cb::vcall<void>(t.owner, a.setRead, static_cast<uint8_t>(on), static_cast<uint8_t>(0)); }
void setWrite(const Target& t, bool on) { cb::vcall<void>(t.owner, a.setWrite, static_cast<uint8_t>(on), static_cast<uint8_t>(0)); }

// ------------------------------------------------------------------ lanes
std::vector<void*> lanesOf(void* track)
{
    std::vector<void*> lanes;
    void* node = nodeOf(track);
    const int32_t n = node ? std::min(countOf(node), kMaxLanes) : 0;
    for (int32_t i = 0; i < n; ++i)
        if (void* lane = cb::vcall<void*>(node, a.at, i); lane && cb::isTypeOfCached(lane, "MAutomationTrackEvent") && pointList(lane))
            lanes.push_back(lane);
    return lanes;
}

void* laneOf(const Target& t)
{
    for (void* lane : lanesOf(t.track))
        if (tagOf(lane) == t.tag && ownerOf(lane) == t.owner) return lane;
    return nullptr;
}

void* makeLane(const Target& t)
{
    if (void* lane = laneOf(t)) return lane;
    void* node = nodeOf(t.track);
    if (!node) return nullptr;
    const int32_t kind = t.kind == CU_AUTO_VOLUME ? 0 : t.kind == CU_AUTO_PAN ? 1 : t.kind == CU_AUTO_MUTE ? 2 : -1;   // IAutomation's numbers
    if (kind >= 0) sub<void*>(node, a.iAutomation, a.lane, kind, static_cast<uint8_t>(1));
    else sub<void*>(node, a.iAutomationEx, a.laneByPath, pathBelow(t.owner, t.channel).c_str(), t.tag, static_cast<uint8_t>(1));
    return laneOf(t);                                 // not what was answered: a path may lead to another device
}

int32_t pointCount(void* lane) { return countOf(pointList(lane)); }

bool steppedLane(void* lane)
{
    const int32_t type = cb::at<int32_t>(lane, a.laneType);
    return type == 0 || type == 3;                    // toggle, list; 1 and 2 move in between
}
bool steppedValue(const Target& t)
{
    const int32_t type = cb::vcall<int32_t>(t.value, a.valueType);
    return type == 1 || type == 3;                    // toggle, list
}

bool beingWritten(void* lane) { return cb::at(lane, a.session) != nullptr; }
bool mutedLane(void* lane) { return cb::vcall<uint8_t>(lane, a.muted) != 0; }
bool lockedByUser(void* event) { return cb::vcall<uint8_t>(event, a.locked) != 0; }

uint32_t combinedWith(void* lane)
{
    return sym::fn<uint8_t(__fastcall*)(void*)>("MAutomationTrackEvent::hasTrim")(lane) ? CU_AUTO_COMBINED_TRIM : 0;
}

bool openEnds()
{
    void* recorder = *a.recorder;
    return recorder && (cb::at<uint32_t>(recorder, a.recorderFlags) & static_cast<uint32_t>(a.openEnds)) != 0;
}

// ------------------------------------------------------------------ points
Positions::Positions(void* project, const Target& t) : map_(project), seconds_(false)
{
    void* node = nodeOf(t.track);                     // a lane has the time base of its node
    void* format = node ? cb::vcall<void*>(node, a.format) : nullptr;
    seconds_ = format && cb::at<int32_t>(format, 0) != 0;
}
double Positions::toLane(double ppq) { return seconds_ ? map_.toSeconds(ppq * arrange::kTicks) : ppq * arrange::kTicks; }
double Positions::toPpq(double lane) { return arrange::snapTicks(seconds_ ? map_.toTicks(lane) : lane) / arrange::kTicks; }
double Positions::toSeconds(double lane) { return seconds_ ? lane : map_.toSeconds(lane); }
double Positions::tick(double at)
{
    if (!seconds_) return 1;
    const double t = map_.toTicks(at), after = map_.toSeconds(t + 1) - at;
    return t < 1 ? after : std::min(after, at - map_.toSeconds(t - 1));
}

std::vector<logic::Point> readPoints(void* lane, std::vector<void*>* objects)
{
    // One walk: MListNode::at starts at the first point for each of them.
    const std::vector<void*> children = arrange::childrenOf(static_cast<char*>(lane) + a.object);
    std::vector<logic::Point> points;
    points.reserve(children.size());
    for (void* object : children) {
        void* event = arrange::eventOfObject(object);
        if (!event || !cb::isTypeOfCached(event, "MParamEvent")) continue;
        logic::Point p;
        p.pos = cb::vcall<double>(event, a.position);
        p.value = sub<double>(event, a.curvePoint, a.value);
        p.ends = sub<uint8_t>(event, a.curvePoint, a.ends) != 0;
        const curve::Shape shape = a.curves ? curve::shapeOf(static_cast<char*>(event) + a.curvePoint) : curve::Shape{};
        if (shape.kind == curve::Kind::Curved) {
            p.x = shape.x;
            p.y = shape.y;
            p.weight = shape.weight;
            p.curved = true;
        }
        points.push_back(p);
        if (objects) objects->push_back(object);
    }
    return points;
}

PointEdit::PointEdit(void* project, void* lane)
    : project_(project), lane_(lane), context_(arrange::contextFor(project, static_cast<char*>(lane) + a.object)) {}

bool PointEdit::insert(Positions& at, const logic::Point& p, bool first)
{
    Ref made = arrange::createInstance(kPoint);
    if (!made) return false;
    char* event = static_cast<char*>(made.p) - a.pointIface;
    if (cb::vcall<int32_t>(event + a.object, a.setStart, context_.p, at.toSeconds(p.pos), static_cast<void*>(nullptr)) != 0) return false;
    sub<void>(event, a.curvePoint, a.setValue, p.value);
    if (p.ends) sub<void>(event, a.curvePoint, a.setEnds, static_cast<uint8_t>(1));
    if (p.curved) curve::setShape(event + a.curvePoint, { curve::Kind::Curved, p.x, p.y, p.weight });
    Ref object(event + a.object);
    if (!first) {
        made.p = nullptr;                             // one reference, whichever interface holds it
        return edit_.insert(context_.p, object);
    }
    object.p = nullptr;
    void* room = sym::fn<void*(__fastcall*)(size_t)>("Cubase::operatorNew")(static_cast<size_t>(a.commandSize));
    void* command = sym::fn<void*(__fastcall*)(void*, void*, void*, uint8_t, uint8_t)>("MInsertParamEventCommand::ctor")(
        room, event, pointList(lane_), 1 /*keep the present value*/, 1 /*the reference is the command's*/);
    made.p = nullptr;
    sym::fn<void(__fastcall*)(void*, void*)>("PProjectEdit::addCommand")(static_cast<char*>(edit_.iface()) - a.projectEdit, command);
    return true;
}

} // namespace cucu::service::automation
