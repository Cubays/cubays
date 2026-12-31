// The calls into Cubase of cubays.exp.arrange, over the interfaces Cubase offers its own import filters: the host context
// makes objects (IHostClasses), the project gives edit contexts, IProjectEdit runs the steps. Which interfaces and in
// which order follows johannhartmann/cubase-mcp (Apache-2.0), read as documentation; every slot, argument and ownership
// rule was read in Cubase's code (16.0.10.208).
#include <windows.h>
#include <algorithm>
#include <iterator>
#include <string_view>
#include <pluginterfaces/base/funknown.h>
#include "cubase.h"
#include "hooks.h"
#include "kept_walk.h"
#include "log.h"
#include "mixer_jobs.h"
#include "runtime.h"
#include "service_arrange_internal.h"
#include "service_curve.h"
#include "symbols.h"
#include "undo.h"

namespace cucu::service::arrange {

namespace {

constexpr GUID kHostClasses    { 0xEEC89683, 0x80DB, 0x4336, { 0x91, 0x77, 0x27, 0x3E, 0x13, 0x8A, 0x76, 0x3B } };
constexpr GUID kProjectEdit    { 0x7199C83A, 0x68C9, 0x40BF, { 0x9F, 0x14, 0x2D, 0xCD, 0xFF, 0x1A, 0x1C, 0xB3 } };   // the one with moveTrack
constexpr GUID kProjectEditCls { 0x3F322518, 0x90F4, 0x462A, { 0xB9, 0xE9, 0x53, 0x5C, 0x45, 0x4C, 0x26, 0x5E } };
constexpr GUID kProjectObject  { 0x744BD8D2, 0x5042, 0x4DB1, { 0xB1, 0x82, 0xEE, 0x91, 0x03, 0x92, 0x87, 0x74 } };
constexpr GUID kMidiPartCls    { 0x127806AF, 0x826D, 0x4B67, { 0xBB, 0x4E, 0x6A, 0x07, 0x48, 0xE3, 0x2B, 0xC3 } };
constexpr GUID kMidiNoteCls    { 0x838CF1B8, 0x1800, 0x4443, { 0x8C, 0xA7, 0x96, 0xB5, 0x3B, 0x9E, 0x12, 0x38 } };
constexpr GUID kMidiEvent      { 0x280D584E, 0x88EF, 0x43EC, { 0x90, 0x8F, 0x7C, 0x22, 0xAE, 0x69, 0x94, 0xFB } };

// Every slot this file calls, and the offsets it reads.
struct Slots {
    int32_t create, length, tempo, signature, context, newTrack;
    int32_t name, setName, start, setStart, end, setEnd, children, parent;
    int32_t next, first, commit, insert, remove, initContent;
    int32_t channel, setChannel, pitch, setPitch, velocity, setVelocity;
    int32_t bpmAt, toPpq, toSeconds, fixed, positionAt, barToPpq;
    int32_t muted, selected, priority, setPriority, setMuted, clone, locked, mayRemove, folderOf, folderMidi, playing, recording, topAction, topRedo, blocked, transport;
    int32_t projectIface, eventObject, track,document, setup, barOffset;
    int32_t contextIface, contextList, sublist;
    int32_t content, listFormat, refCount, streamSize, streamData, streamLength;
    int32_t values, valueGet, valueSet, ofController, ofPolyPressure, ofAfterTouch, ofPitchBend, curvePoint;
} S;

constexpr SlotNeed<Slots> kNeeds[] = {
    { &Slots::create,      "IHostClasses.vslot.createInstance",  ".?AVLocalHostClasses@Steinberg@@", 0x10, "LocalHostClasses::createInstance" },
    { &Slots::length,      "IProject.vslot.getLength",           ".?AVMRoot@Steinberg@@", 0x98, "MRoot::projectLength" },
    { &Slots::tempo,       "IProject.vslot.getTempoTrack",       ".?AVMRoot@Steinberg@@", 0x98, "MRoot::projectTempoTrack" },
    { &Slots::signature,   "IProject.vslot.getSignatureTrack",   ".?AVMRoot@Steinberg@@", 0x98, "MRoot::projectSignatureTrack" },
    { &Slots::context,     "IProject.vslot.editContext",         ".?AVMRoot@Steinberg@@", 0x98, "MRoot::projectEditContext" },
    { &Slots::newTrack,    "IProject.vslot.createTrack",         ".?AVMRoot@Steinberg@@", 0x98, "MRoot::projectCreateTrack" },
    { &Slots::name,        "IProjectObject.vslot.getName",       ".?AVMMidiTrackEvent@Steinberg@@", 0x20, "MEvent::objectName" },
    { &Slots::setName,     "IProjectObject.vslot.setName",       ".?AVMMidiTrackEvent@Steinberg@@", 0x20, "MEvent::objectSetName" },
    { &Slots::setName,     "IProjectObject.vslot.setName",       ".?AVMInstrumentTrackEvent@Steinberg@@", 0x20, "MEvent::objectSetName" },
    { &Slots::setName,     "IProjectObject.vslot.setName",       ".?AVMAudioTrackEvent@Steinberg@@", 0x20, "MEvent::objectSetName" },
    { &Slots::setName,     "IProjectObject.vslot.setName",       ".?AVMDeviceTrackEvent@Steinberg@@", 0x20, "MEvent::objectSetName" },
    { &Slots::setName,     "IProjectObject.vslot.setName",       ".?AVMSamplerTrackEvent@Steinberg@@", 0x20, "MEvent::objectSetName" },
    { &Slots::setName,     "IProjectObject.vslot.setName",       ".?AVMFolderTrack@Steinberg@@", 0x20, "MFolderTrack::objectSetName" },
    { &Slots::setName,     "IProjectObject.vslot.setName",       ".?AVMDrumTrackEvent@DrumTrack@Steinberg@@", 0x20, "MEvent::objectSetName" },
    { &Slots::setName,     "IProjectObject.vslot.setName",       ".?AVMMidiPartEvent@Steinberg@@", 0x20, "MEvent::objectSetName" },
    { &Slots::start,       "IProjectObject.vslot.getStart",      ".?AVMMidiPartEvent@Steinberg@@", 0x20, "MEvent::objectStart" },
    { &Slots::start,       "IProjectObject.vslot.getStart",      ".?AVMMidiNote@Steinberg@@", 0x20, "MEvent::objectStart" },
    { &Slots::setStart,    "IProjectObject.vslot.setStart",      ".?AVMMidiPartEvent@Steinberg@@", 0x20, "MEvent::objectSetStart" },
    { &Slots::setStart,    "IProjectObject.vslot.setStart",      ".?AVMMidiNote@Steinberg@@", 0x20, "MEvent::objectSetStart" },
    { &Slots::end,         "IProjectObject.vslot.getEnd",        ".?AVMMidiPartEvent@Steinberg@@", 0x20, "MEvent::objectEnd" },
    { &Slots::end,         "IProjectObject.vslot.getEnd",        ".?AVMMidiNote@Steinberg@@", 0x20, "MEvent::objectEnd" },
    { &Slots::setEnd,      "IProjectObject.vslot.setEnd",        ".?AVMMidiPartEvent@Steinberg@@", 0x20, "MEvent::objectSetEnd" },
    { &Slots::setEnd,      "IProjectObject.vslot.setEnd",        ".?AVMMidiNote@Steinberg@@", 0x20, "MEvent::objectSetEnd" },
    { &Slots::children,    "IProjectObject.vslot.getChildren",   ".?AVMMidiTrackEvent@Steinberg@@", 0x20, "MEvent::objectChildren" },
    { &Slots::children,    "IProjectObject.vslot.getChildren",   ".?AVMMidiPartEvent@Steinberg@@", 0x20, "MEvent::objectChildren" },
    { &Slots::children,    "IProjectObject.vslot.getChildren",   ".?AVMFolderTrack@Steinberg@@", 0x20, "MEvent::objectChildren" },
    { &Slots::children,    "IProjectObject.vslot.getChildren",   ".?AVMRoot@Steinberg@@", 0x20, "MEvent::objectChildren" },
    { &Slots::parent,      "IProjectObject.vslot.getParent",     ".?AVMMidiTrackEvent@Steinberg@@", 0x20, "MEvent::objectParent" },
    { &Slots::next,        "IProjectIterator.vslot.next",        ".?AVMListAccessor@Steinberg@@", 0x10, "MAccessor::next" },
    { &Slots::next,        "IProjectIterator.vslot.next",        ".?AVMArrayAccessor@Steinberg@@", 0x10, "MAccessor::next" },
    { &Slots::first,       "IProjectIterator.vslot.first",       ".?AVMListAccessor@Steinberg@@", 0x10, "MListAccessor::first" },
    { &Slots::first,       "IProjectIterator.vslot.first",       ".?AVMArrayAccessor@Steinberg@@", 0x10, "MArrayAccessor::first" },
    { &Slots::commit,      "IProjectEdit.vslot.commit",          ".?AVPProjectEdit@Steinberg@@", 0x10, "PProjectEdit::commit" },
    { &Slots::insert,      "IProjectEdit.vslot.insert",          ".?AVPProjectEdit@Steinberg@@", 0x10, "PProjectEdit::insert" },
    { &Slots::remove,      "IProjectEdit.vslot.remove",          ".?AVPProjectEdit@Steinberg@@", 0x10, "PProjectEdit::remove" },
    { &Slots::initContent, "IMidiPart.vslot.initContent",        ".?AVMMidiPartEvent@Steinberg@@", 0x68, "MMidiPartEvent::initContent" },
    { &Slots::channel,     "IMidiEvent.vslot.getChannel",        ".?AVMMidiNote@Steinberg@@", 0x40, "MMidiNote::getChannel" },
    { &Slots::setChannel,  "IMidiEvent.vslot.setChannel",        ".?AVMMidiNote@Steinberg@@", 0x40, "MMidiNote::setChannel" },
    { &Slots::pitch,       "IMidiEvent.vslot.getPitch",          ".?AVMMidiNote@Steinberg@@", 0x40, "MMidiNote::getPitch" },
    { &Slots::setPitch,    "IMidiEvent.vslot.setPitch",          ".?AVMMidiNote@Steinberg@@", 0x40, "MMidiNote::setPitch" },
    { &Slots::velocity,    "IMidiEvent.vslot.getVelocity",       ".?AVMMidiNote@Steinberg@@", 0x40, "MMidiNote::getVelocity" },
    { &Slots::setVelocity, "IMidiEvent.vslot.setVelocity",       ".?AVMMidiNote@Steinberg@@", 0x40, "MMidiNote::setVelocity" },
    { &Slots::bpmAt,       "ITempoTrack.vslot.getTempoAt",       ".?AVMTempoTrackEvent@Steinberg@@", 0x1A8, "MTempoTrackEvent::tempoAt" },
    { &Slots::toPpq,       "ITempoTrack.vslot.secondsToPpq",     ".?AVMTempoTrackEvent@Steinberg@@", 0x1A8, "MTempoTrackEvent::secondsToPpq" },
    { &Slots::toSeconds,   "ITempoTrack.vslot.ppqToSeconds",     ".?AVMTempoTrackEvent@Steinberg@@", 0x1A8, "MTempoTrackEvent::ppqToSeconds" },
    { &Slots::fixed,       "ITempoTrack.vslot.isFixed",          ".?AVMTempoTrackEvent@Steinberg@@", 0x1A8, "MTempoTrackEvent::isFixed" },
    { &Slots::positionAt,  "ISignatureTrack.vslot.positionAt",   ".?AVMSignatureTrackEvent@Steinberg@@", 0x1A8, "MSignatureTrackEvent::positionAt" },
    { &Slots::barToPpq,    "ISignatureTrack.vslot.barToPpq",     ".?AVMSignatureTrackEvent@Steinberg@@", 0x1A8, "MSignatureTrackEvent::barToPpq" },
    { &Slots::muted,       "MEvent.vslot.isMuted",               ".?AVMMidiPartEvent@Steinberg@@", 0, "MEvent::isMuted" },
    { &Slots::muted,       "MEvent.vslot.isMuted",               ".?AVMMidiNote@Steinberg@@", 0, "MEvent::isMuted" },
    { &Slots::selected,    "MEvent.vslot.isSelected",            ".?AVMMidiPartEvent@Steinberg@@", 0, "MEvent::isSelected" },
    { &Slots::selected,    "MEvent.vslot.isSelected",            ".?AVMMidiNote@Steinberg@@", 0, "MEvent::isSelected" },
    { &Slots::priority,    "MEvent.vslot.getPriority",           ".?AVMAudioEvent@Steinberg@@", 0, "MAudioEvent::priority" },
    { &Slots::priority,    "MEvent.vslot.getPriority",           ".?AVMAudioPartEvent@Steinberg@@", 0, "MAudioPartEvent::priority" },
    { &Slots::setPriority, "MEvent.vslot.setPriority",           ".?AVMAudioEvent@Steinberg@@", 0, "MAudioEvent::setPriority" },
    { &Slots::setPriority, "MEvent.vslot.setPriority",           ".?AVMAudioPartEvent@Steinberg@@", 0, "MAudioPartEvent::setPriority" },
    { &Slots::setMuted,    "IProjectObject.vslot.setMuted",      ".?AVMMidiPartEvent@Steinberg@@", 0x20, "MEvent::objectSetMuted" },
    { &Slots::clone,       "MMidiPartEvent.vslot.clone",         ".?AVMMidiPartEvent@Steinberg@@", 0, "MMidiPartEvent::clone" },
    { &Slots::locked,      "MEvent.vslot.isEditLocked",          ".?AVMMidiPartEvent@Steinberg@@", 0, "MEvent::isEditLocked" },
    { &Slots::locked,      "MEvent.vslot.isEditLocked",          ".?AVMMidiNote@Steinberg@@", 0, "MEvent::isEditLocked" },
    { &Slots::locked,      "MEvent.vslot.isEditLocked",          ".?AVMMidiTrackEvent@Steinberg@@", 0, "MTrackEvent::isEditLocked" },
    { &Slots::locked,      "MEvent.vslot.isEditLocked",          ".?AVMDeviceTrackEvent@Steinberg@@", 0, "MTrackEvent::isEditLocked" },
    { &Slots::locked,      "MEvent.vslot.isEditLocked",          ".?AVMFolderTrack@Steinberg@@", 0, "MTrackEvent::isEditLocked" },
    { &Slots::locked,      "MEvent.vslot.isEditLocked",          ".?AVMInstrumentTrackEvent@Steinberg@@", 0, "MAudioTrackEvent::isEditLocked" },
    { &Slots::locked,      "MEvent.vslot.isEditLocked",          ".?AVMAudioTrackEvent@Steinberg@@", 0, "MAudioTrackEvent::isEditLocked" },
    { &Slots::mayRemove,   "MTrackEvent.vslot.mayRemove",        ".?AVMMidiTrackEvent@Steinberg@@", 0, "MTrackEvent::mayRemove" },
    { &Slots::mayRemove,   "MTrackEvent.vslot.mayRemove",        ".?AVMInstrumentTrackEvent@Steinberg@@", 0, "MTrackEvent::mayRemove" },
    { &Slots::mayRemove,   "MTrackEvent.vslot.mayRemove",        ".?AVMAudioTrackEvent@Steinberg@@", 0, "MTrackEvent::mayRemove" },
    { &Slots::mayRemove,   "MTrackEvent.vslot.mayRemove",        ".?AVMDeviceTrackEvent@Steinberg@@", 0, "MDeviceTrackEvent::mayRemove" },
    { &Slots::mayRemove,   "MTrackEvent.vslot.mayRemove",        ".?AVMFolderTrack@Steinberg@@", 0, "MFolderTrack::mayRemove" },
    { &Slots::folderOf,    "FolderGroupService.vslot.folderOfChannel", ".?AUFolderGroupServiceImpl@Detail@Services@FolderGroup@Steinberg@@", 0, "FolderGroupService::folderOfChannel" },
    { &Slots::folderMidi,  "FolderGroupService.vslot.isFolderMidi", ".?AUFolderGroupServiceImpl@Detail@Services@FolderGroup@Steinberg@@", 0, "FolderGroupService::isFolderMidi" },
    { &Slots::playing,     "TGTransport.vslot.isPlaying",        ".?AVTGTransport@Transport@Steinberg@@", 0, "TGTransport::isPlaying" },
    { &Slots::recording,   "TGTransport.vslot.isRecording",      ".?AVTGTransport@Transport@Steinberg@@", 0, "TGTransport::isRecording" },
    { &Slots::topAction,   "IUndoManager.vslot.getTopAction",    ".?AVGUndoManager@Steinberg@@", 0x10, "GUndoManager::nextUndoAction" },
    { &Slots::topRedo,     "IUndoManager.vslot.getTopRedo",      ".?AVGUndoManager@Steinberg@@", 0x10, "GUndoManager::nextRedoAction" },
    { &Slots::blocked,     "IUndoManager.vslot.isBlocked",       ".?AVGUndoManager@Steinberg@@", 0x10, "GUndoManager::isBlocked" },
    { &Slots::content,     "MPartEvent.vslot.getContent",        ".?AVMMidiPartEvent@Steinberg@@", 0, "MPartEvent::content" },
    { &Slots::listFormat,  "MListNode.vslot.timeFormat",         ".?AVMMidiPart@Steinberg@@", 0, "MListNode::timeFormat" },
    { &Slots::valueGet,    "MidiEventValues.vslot.get",          ".?AU?$HRValueInterfaceImpl@VMMidiEvent@Steinberg@@@Midi@Steinberg@@", 0, "MMidiEvent::value" },
    { &Slots::valueSet,    "MidiEventValues.vslot.set",          ".?AU?$HRValueInterfaceImpl@VMMidiEvent@Steinberg@@@Midi@Steinberg@@", 0, "MMidiEvent::setValue" },
};
// The events of a part that are controllers. In every slot used of a note they have the same functions as a note.
struct ControllerClass { uint8_t kind; const char* name; const char* rtti; GUID cls; int32_t Slots::*value; };
constexpr const char* kNoteRtti = ".?AVMMidiNote@Steinberg@@";
constexpr ControllerClass kControllers[] = {
    { CU_ARR_CTL_CC,            "MMidiController",    ".?AVMMidiController@Steinberg@@",
      { 0xFDFDD528, 0x39AC, 0x4721, { 0x8A, 0xE5, 0x61, 0xE2, 0xFC, 0xF7, 0xFF, 0x81 } }, &Slots::ofController },
    { CU_ARR_CTL_PITCH_BEND,    "MMidiPitchBend",     ".?AVMMidiPitchBend@Steinberg@@",
      { 0xDECCA729, 0x42C7, 0x4C79, { 0xBE, 0xEC, 0x58, 0xCC, 0xD3, 0x6A, 0xFD, 0xAF } }, &Slots::ofPitchBend },
    { CU_ARR_CTL_AFTERTOUCH,    "MMidiAfterTouch",    ".?AVMMidiAfterTouch@Steinberg@@",
      { 0x5B18C5B6, 0x6C2E, 0x45EA, { 0xBF, 0x6A, 0x17, 0x3E, 0x5D, 0x3F, 0xC6, 0xC3 } }, &Slots::ofAfterTouch },
    { CU_ARR_CTL_POLY_PRESSURE, "MMidiPolyPressure",  ".?AVMMidiPolyPressure@Steinberg@@",
      { 0x2A5B2CA7, 0x4958, 0x44B1, { 0x95, 0x19, 0x79, 0x05, 0xD8, 0x15, 0x76, 0x7B } }, &Slots::ofPolyPressure },
    { CU_ARR_CTL_PROGRAM,       "MMidiProgramChange", ".?AVMMidiProgramChange@Steinberg@@",   // its number is the first data byte
      { 0x353F16A7, 0x41F6, 0x4D4F, { 0xB3, 0xFF, 0x74, 0xED, 0xC2, 0xAF, 0xD3, 0xFD } }, nullptr },
};
struct Field { int32_t Slots::*slot; const char* offset; };
constexpr Field kFields[] = {
    { &Slots::transport, "LegoContext.vslot.getTransport" }, { &Slots::projectIface, "MRoot.projectIface" },
    { &Slots::eventObject, "MEvent.projectObject" }, { &Slots::track, "MTrackEvent.track" },{ &Slots::document, "MRoot.document" },
    { &Slots::contextIface, "MEditContext.iface" }, { &Slots::contextList, "MContext.list" }, { &Slots::sublist, "MEvent.vslot.getSublist" },
    { &Slots::setup, "PArrangement.setup" }, { &Slots::barOffset, "PArrangeSetup.barOffset" },
    { &Slots::refCount, "FObject.refCount" }, { &Slots::streamSize, "FMemoryStream.objectSize" },
    { &Slots::streamData, "FMemoryStream.data" }, { &Slots::streamLength, "FMemoryStream.size" },
    { &Slots::values, "MMidiEvent.values" }, { &Slots::ofController, "MidiEventValues.kind.controller" },
    { &Slots::ofPolyPressure, "MidiEventValues.kind.polyPressure" }, { &Slots::ofAfterTouch, "MidiEventValues.kind.afterTouch" },
    { &Slots::ofPitchBend, "MidiEventValues.kind.pitchBend" }, { &Slots::curvePoint, "MMidiEvent.curvePoint" },
};

bool done(int32_t result) { return result == Steinberg::kResultOk; }

bool setName(void* object, void* context, const std::u16string& name, void* edit)
{
    return done(cb::vcall<int32_t>(object, S.setName, context, name.c_str(), edit));
}
bool setStart(void* object, void* context, double seconds, void* edit)
{
    return done(cb::vcall<int32_t>(object, S.setStart, context, seconds, edit));
}
bool setEnd(void* object, void* context, double seconds, void* edit)
{
    return done(cb::vcall<int32_t>(object, S.setEnd, context, seconds, edit));
}
bool setNoteValues(void* midi, void* context, const CuArrNote& n, uint32_t fields, void* edit)
{
    auto set = [&](uint32_t field, int32_t slot, int32_t v) {
        return !(fields & field) || done(cb::vcall<int32_t>(midi, slot, context, v, edit));
    };
    return set(CU_ARR_NOTE_PITCH, S.setPitch, n.pitch) && set(CU_ARR_NOTE_VELOCITY, S.setVelocity, n.velocity) &&
           set(CU_ARR_NOTE_CHANNEL, S.setChannel, n.channel);
}

const ControllerClass* controllerClassOf(void* object)
{
    const std::string name = cb::className(eventOfObject(object));
    for (const ControllerClass& c : kControllers)
        if (name == c.name) return &c;
    return nullptr;
}

} // namespace

Ref query(void* iface, const GUID& iid)
{
    void* out = nullptr;
    auto* unk = static_cast<Steinberg::FUnknown*>(iface);
    if (!unk || unk->queryInterface(reinterpret_cast<const Steinberg::int8*>(&iid), &out) != Steinberg::kResultOk) return Ref();
    return Ref(out);
}

Ref createInstance(const GUID& cls)
{
    Ref classes = query(hostContext(), kHostClasses);
    void* out = nullptr;
    if (!classes || cb::vcall<uint8_t>(classes.p, S.create, &cls, &out) != 0) return Ref();
    return Ref(out);
}

Ref::~Ref() { if (p) release(p); }
void release(void* object) { static_cast<Steinberg::FUnknown*>(object)->release(); }

// ------------------------------------------------------------------ start
// The destructor that those of all events end in. The object is half gone already.
static void (__fastcall* g_eventDtor)(void*);
static void __fastcall hkEventDtor(void* event)
{
    g_arr.ids.ended(objectOfEvent(event));
    g_eventDtor(event);
}

static bool watchEvents(std::string& why)
{
    static const bool watched = [] {
        const hooks::HookSpec spec{ sym::get("MEvent::dtor"), reinterpret_cast<void*>(&hkEventDtor), reinterpret_cast<void**>(&g_eventDtor), "MEvent::dtor" };
        return hooks::installCoreBatch(&spec, 1, CU_SVC_ARRANGE_NAME, /*keepOnExit=*/false);
    }();
    if (!watched) why = "the end of an event cannot be watched";
    return watched;
}

bool resolveHost(std::string& why)
{
    std::vector<const char*> symbols{ "Lego::components", "PAudioDevice::anyRecording", "gFolderGroupService", "FObject::writeXml", "MRoot::editContext",
                                      "FMemoryStream::ctor", "FMemoryStream::setSize", "FMemoryStream::dtor", "MListNode::nextPriority",
                                      "MEvent::dtor" };
    for (const auto& n : kNeeds) symbols.push_back(n.fn);
    if (!sym::allResolved(symbols.data(), symbols.size(), why)) { why = "missing symbols: " + why; return false; }
    if (!undo::available()) { why = "no Edit History on this build"; return false; }
    if (!cb::trackWalkAvailable()) { why = "no track list on this build"; return false; }
    if (dialogOpen() < 0 || popupOpen() < 0) { why = "no test for an open dialog or list on this build"; return false; }
    if (!query(hostContext(), kHostClasses)) { why = "Cubase's host context has no IHostClasses"; return false; }

    for (const Field& f : kFields)
        if (!requireOff(f.offset, S.*f.slot, why)) return false;
    std::vector<SlotNeed<Slots>> needs(std::begin(kNeeds), std::end(kNeeds));
    for (const ControllerClass& c : kControllers)
        for (SlotNeed<Slots> n : kNeeds)
            if (std::string_view(n.cls) == kNoteRtti) { n.cls = c.rtti; needs.push_back(n); }
    if (!resolveSlots(S, needs.data(), needs.size(), why) || !curve::resolve(why) || !resolveVersions(why) || !resolveNewTrack(why) ||
        !resolveMove(why) || !resolveTree(why) || !watchEvents(why) || !mixer_jobs::resolve(why)) return false;
    resolvePieces();
    return true;
}

// ------------------------------------------------------------------ project
void* activeProject()
{
    void* root = cb::activeRoot();
    return root ? static_cast<char*>(root) + S.projectIface : nullptr;
}

static bool transportIs(int32_t slot)
{
    void* components = sym::fn<void*(__fastcall*)()>("Lego::components")();
    void* transport = components ? cb::vcall<void*>(components, S.transport) : nullptr;
    return transport && cb::vcall<uint8_t>(transport, slot) != 0;
}
bool playing() { return transportIs(S.playing); }
// The audio device alone does not see a recording on MIDI tracks only.
bool recording() { return transportIs(S.recording) || sym::fn<uint8_t(__fastcall*)()>("PAudioDevice::anyRecording")() != 0; }

void* tempoTrackOf(void* project) { return cb::vcall<void*>(project, S.tempo); }
void* signatureTrackOf(void* project) { return cb::vcall<void*>(project, S.signature); }
bool tempoFixed(void* project) { return cb::vcall<uint8_t>(tempoTrackOf(project), S.fixed) != 0; }
double projectEndSeconds(void* project) { return cb::vcall<double>(project, S.length); }
double projectEndPpq(void* project) { return snapTicks(CubaseTimeMap(project).toTicks(projectEndSeconds(project))) / kTicks; }

void* arrangement()
{
    void* root = cb::activeRoot();
    void* document = root ? cb::at(root, S.document) : nullptr;
    return document && cb::className(document) == "PArrangement" ? document : nullptr;
}

// ------------------------------------------------------------------ positions
CubaseTimeMap::CubaseTimeMap(void* project)
    : tempo_(tempoTrackOf(project)), signature_(signatureTrackOf(project)) {}

SigPosition CubaseTimeMap::sigAt(double ticks)
{
    // What positionAt fills: the bar and beat of the position, and the signature event it is under.
    struct Position {
        int64_t barStart, nextBar, bar;
        int32_t beat, pad;
        double  tick;
        int64_t signatureStart, signatureEnd;
        int16_t num, den;
        int32_t pad2;
    } p{};
    cb::vcall<void>(signature_, S.positionAt, ticks, &p);
    return { p.bar, p.beat, p.tick, p.num, p.den };
}
double CubaseTimeMap::barToTicks(int64_t bar, int32_t beat, double tick) { return cb::vcall<double>(signature_, S.barToPpq, bar, beat, tick); }
double CubaseTimeMap::toSeconds(double ticks) { return cb::vcall<double>(tempo_, S.toSeconds, ticks); }
double CubaseTimeMap::toTicks(double seconds) { return cb::vcall<double>(tempo_, S.toPpq, seconds); }
double CubaseTimeMap::bpmAt(double ticks) { return cb::vcall<float>(tempo_, S.bpmAt, ticks); }
int32_t CubaseTimeMap::firstBar()
{
    void* tracks = arrangement();
    void* setup = tracks ? cb::at(tracks, S.setup) : nullptr;
    return 1 + (setup ? cb::at<int32_t>(setup, S.barOffset) : 0);
}

// ------------------------------------------------------------------ objects
void* objectOfEvent(void* event) { return static_cast<char*>(event) + S.eventObject; }
void* eventOfObject(void* object) { return static_cast<char*>(object) - S.eventObject; }
Ref projectObject(void* iface) { return query(iface, kProjectObject); }

std::vector<void*> childrenOf(void* object)
{
    std::vector<void*> all;
    Ref it(cb::vcall<void*>(object, S.children));
    if (!it) return all;
    cb::vcall<void>(it.p, S.first);
    while (void* child = cb::vcall<void*>(it.p, S.next)) all.push_back(child);
    return all;
}

// Cubase answers with a context that is still in use, an editor's for instance, before it makes one. Such a context of a track
// still has the old list after a switch of its version (0x27B4B00 gives the track another one), and would put a part into the
// version that is not active. One of a part counts from where the part was until Cubase's next update: in an edit that moves
// the part, its notes would be read and written off by that distance. A new one has the list and the place of now.
Ref newContextFor(void* project, void* object)
{
    void* fresh = sym::fn<void*(__fastcall*)(void*, void*, uint8_t)>("MRoot::editContext")(static_cast<char*>(project) - S.projectIface, eventOfObject(object), 0);
    return Ref(fresh ? static_cast<char*>(fresh) + S.contextIface : nullptr);
}

Ref contextFor(void* project, void* objectOrNull)
{
    Ref context(cb::vcall<void*>(project, S.context, objectOrNull));
    if (!context || !objectOrNull) return context;
    void* event = eventOfObject(objectOrNull);
    if (!isPart(objectOrNull) && cb::at(static_cast<char*>(context.p) - S.contextIface, S.contextList) == cb::vcall<void*>(event, S.sublist)) return context;
    return newContextFor(project, objectOrNull);
}

// Where events overlap, the one with the highest priority is heard and seen. Cubase gives this one to what it copies or imports.
bool putOnTop(void* object, const Ref& trackContext)
{
    void* const list = cb::at(static_cast<char*>(trackContext.p) - S.contextIface, S.contextList);
    const int32_t top = sym::fn<int32_t(__fastcall*)(void*)>("MListNode::nextPriority")(list);
    void* const event = eventOfObject(object);
    cb::vcall<void>(event, S.setPriority, top);
    return cb::vcall<int32_t>(event, S.priority) == top;
}

void* folderOf(void* track)
{
    void* parent = cb::vcall<void*>(track, S.parent);
    return parent && isFolder(parent) ? parent : nullptr;
}

Ref contextOfTrackList(void* project, void* track) { return contextFor(project, folderOf(track)); }

std::vector<void*> tracksBeside(void* project, void* track)
{
    if (void* folder = folderOf(track)) return childrenOf(folder);
    const Ref top = projectObject(project);
    return top ? childrenOf(top.p) : std::vector<void*>{};
}

bool isPart(void* object) { return cb::className(eventOfObject(object)) == "MMidiPartEvent"; }
bool isNote(void* object) { return cb::className(eventOfObject(object)) == "MMidiNote"; }
bool isFolder(void* object) { return cb::className(eventOfObject(object)) == "MFolderTrack"; }

tracks::Kind kindOfTrack(void* trackEvent)
{
    void* device = cb::trackDeviceNode(trackOf(trackEvent));
    return tracks::classify(cb::className(trackEvent), device ? cb::className(device) : std::string());
}

void* trackOf(void* trackEvent) { return cb::at(trackEvent, S.track); }

std::vector<void*> allTracks(void* project)
{
    static kept::List<void*> last;
    std::vector<void*> all;
    if (last.get(project, all)) return all;
    const Ref top = projectObject(project);
    if (top) all = childrenOf(top.p);
    for (size_t i = 0; i < all.size(); ++i)
        if (isFolder(all[i])) {
            const std::vector<void*> in = childrenOf(all[i]);
            all.insert(all.end(), in.begin(), in.end());
        }
    last.put(project, all);
    return all;
}

bool isMuted(void* object) { return cb::vcall<uint8_t>(eventOfObject(object), S.muted) != 0; }
bool isSelected(void* object) { return cb::vcall<uint8_t>(eventOfObject(object), S.selected) != 0; }
bool isLocked(void* object) { return cb::vcall<uint8_t>(eventOfObject(object), S.locked) != 0; }

bool mayDeleteTrack(void* track)
{
    return cb::vcall<uint8_t>(eventOfObject(track), S.mayRemove, 0) != 0 && !belongsToFolder(track);
}

bool belongsToFolder(void* track)
{
    void* event = eventOfObject(track);
    // Cubase's own object, or its stand-in that answers no to everything.
    void* folders = *reinterpret_cast<void**>(sym::get("gFolderGroupService"));
    return !folders || cb::vcall<void*>(folders, S.folderOf, event) || cb::vcall<uint8_t>(folders, S.folderMidi, event);
}

std::string nameOf(void* object)
{
    const auto* text = cb::vcall<const wchar_t*>(object, S.name);
    return text ? narrow(text) : std::string();
}

Span spanOf(TimeMap& map, void* object, void* context)
{
    return { snapTicks(map.toTicks(cb::vcall<double>(object, S.start, context))) / kTicks,
             snapTicks(map.toTicks(cb::vcall<double>(object, S.end, context))) / kTicks };
}

void readNote(TimeMap& map, void* object, void* context, CuArrNote& out)
{
    const Span span = spanOf(map, object, context);
    out.startPpq = span.start;
    out.lengthPpq = snapTicks((span.end - span.start) * kTicks) / kTicks;
    out.flags = static_cast<uint8_t>((isMuted(object) ? CU_ARR_NOTE_MUTED : 0) | (isSelected(object) ? CU_ARR_NOTE_SELECTED : 0));
    out.reserved = 0;
    if (Ref midi = query(object, kMidiEvent)) {
        out.pitch = static_cast<uint8_t>(cb::vcall<uint16_t>(midi.p, S.pitch));
        out.velocity = cb::vcall<uint8_t>(midi.p, S.velocity);
        out.channel = cb::vcall<uint8_t>(midi.p, S.channel);
    }
}

bool isController(void* object) { return controllerClassOf(object) != nullptr; }

bool readController(TimeMap& map, void* object, void* context, CuArrController& out)
{
    const ControllerClass* c = controllerClassOf(object);
    const Ref midi = c ? query(object, kMidiEvent) : Ref();
    if (!midi) return false;
    out = {};
    out.kind = c->kind;
    out.positionPpq = snapTicks(map.toTicks(cb::vcall<double>(object, S.start, context))) / kTicks;
    out.channel = cb::vcall<uint8_t>(midi.p, S.channel);
    const uint16_t data = cb::vcall<uint16_t>(midi.p, S.pitch);
    if (hasNumber(c->kind)) out.number = data;
    if (c->value) {
        cb::vcall<void*>(static_cast<char*>(eventOfObject(object)) + S.values, S.valueGet, &out.exact, S.*c->value);
        out.value = valueOf(c->kind, out.exact);
        if (exactOf(c->kind, out.value) != out.exact) out.flags |= CU_ARR_CTL_EXACT;
        const curve::Shape shape = curve::shapeOf(static_cast<char*>(eventOfObject(object)) + S.curvePoint);
        if (shape.kind == curve::Kind::Line) out.flags |= CU_ARR_CTL_RAMP;
        if (shape.kind == curve::Kind::Curved) {
            out.flags |= CU_ARR_CTL_CURVED;
            out.curveX = shape.x;
            out.curveY = shape.y;
            out.curveWeight = shape.weight;
        }
    } else {
        out.value = data;
    }
    out.flags |= (isMuted(object) ? CU_ARR_CTL_MUTED : 0) | (isSelected(object) ? CU_ARR_CTL_SELECTED : 0);
    return true;
}

// ------------------------------------------------------------------ all that Cubase would save of an object
constexpr int64_t kRoom = 48 << 20;       // the XML of more than 100000 events; only what is written to is really used

bool writeXml(void* object, std::string& xml)
{
    xml.clear();
    std::vector<std::max_align_t> memory(static_cast<size_t>(S.streamSize) / sizeof(std::max_align_t) + 1);
    void* stream = memory.data();
    sym::fn<void*(__fastcall*)(void*, int32_t)>("FMemoryStream::ctor")(stream, 1);
    // By itself the stream grows by 4 KB each time and copies all of it: seconds for a part with 20000 events. Room first, then
    // as good as empty again (0 would give the room back); writing begins at the first byte.
    const auto setSize = sym::fn<void(__fastcall*)(void*, int64_t)>("FMemoryStream::setSize");
    setSize(stream, kRoom);
    setSize(stream, 1);
    const bool written = sym::fn<uint8_t(__fastcall*)(void*, const char*, void*)>("FObject::writeXml")(stream, "Object", eventOfObject(object)) != 0;
    const char* data = cb::at<const char*>(stream, S.streamData);
    const int64_t length = cb::at<int64_t>(stream, S.streamLength);
    if (written && data && length > 0) xml.assign(data, static_cast<size_t>(length));
    sym::fn<void*(__fastcall*)(void*, uint32_t)>("FMemoryStream::dtor")(stream, 0);
    return !xml.empty();
}
void* contentOf(void* part) { return cb::vcall<void*>(eventOfObject(part), S.content); }
// Cubase's own test before a dragged part goes onto another track (0x2EA43A0), which converts the content when it fails.
Verdict checkTimeBase(void* part, void* track)
{
    void* list = cb::vcall<void*>(eventOfObject(track), S.sublist);
    if (!list) return refuse(CU_ARR_FAILED, -1, "Cubase did not open the track");
    return logic::checkTimeBase(*cb::vcall<TimeFormat*>(contentOf(part), S.listFormat), *cb::vcall<TimeFormat*>(list, S.listFormat));
}
int32_t holdersOf(void* content) { return cb::at<int32_t>(content, S.refCount); }
bool hasVersions(void* track) { return versionCount(track) > 1; }

// ------------------------------------------------------------------ edits
ProjectEdit::ProjectEdit()
{
    Ref edit = createInstance(kProjectEditCls);
    edit_ = query(edit.p, kProjectEdit);
}

bool ProjectEdit::insert(void* context, Ref& object)
{
    if (!done(cb::vcall<int32_t>(edit_.p, S.insert, context, object.p))) return false;
    object.p = nullptr;
    return true;
}
bool ProjectEdit::remove(void* context, void* object) { return done(cb::vcall<int32_t>(edit_.p, S.remove, context, object)); }
bool ProjectEdit::setName(void* object, void* context, const std::u16string& name) { return arrange::setName(object, context, name, edit_.p); }
bool ProjectEdit::setStart(void* object, void* context, double seconds) { return arrange::setStart(object, context, seconds, edit_.p); }
bool ProjectEdit::setEnd(void* object, void* context, double seconds) { return arrange::setEnd(object, context, seconds, edit_.p); }
bool ProjectEdit::setMuted(void* object, void* context, bool muted)
{
    return done(cb::vcall<int32_t>(object, S.setMuted, context, static_cast<uint8_t>(muted), edit_.p));
}
bool ProjectEdit::setNote(void* object, void* context, const CuArrNote& n, uint32_t fields)
{
    Ref midi = query(object, kMidiEvent);
    return midi && setNoteValues(midi.p, context, n, fields, edit_.p);
}
void ProjectEdit::commit(void* project) { cb::vcall<void>(edit_.p, S.commit, project, u"Edit"); }   // the title of a step in a group: never shown

Ref makeTrack(void* project, const char* className)
{
    Ref track(cb::vcall<void*>(project, S.newTrack, className));
    return query(track.p, kProjectObject);
}
bool setNewName(void* object, void* listContext, const std::u16string& name) { return setName(object, listContext, name, nullptr); }

Ref newPart(TimeMap& map, void* track, void* trackContext, const Span& span, const std::u16string& name)
{
    Ref part = createInstance(kMidiPartCls);
    Ref object = query(part.p, kProjectObject);
    // The track, not the part itself: the content takes the time format (musical or linear) of what is given here.
    if (!object || !done(cb::vcall<int32_t>(part.p, S.initContent, static_cast<void*>(nullptr), track))) return Ref();
    if (!name.empty() && !setName(object.p, trackContext, name, nullptr)) return Ref();
    if (!setStart(object.p, trackContext, map.toSeconds(span.start * kTicks), nullptr) ||
        !setEnd(object.p, trackContext, map.toSeconds(span.end * kTicks), nullptr)) return Ref();
    return object;
}

Ref copyOfPart(TimeMap& map, void* part, void* trackContext, double startPpq, bool shared)
{
    // 0: content of its own, 2: the same. The copy comes with one reference, on the class itself.
    Ref copy(cb::vcall<void*>(eventOfObject(part), S.clone, static_cast<int32_t>(shared ? 2 : 0)));
    Ref object = query(copy.p, kProjectObject);
    if (!object || !setStart(object.p, trackContext, map.toSeconds(startPpq * kTicks), nullptr)) return Ref();
    return object;
}

Ref newNote(TimeMap& map, void* partContext, const CuArrNote& n)
{
    Ref midi = createInstance(kMidiNoteCls);
    Ref object = query(midi.p, kProjectObject);
    if (!object || !setNoteValues(midi.p, partContext, n, kAllNoteFields, nullptr) ||
        !setStart(object.p, partContext, map.toSeconds(n.startPpq * kTicks), nullptr) ||
        !setEnd(object.p, partContext, map.toSeconds((n.startPpq + n.lengthPpq) * kTicks), nullptr)) return Ref();
    return object;
}

Ref newController(TimeMap& map, void* partContext, const CuArrController& e)
{
    const ControllerClass* c = std::find_if(std::begin(kControllers), std::end(kControllers), [&](const ControllerClass& x) { return x.kind == e.kind; });
    if (c == std::end(kControllers)) return Ref();
    Ref midi = createInstance(c->cls);
    Ref object = query(midi.p, kProjectObject);
    CuArrNote data{};
    data.channel = e.channel;
    data.pitch = static_cast<uint8_t>(c->value ? e.number : e.value);      // the first data byte
    const uint32_t fields = CU_ARR_NOTE_CHANNEL | (hasNumber(c->kind) || !c->value ? CU_ARR_NOTE_PITCH : 0);
    if (!object || !setNoteValues(midi.p, partContext, data, fields, nullptr) ||
        !setStart(object.p, partContext, map.toSeconds(e.positionPpq * kTicks), nullptr)) return Ref();
    if (c->value) {
        const double exact = (e.flags & CU_ARR_CTL_EXACT) ? e.exact : exactOf(c->kind, e.value);
        char* event = static_cast<char*>(eventOfObject(object.p));
        cb::vcall<void>(event + S.values, S.valueSet, S.*c->value, &exact);
        if (e.flags & CU_ARR_CTL_CURVED) curve::setShape(event + S.curvePoint, { curve::Kind::Curved, e.curveX, e.curveY, e.curveWeight });
        else if (e.flags & CU_ARR_CTL_RAMP) curve::setShape(event + S.curvePoint, { curve::Kind::Line });      // a new event is a step
    }
    return object;
}

} // namespace cucu::service::arrange
