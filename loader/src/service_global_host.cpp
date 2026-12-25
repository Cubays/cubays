// cubays.exp.global: the calls into Cubase. Tempo, time signatures, markers, chords and arranger sections are events of tracks
// of their own, so they are put in and taken out by the edit object of cubays.exp.arrange, as notes are. Which interfaces
// follows johannhartmann/cubase-mcp (Apache-2.0), read as documentation; every slot, argument and ownership rule was read in
// Cubase's code (16.0.10.208). The slots are checked at start against the functions that were read (resolveHost).
#include <windows.h>
#include <algorithm>
#include <iterator>
#include <pluginterfaces/base/funknown.h>
#include "cubase.h"
#include "log.h"
#include "runtime.h"
#include "service_checks.h"
#include "service_global_internal.h"
#include "symbols.h"

namespace cucu::service::global {

namespace {

constexpr GUID kProjectObject  { 0x744BD8D2, 0x5042, 0x4DB1, { 0xB1, 0x82, 0xEE, 0x91, 0x03, 0x92, 0x87, 0x74 } };
constexpr GUID kTempoEvent     { 0x744BA1A4, 0x81F4, 0x4B37, { 0xB0, 0x70, 0x29, 0x29, 0xFB, 0x51, 0x25, 0x27 } };   // class and interface
constexpr GUID kSignatureEvent { 0x08EB2289, 0x6242, 0x4422, { 0x96, 0xDF, 0x63, 0xD8, 0xF7, 0x70, 0xBA, 0xF2 } };   // class and interface
constexpr GUID kMarkerEvent    { 0x0499AB46, 0x4C5F, 0x463D, { 0x9B, 0xAF, 0x00, 0xE7, 0x04, 0xB5, 0x2D, 0x35 } };
constexpr GUID kCycleMarker    { 0xB52FC642, 0xAA6F, 0x4D32, { 0xAF, 0xA2, 0x7C, 0xE2, 0x72, 0xC1, 0xF8, 0x1B } };
constexpr GUID kChordFollower  { 0x89EAD2B6, 0xAB15, 0x47E2, { 0x93, 0x12, 0x08, 0x3C, 0x35, 0x8E, 0xB1, 0xAE } };

struct Slots {
    int32_t unused, setName, setStart, setEnd;
    int32_t newTrack, markerTrack, position, bpm, setBpm, type, setType, fixed, setOff;
    int32_t num, den, setSignature, number, setNumber;
    int32_t structure, key, bass, chordName, setStructure, setKey, setBass, followParam;
    int32_t listCount, listAt, lookup, getInt, setInt;
    int32_t tempoValues, signatureValues, marker, chord, chordFlags, autoScales, autoVoicings, followMode, followFlags, follows;
    int32_t chains, activeChain, chainName, section, repeats, fraction, controller, value;
} S;

constexpr const char* kTempoRtti = ".?AVMTempoEvent@Steinberg@@";
constexpr const char* kTempoTrackRtti = ".?AVMTempoTrackEvent@Steinberg@@";
constexpr const char* kSignatureRtti = ".?AVMTimeSignatureEvent@Steinberg@@";
constexpr const char* kMarkerRtti = ".?AVMMarkerEvent@Steinberg@@";
constexpr const char* kCycleRtti = ".?AVMRangeMarkerEvent@Steinberg@@";
constexpr const char* kChordRtti = ".?AVMChordEvent@Steinberg@@";
constexpr const char* kSectionRtti = ".?AVMPlayRangeEvent@Steinberg@@";
constexpr const char* kChainRtti = ".?AVMPlayOrderList@Steinberg@@";
constexpr SlotNeed<Slots> kNeeds[] = {
    { &Slots::newTrack,     "IProject.vslot.createTrack",       ".?AVMRoot@Steinberg@@", 0x98, "MRoot::projectCreateTrack" },
    { &Slots::markerTrack,  "IProject.vslot.getMarkerTrack",    ".?AVMRoot@Steinberg@@", 0x98, "MRoot::projectMarkerTrack" },
    { &Slots::position,     "MEvent.vslot.position",            kTempoRtti, 0, "MEvent::position" },
    { &Slots::position,     "MEvent.vslot.position",            kSignatureRtti, 0, "MTimeSignatureEvent::position" },
    { &Slots::bpm,          "ITempoObject.vslot.getBpm",        kTempoRtti, 0x40, "MTempoEvent::getBpm" },
    { &Slots::setBpm,       "ITempoObject.vslot.setBpm",        kTempoRtti, 0x40, "MTempoEvent::setBpm" },
    { &Slots::type,         "ITempoObject.vslot.getType",       kTempoRtti, 0x40, "MTempoEvent::getType" },
    { &Slots::setType,      "ITempoObject.vslot.setType",       kTempoRtti, 0x40, "MTempoEvent::setType" },
    { &Slots::fixed,        "ITempoTrack.vslot.getFixedTempo",  kTempoTrackRtti, 0x1A8, "MTempoTrackEvent::getFixedTempo" },
    { &Slots::setOff,       "ITempoTrack.vslot.setFixed",       kTempoTrackRtti, 0x1A8, "MTempoTrackEvent::setFixed" },
    { &Slots::num,          "ISignatureObject.vslot.getNumerator",   kSignatureRtti, 0x40, "MTimeSignatureEvent::getNumerator" },
    { &Slots::den,          "ISignatureObject.vslot.getDenominator", kSignatureRtti, 0x40, "MTimeSignatureEvent::getDenominator" },
    { &Slots::setSignature, "ISignatureObject.vslot.setSignature",   kSignatureRtti, 0x40, "MTimeSignatureEvent::setSignature" },
    { &Slots::number,       "IMarker.vslot.getNumber",          kMarkerRtti, 0x40, "MMarkerEvent::getNumber" },
    { &Slots::number,       "IMarker.vslot.getNumber",          kCycleRtti, 0x40, "MMarkerEvent::getNumber" },
    { &Slots::setNumber,    "IMarker.vslot.setNumber",          kMarkerRtti, 0x40, "MMarkerEvent::setNumber" },
    { &Slots::setNumber,    "IMarker.vslot.setNumber",          kCycleRtti, 0x40, "MMarkerEvent::setNumber" },
    { &Slots::structure,    "IChordEvent.vslot.getStructure",   kChordRtti, 0x108, "MChordEvent::getStructure" },
    { &Slots::key,          "IChordEvent.vslot.getKeyNote",     kChordRtti, 0x108, "MChordEvent::getKeyNote" },
    { &Slots::bass,         "IChordEvent.vslot.getBassNote",    kChordRtti, 0x108, "MChordEvent::getBassNote" },
    { &Slots::chordName,    "IChordEvent.vslot.getName",        kChordRtti, 0x108, "MChordEvent::getName" },
    { &Slots::setStructure, "IChordEvent.vslot.setStructure",   kChordRtti, 0x108, "MChordEvent::setStructure" },
    { &Slots::setKey,       "IChordEvent.vslot.setKeyNote",     kChordRtti, 0x108, "MChordEvent::setKeyNote" },
    { &Slots::setBass,      "IChordEvent.vslot.setBassNote",    kChordRtti, 0x108, "MChordEvent::setBassNote" },
    { &Slots::followParam,  "IChordFollower.vslot.getParam",    ".?AVMMidiTrackEvent@Steinberg@@", 0x1B8, "MMidiTrackEvent::chordParam" },
    { &Slots::followParam,  "IChordFollower.vslot.getParam",    ".?AVMInstrumentTrackEvent@Steinberg@@", 0x1B8, "MMidiTrackEvent::chordParam" },
    { &Slots::listCount,    "MPlayOrderList.vslot.count",       kChainRtti, 0, "MPlayOrderList::count" },
    { &Slots::listAt,       "MPlayOrderList.vslot.at",          kChainRtti, 0, "MPlayOrderList::at" },
};
// What the events of all five have in common, as cubays.exp.arrange checks it for parts and notes.
constexpr struct { int32_t Slots::*slot; const char* offset; uint32_t sub; const char* fn; } kShared[] = {
    { &Slots::unused,   "IProjectObject.vslot.getName",  0x20, "MEvent::objectName" },
    { &Slots::setName,  "IProjectObject.vslot.setName",  0x20, "MEvent::objectSetName" },
    { &Slots::unused,   "IProjectObject.vslot.getStart", 0x20, "MEvent::objectStart" },
    { &Slots::setStart, "IProjectObject.vslot.setStart", 0x20, "MEvent::objectSetStart" },
    { &Slots::unused,   "IProjectObject.vslot.getEnd",   0x20, "MEvent::objectEnd" },
    { &Slots::setEnd,   "IProjectObject.vslot.setEnd",   0x20, "MEvent::objectSetEnd" },
    { &Slots::unused,   "MEvent.vslot.isEditLocked",     0,    "MEvent::isEditLocked" },
};
constexpr struct { const char* cls; const char* locked; } kTracks[] = {
    { kTempoTrackRtti, "MTempoTrackEvent::isEditLocked" }, { ".?AVMSignatureTrackEvent@Steinberg@@", "MTrackEvent::isEditLocked" },
    { ".?AVMMarkerTrackEvent@Steinberg@@", "MTrackEvent::isEditLocked" }, { ".?AVMChordTrackEvent@Steinberg@@", "MTrackEvent::isEditLocked" },
    { ".?AVMPlayRangeTrackEvent@Steinberg@@", "MTrackEvent::isEditLocked" },
};
struct Field { int32_t Slots::*to; const char* offset; };
constexpr Field kFields[] = {
    { &Slots::tempoValues, "MTempoEvent.itempoObject" }, { &Slots::signatureValues, "MTimeSignatureEvent.isignatureObject" },
    { &Slots::marker, "MMarkerEvent.imarker" }, { &Slots::chord, "MChordEvent.ichord" }, { &Slots::chordFlags, "MChordTrackEvent.flags" },
    { &Slots::autoScales, "MChordTrackEvent.flag.autoScales" }, { &Slots::autoVoicings, "MChordTrackEvent.flag.autoVoicings" },
    { &Slots::followMode, "PChordTrackParam.mode" }, { &Slots::followFlags, "PChordTrackParam.flags" },
    { &Slots::follows, "PChordTrackParam.flag.follows" }, { &Slots::chains, "MPlayRangeTrackEvent.chains" },
    { &Slots::activeChain, "MPlayRangeTrackEvent.activeChain" }, { &Slots::chainName, "MPlayOrderList.name" },
    { &Slots::section, "MPlayRangeListItem.section" }, { &Slots::repeats, "MPlayRangeListItem.repeats" },
    { &Slots::fraction, "MPlayRangeListItem.fraction" }, { &Slots::controller, "MEventController.icontroller" },
    { &Slots::value, "BindingValue.ivalueSubobj" }, { &Slots::lookup, "IController.vslot.lookupValue" },
    { &Slots::getInt, "IValue.vslot.getInt" }, { &Slots::setInt, "IValue.vslot.setInt" },
};

bool done(int32_t result) { return result == Steinberg::kResultOk; }
char* part(void* object, int32_t off) { return static_cast<char*>(arrange::eventOfObject(object)) + off; }

template <class R, class... X> R call(void* object, int32_t off, int32_t slot, X... args)
{
    return cb::vcall<R>(part(object, off), slot, args...);
}
double at(CubaseTimeMap& map, double ppq) { return map.toSeconds(ppq * arrange::kTicks); }
// Steps on an object that is in no project yet: without an edit they are done at once.
bool place(void* object, const List& list, double seconds)
{
    return done(cb::vcall<int32_t>(object, S.setStart, list.context.p, seconds, static_cast<void*>(nullptr)));
}
bool stretch(void* object, const List& list, double seconds)
{
    return done(cb::vcall<int32_t>(object, S.setEnd, list.context.p, seconds, static_cast<void*>(nullptr)));
}
bool name(void* object, const List& list, const std::u16string& text)
{
    return done(cb::vcall<int32_t>(object, S.setName, list.context.p, text.c_str(), static_cast<void*>(nullptr)));
}

const char* trackClass(What what)
{
    return what == What::Marker ? "MMarkerTrackEvent" : what == What::Chord ? "MChordTrackEvent" : "MPlayRangeTrackEvent";
}
Ref activeMarkerTrack(void* project) { return arrange::projectObject(cb::vcall<void*>(project, S.markerTrack)); }
bool isOf(const std::string& cls, What what)
{
    switch (what) {
    case What::Tempo:     return cls == "MTempoEvent";
    case What::Signature: return cls == "MTimeSignatureEvent";
    case What::Marker:    return cls == "MMarkerEvent" || cls == "MRangeMarkerEvent";
    case What::Chord:     return cls == "MChordEvent";
    case What::Arranger:  return cls == "MPlayRangeEvent";
    }
    return false;
}

void* arrangerSwitch(const List& list)
{
    void* controller = sym::fn<void*(__fastcall*)(void*)>("MEvent::controller")(list.event);
    void* value = controller ? cb::vcall<void*>(static_cast<char*>(controller) + S.controller, S.lookup, "playorderactivate") : nullptr;
    return value ? static_cast<char*>(value) + S.value : nullptr;
}

} // namespace

bool resolveHost(std::string& why)
{
    std::vector<const char*> symbols{ "MChordTrackEditMethods::newChord", "MPlayRangeEvent::create", "MEvent::scoreData", "MEvent::controller",
                                      "gTempoMin", "gTempoMax" };
    for (const auto& n : kNeeds) symbols.push_back(n.fn);
    for (const auto& n : kShared) symbols.push_back(n.fn);
    for (const auto& n : kTracks) symbols.push_back(n.locked);
    if (!sym::allResolved(symbols.data(), symbols.size(), why)) { why = "missing symbols: " + why; return false; }
    for (const Field& f : kFields)
        if (!requireOff(f.offset, S.*f.to, why)) return false;
    std::vector<SlotNeed<Slots>> needs(std::begin(kNeeds), std::end(kNeeds));
    for (const char* cls : { kTempoRtti, kSignatureRtti, kMarkerRtti, kCycleRtti, kChordRtti, kSectionRtti })
        for (const auto& n : kShared) needs.push_back({ n.slot, n.offset, cls, n.sub, n.fn });
    for (const auto& t : kTracks) {
        needs.push_back({ &Slots::unused, "IProjectObject.vslot.getChildren", t.cls, 0x20, "MEvent::objectChildren" });
        needs.push_back({ &Slots::unused, "MEvent.vslot.isEditLocked", t.cls, 0, t.locked });
    }
    return resolveSlots(S, needs.data(), needs.size(), why);
}

// ------------------------------------------------------------------ tracks
List listOf(void* project, What what)
{
    List list;
    if (what == What::Tempo || what == What::Signature) {        // the project holds them, shown as a track or not
        void* iface = what == What::Tempo ? arrange::tempoTrackOf(project) : arrange::signatureTrackOf(project);
        if (iface) list.object = arrange::projectObject(iface).p;
    } else {
        const Ref active = what == What::Marker ? activeMarkerTrack(project) : Ref();
        list.object = logic::trackOf(arrange::allTracks(project), active.p,
                                     [what](void* track) { return cb::className(arrange::eventOfObject(track)) == trackClass(what); });
    }
    if (!list.object) return list;
    list.event = arrange::eventOfObject(list.object);
    list.context = arrange::contextFor(project, list.object);
    return list;
}

List makeList(void* project, What what)
{
    const Ref top = arrange::contextFor(project, nullptr);
    Ref object;
    if (what == What::Marker) object = activeMarkerTrack(project);    // the hidden one, as Cubase's own Add Track does (0x1BCE7E0):
    else {                                                            // a second one would not be the one its marker keys write to
        Ref track(cb::vcall<void*>(project, S.newTrack, what == What::Chord ? "chord" : "arranger"));    // the case does not count
        object = arrange::query(track.p, kProjectObject);
    }
    ProjectEdit step;
    if (!top || !object || !step || !step.insert(top.p, object)) return {};
    step.commit(project);
    return listOf(project, what);
}

std::vector<void*> eventsOf(const List& list, What what)
{
    std::vector<void*> all = list.object ? arrange::childrenOf(list.object) : std::vector<void*>();
    all.erase(std::remove_if(all.begin(), all.end(), [&](void* o) { return !isOf(cb::className(arrange::eventOfObject(o)), what); }), all.end());
    return all;
}

// ------------------------------------------------------------------ tempo and time signature
logic::Tempo tempoOf(const std::vector<void*>& events)
{
    logic::Tempo all;
    for (void* o : events)
        all.push_back({ call<double>(o, 0, S.position) / arrange::kTicks, call<float>(o, S.tempoValues, S.bpm), call<int32_t>(o, S.tempoValues, S.type) == 1 });
    return all;
}
logic::Signatures signaturesOf(const std::vector<void*>& events)
{
    logic::Signatures all;
    for (void* o : events)
        all.push_back({ static_cast<int64_t>(call<double>(o, 0, S.position)), call<int16_t>(o, S.signatureValues, S.num), call<int16_t>(o, S.signatureValues, S.den) });
    return all;
}
logic::Limits tempoLimits()
{
    return { *reinterpret_cast<const float*>(sym::get("gTempoMin")), *reinterpret_cast<const float*>(sym::get("gTempoMax")) };
}
double fixedTempo(void* project) { return cb::vcall<float>(arrange::tempoTrackOf(project), S.fixed); }
void setTrackOn(void* project, bool on) { cb::vcall<void>(arrange::tempoTrackOf(project), S.setOff, static_cast<uint8_t>(!on)); }

Ref newTempo(CubaseTimeMap& map, const List& list, const logic::TempoPoint& p)
{
    Ref values = arrange::createInstance(kTempoEvent);
    Ref object = arrange::query(values.p, kProjectObject);
    void* const none = nullptr;
    if (!object || !done(cb::vcall<int32_t>(values.p, S.setBpm, list.context.p, static_cast<float>(p.bpm), none)) ||
        !done(cb::vcall<int32_t>(values.p, S.setType, list.context.p, static_cast<int32_t>(p.ramp), none)) ||
        !place(object.p, list, at(map, p.ppq))) return Ref();
    return object;
}
bool setTempo(const ProjectEdit& edit, const List& list, void* object, double bpm)
{
    return done(call<int32_t>(object, S.tempoValues, S.setBpm, list.context.p, static_cast<float>(bpm), edit.iface()));
}

// Cubase puts it into the bar that contains the time: the middle of the bar, so that no rounding gives the one before.
Ref newSignature(CubaseTimeMap& map, const List& list, const logic::Signature& s)
{
    Ref values = arrange::createInstance(kSignatureEvent);
    Ref object = arrange::query(values.p, kProjectObject);
    const double middle = (map.barToTicks(s.bar, 0, 0) + map.barToTicks(s.bar + 1, 0, 0)) / 2;
    if (!object || !done(cb::vcall<int32_t>(values.p, S.setSignature, list.context.p, static_cast<int32_t>(s.num), static_cast<int32_t>(s.den),
                                            static_cast<void*>(nullptr))) ||
        !place(object.p, list, map.toSeconds(middle))) return Ref();
    return object;
}
bool setSignature(const ProjectEdit& edit, const List& list, void* object, int num, int den)
{
    return done(call<int32_t>(object, S.signatureValues, S.setSignature, list.context.p, static_cast<int32_t>(num), static_cast<int32_t>(den), edit.iface()));
}

// ------------------------------------------------------------------ markers
int  markerNumber(void* object) { return call<int32_t>(object, S.marker, S.number); }
bool isCycleMarker(void* object) { return cb::className(arrange::eventOfObject(object)) == "MRangeMarkerEvent"; }
bool setMarkerNumber(const ProjectEdit& edit, const List& list, void* object, int number)
{
    return done(call<int32_t>(object, S.marker, S.setNumber, list.context.p, static_cast<int32_t>(number), edit.iface()));
}
Ref newMarker(CubaseTimeMap& map, const List& list, bool cycle, double startPpq, double endPpq, const std::u16string& text)
{
    const Ref made = arrange::createInstance(cycle ? kCycleMarker : kMarkerEvent);
    Ref object = arrange::query(made.p, kProjectObject);
    if (!object || (!text.empty() && !name(object.p, list, text)) || !place(object.p, list, at(map, startPpq)) ||
        (cycle && !stretch(object.p, list, at(map, endPpq)))) return Ref();
    return object;
}

// ------------------------------------------------------------------ chords
ChordRead chordOf(CubaseTimeMap& map, const List& list, void* object)
{
    ChordRead c;
    c.chord.ppq = arrange::spanOf(map, object, list.context.p).start;
    // Another program can have made an event without this data. Every question about it reads address 0x18.
    if (!sym::fn<void*(__fastcall*)(void*, int32_t)>("MEvent::scoreData")(arrange::eventOfObject(object), -1)) return c;
    c.chord.notes = static_cast<uint16_t>(call<int16_t>(object, S.chord, S.structure)) & logic::kAllNotes;
    if (!c.chord.notes) return c;
    c.chord.root = call<int16_t>(object, S.chord, S.key) % 12;
    c.chord.bass = call<int16_t>(object, S.chord, S.bass) % 12;
    char16_t text[128]{};
    call<int32_t>(object, S.chord, S.chordName, static_cast<void*>(text));
    c.name = narrow(reinterpret_cast<const wchar_t*>(text));
    return c;
}
ChordFlags chordFlags(const List& list)
{
    const int32_t f = cb::at<int32_t>(list.event, S.chordFlags);
    return { (f & S.autoScales) != 0, (f & S.autoVoicings) != 0 };
}
int32_t scaleCount(const List& list)
{
    const std::vector<void*> all = arrange::childrenOf(list.object);
    return static_cast<int32_t>(std::count_if(all.begin(), all.end(), [](void* o) { return cb::className(arrange::eventOfObject(o)) == "MScaleEvent"; }));
}
int followOf(void* trackObject)
{
    const Ref follower = arrange::query(trackObject, kChordFollower);
    void* param = follower ? cb::vcall<void*>(follower.p, S.followParam) : nullptr;
    if (!param) return -1;
    return cb::at<uint16_t>(param, S.followFlags) & S.follows ? cb::at<int16_t>(param, S.followMode) : CU_GLB_FOLLOW_OFF;
}

// The event comes from Cubase's pencil: one made by its class id has no chord data, and every setter would write to address 0.
// Root, then bass, then the notes: any other order loses the interval the bass doubles.
Ref newChord(CubaseTimeMap& map, const List& list, const logic::Chord& c)
{
    void* event = sym::fn<void*(__fastcall*)()>("MChordTrackEditMethods::newChord")();
    Ref object(event ? arrange::objectOfEvent(event) : nullptr);
    if (!object) return Ref();
    call<int32_t>(object.p, S.chord, S.setKey, static_cast<int32_t>(c.root));
    call<int32_t>(object.p, S.chord, S.setBass, static_cast<int32_t>(c.bass));
    call<int32_t>(object.p, S.chord, S.setStructure, static_cast<int32_t>(c.notes));
    return place(object.p, list, at(map, c.ppq)) ? std::move(object) : Ref();
}

// ------------------------------------------------------------------ arranger
Ref newSection(CubaseTimeMap& map, const List& list, double startPpq, double endPpq, const std::u16string& text)
{
    void* event = sym::fn<void*(__fastcall*)()>("MPlayRangeEvent::create")();
    Ref object(event ? arrange::objectOfEvent(event) : nullptr);
    if (!object || (!text.empty() && !name(object.p, list, text)) || !place(object.p, list, at(map, startPpq)) ||
        !stretch(object.p, list, at(map, endPpq))) return Ref();
    return object;
}

std::vector<Chain> chainsOf(const List& list)
{
    std::vector<Chain> all;
    void* chains = static_cast<char*>(list.event) + S.chains;
    void* active = cb::at(list.event, S.activeChain);
    const int32_t count = cb::vcall<int32_t>(chains, S.listCount);
    for (int32_t i = 0; i < count; ++i) {
        void* from = cb::vcall<void*>(chains, S.listAt, i);
        if (!from) continue;
        Chain chain;
        chain.name = cb::fstringText(static_cast<char*>(from) + S.chainName);
        chain.active = from == active;
        const int32_t entries = cb::vcall<int32_t>(from, S.listCount);
        for (int32_t k = 0; k < entries; ++k)
            if (void* e = cb::vcall<void*>(from, S.listAt, k))
                if (void* section = cb::at(e, S.section))
                    chain.entries.push_back({ arrange::objectOfEvent(section), { -1, cb::at<int32_t>(e, S.repeats), cb::at<double>(e, S.fraction) } });
        all.push_back(std::move(chain));
    }
    return all;
}

int arrangerMode(const List& list)
{
    void* value = arrangerSwitch(list);
    return value ? cb::vcall<int32_t>(value, S.getInt) > 0 : -1;
}
bool setArrangerMode(const List& list, bool on)
{
    void* value = arrangerSwitch(list);
    if (!value) return false;
    cb::vcall<void>(value, S.setInt, static_cast<int32_t>(on));
    return arrangerMode(list) == (on ? 1 : 0);
}

} // namespace cucu::service::global
