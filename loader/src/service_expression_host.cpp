// cubays.exp.expression: the calls into Cubase for Note Expression. Under a note hangs a provider of articulations, in it one
// that has a list of points (MNxpDataNode): MIDI events, or MNoteChangeEvent for an expression of VST3. A point counts from the
// start of its note, so a move or a copy of the note takes the curve along. All that writes is one of Cubase's own commands, as
// the Key Editor's lane for Note Expression makes them.
#include <windows.h>
#include <pluginterfaces/vst/ivstnoteexpression.h>
#include "cubase.h"
#include "log.h"
#include "service_checks.h"
#include "service_abi_logic.h"
#include "service_expression_internal.h"
#include "symbols.h"

namespace cucu::service::expression {

namespace {

struct Slots {
    int32_t noteList, pointList, position, count, at, format, release, offeredCount, offeredInfo;
    int32_t context, contextList, projectEdit, commandTarget, controller, typeId, trackChannel;
    int32_t insertSize, removeSize, setNodeSize, sizeSize, sizeFields, sizeRelease;
} S;

constexpr const char* kNote = ".?AVMMidiNote@Steinberg@@";
constexpr const char* kPoints = ".?AVMNxpDataNode@Steinberg@@";
constexpr const char* kInput = ".?AVVstMidiInput@Steinberg@@";
constexpr SlotNeed<Slots> kNeeds[] = {
    { &Slots::noteList,     "MEvent.vslot.getSublist",         kNote,   0, "MMidiNote::sublist" },
    { &Slots::pointList,    "MEvent.vslot.getSublist",         ".?AVMidiStreamArticulation@Steinberg@@", 0, "MidiStreamArticulation::sublist" },
    { &Slots::count,        "MListNode.vslot.count",           kPoints, 0, "MListNode::count" },
    { &Slots::at,           "MListNode.vslot.at",              kPoints, 0, "MListNode::at" },
    { &Slots::format,       "MListNode.vslot.timeFormat",      kPoints, 0, "MListNode::timeFormat" },
    { &Slots::release,      "MMidiNote.vslot.releaseLength",   kNote,   0, "MMidiNote::releaseLength" },
    { &Slots::position,     "MEvent.vslot.position",           ".?AVMNoteChangeEvent@Steinberg@@", 0, "MEvent::position" },
    { &Slots::position,     "MEvent.vslot.position",           ".?AVMMidiController@Steinberg@@", 0, "MEvent::position" },
    { &Slots::position,     "MEvent.vslot.position",           ".?AVMMidiPitchBend@Steinberg@@", 0, "MEvent::position" },
    { &Slots::position,     "MEvent.vslot.position",           ".?AVMMidiAfterTouch@Steinberg@@", 0, "MEvent::position" },
    { &Slots::position,     "MEvent.vslot.position",           ".?AVMMidiPolyPressure@Steinberg@@", 0, "MEvent::position" },
    { &Slots::offeredCount, "INoteExpressionInfo.vslot.count", kInput,  0x90, "VstMidiInput::expressionCount" },
    { &Slots::offeredInfo,  "INoteExpressionInfo.vslot.info",  kInput,  0x90, "VstMidiInput::expressionInfo" },
};

struct Field { int32_t Slots::*slot; const char* offset; };
constexpr Field kFields[] = {
    { &Slots::context, "MEditContext.iface" }, { &Slots::contextList, "MContext.list" }, { &Slots::projectEdit, "PProjectEdit.iface" },
    { &Slots::commandTarget, "MCommand.actionTarget" }, { &Slots::controller, "MMidiEvent.number" }, { &Slots::typeId, "MNoteChangeEvent.typeId" },
    { &Slots::trackChannel, "MMidiTrack.channel" }, { &Slots::insertSize, "MInsertCommand.size" }, { &Slots::removeSize, "MRemoveCommand.size" },
    { &Slots::setNodeSize, "MSetNodeCommand.size" }, { &Slots::sizeSize, "MSizeCommand.size" }, { &Slots::sizeFields, "MSizeCommand.fields" },
    { &Slots::sizeRelease, "MSizeCommand.fields.release" },
};

// MSetArticulationNodeCommand has no constructor of its own in the program: a MSetNodeCommand with these two vtables.
struct { uintptr_t own = 0, target = 0; } g_setPoints;

// The kinds of expression as Cubase names them (SNAParameter), and the class of their points.
struct Kind { int32_t kind, inCubase; const char* cls; };
constexpr Kind kKinds[] = {
    { CU_EXPR_CC,            0, "MMidiController" },
    { CU_EXPR_PITCH_BEND,    1, "MMidiPitchBend" },
    { CU_EXPR_AFTERTOUCH,    2, "MMidiAfterTouch" },
    { CU_EXPR_POLY_PRESSURE, 3, "MMidiPolyPressure" },
    { CU_EXPR_VST3,          6, "MNoteChangeEvent" },
};
struct SNAParameter { int32_t kind, id; };

bool keyOf(void* event, CuExprKey& out)
{
    const std::string cls = cb::className(event);
    for (const Kind& k : kKinds) {
        if (cls != k.cls) continue;
        out = { k.kind, k.kind == CU_EXPR_CC ? cb::at<int16_t>(event, S.controller) : k.kind == CU_EXPR_VST3 ? cb::at<int32_t>(event, S.typeId) : 0 };
        return true;
    }
    return false;
}

std::string textOf(const Steinberg::Vst::TChar* text) { return narrow(reinterpret_cast<const wchar_t*>(text)); }

} // namespace

void* memory(int32_t size) { return sym::fn<void*(__fastcall*)(size_t)>("Cubase::operatorNew")(static_cast<size_t>(size)); }

bool resolveHost(std::string& why)
{
    std::vector<const char*> symbols{ "Cubase::operatorNew", "PProjectEdit::addCommand", "MEditContext::fromSeconds", "MMidiNote::articulation", "MMidiNote::makeArticulation",
                                      "NoteExpression::newPoint", "NoteExpression::valueOf", "MMidiTrack::noteExpressionInfo",
                                      "MInsertCommand::ctor", "MRemoveCommand::ctor", "MSetNodeCommand::ctor", "MSizeCommand::ctor" };
    for (const SlotNeed<Slots>& n : kNeeds) symbols.push_back(n.fn);
    std::string missing;
    if (!sym::allResolved(symbols.data(), symbols.size(), missing)) { why = "missing symbols: " + missing; return false; }
    for (const Field& f : kFields)
        if (!requireOff(f.offset, S.*f.slot, why)) return false;
    constexpr const char* kSetPoints = ".?AVMSetArticulationNodeCommand@Steinberg@@";
    const std::vector<std::pair<std::string, uint32_t>> parts{ { kSetPoints, 0 }, { kSetPoints, static_cast<uint32_t>(S.commandTarget) } };
    const std::vector<uintptr_t> vts = hooks::vtablesOf(parts);
    g_setPoints = { vts[0], vts[1] };
    if (!vts[0] || !vts[1]) { why = "no MSetArticulationNodeCommand"; return false; }
    return resolveSlots(S, kNeeds, why);
}

void* midiTrackOf(const TrackRef& track)
{
    void* own = arrange::trackOf(track.event);
    return own && cb::isTypeOfCached(own, "MMidiTrack") ? own : nullptr;
}

// ------------------------------------------------------------------ the list of a part
List::List(void* project, void* partObject) : iface_(arrange::contextFor(project, partObject)) {}
void* List::main() const { return static_cast<char*>(iface_.p) - S.context; }
void* List::node() const { return cb::at(main(), S.contextList); }
bool List::inSeconds() const { return expression::inSeconds(node()); }
double List::positionAt(double seconds) const { return sym::fn<double(__fastcall*)(void*, double)>("MEditContext::fromSeconds")(main(), seconds); }

bool inSeconds(void* node) { return *cb::vcall<const int32_t*>(node, S.format) != 0; }

// ------------------------------------------------------------------ commands
using ListCommand = void*(__fastcall*)(void*, void*, void*, uint8_t);   // (memory, MEvent*, MListNode*, it can be undone)

void Commands::add(void* command)
{
    sym::fn<void(__fastcall*)(void*, void*)>("PProjectEdit::addCommand")(static_cast<char*>(edit_.iface()) - S.projectEdit, command);
}
void Commands::insert(void* event, void* node) { add(sym::fn<ListCommand>("MInsertCommand::ctor")(memory(S.insertSize), event, node, 1)); }
void Commands::remove(void* event, void* node) { add(sym::fn<ListCommand>("MRemoveCommand::ctor")(memory(S.removeSize), event, node, 1)); }

// ------------------------------------------------------------------ Note Expression
std::vector<CuExprInfo> offered(void* midiTrack)
{
    std::vector<CuExprInfo> all;
    void* info = sym::fn<void*(__fastcall*)(void*)>("MMidiTrack::noteExpressionInfo")(midiTrack);
    if (!info) return all;
    const int16_t channel = std::max<int16_t>(0, cb::at<int16_t>(midiTrack, S.trackChannel));
    const int32_t count = cb::vcall<int32_t>(info, S.offeredCount, channel);
    for (int32_t i = 0; i < count; ++i) {
        Steinberg::Vst::NoteExpressionTypeInfo is{};
        if (cb::vcall<int32_t>(info, S.offeredInfo, channel, i, &is) != Steinberg::kResultOk) continue;
        CuExprInfo e{};
        e.key = { CU_EXPR_VST3, static_cast<int32_t>(is.typeId) };
        e.flags = (is.flags & is.kIsBipolar ? CU_EXPR_BIPOLAR : 0) | (is.flags & is.kIsOneShot ? CU_EXPR_ONE_SHOT : 0) | (is.flags & is.kIsAbsolute ? CU_EXPR_ABSOLUTE : 0);
        e.defaultValue = is.valueDesc.defaultValue;
        e.steps = is.valueDesc.stepCount;
        abi::copyUtf8Z(e.nameUtf8, sizeof e.nameUtf8, textOf(is.title));
        abi::copyUtf8Z(e.shortUtf8, sizeof e.shortUtf8, textOf(is.shortTitle));
        abi::copyUtf8Z(e.unitUtf8, sizeof e.unitUtf8, textOf(is.units));
        all.push_back(e);
    }
    return all;
}

void* pointsOf(void* note)
{
    void* articulation = sym::fn<void*(__fastcall*)(void*)>("MMidiNote::articulation")(note);
    return articulation ? cb::vcall<void*>(articulation, S.pointList) : nullptr;
}

bool hasOtherData(void* note) { return !pointsOf(note) && cb::vcall<void*>(note, S.noteList); }

void makePoints(Commands& commands, void* note) { commands.add(sym::fn<void*(__fastcall*)(void*)>("MMidiNote::makeArticulation")(note)); }

void removePoints(Commands& commands, void* note, const List& list)
{
    void* command = sym::fn<void*(__fastcall*)(void*, void*, void*, void*)>("MSetNodeCommand::ctor")(memory(S.setNodeSize), note, list.node(), nullptr);
    *static_cast<uintptr_t*>(command) = g_setPoints.own;
    *reinterpret_cast<uintptr_t*>(static_cast<char*>(command) + S.commandTarget) = g_setPoints.target;
    commands.add(command);
}

std::vector<PointEvent> readPoints(void* points)
{
    std::vector<PointEvent> all;
    const int32_t count = points ? cb::vcall<int32_t>(points, S.count) : 0;
    for (int32_t i = 0; i < count; ++i) {
        void* event = cb::vcall<void*>(points, S.at, i);
        PointEvent p{ event };
        if (!event || !keyOf(event, p.key)) continue;
        p.position = cb::vcall<double>(event, S.position);
        p.value = sym::fn<double(__fastcall*)(void*)>("NoteExpression::valueOf")(event);
        all.push_back(p);
    }
    return all;
}

void* newPoint(const CuExprKey& key, double position, double value, uint8_t channel)
{
    SNAParameter what{ -1, key.number };
    for (const Kind& k : kKinds)
        if (k.kind == key.kind) what.kind = k.inCubase;
    return sym::fn<void*(__fastcall*)(const SNAParameter*, double, double, uint32_t)>("NoteExpression::newPoint")(&what, position, value, channel);
}

double releaseOf(void* note) { return cb::vcall<double>(note, S.release); }

void setRelease(Commands& commands, void* note, const List& list, double length)
{
    void* command = sym::fn<void*(__fastcall*)(void*, void*, void*, double, double, double, double, uint8_t)>("MSizeCommand::ctor")(
        memory(S.sizeSize), note, list.node(), 0, 0, 0, length, 0);
    // Its constructor marks all of its values as meant.
    auto& fields = *reinterpret_cast<uint16_t*>(static_cast<char*>(command) + S.sizeFields);
    fields = static_cast<uint16_t>((fields & 1) | S.sizeRelease);
    commands.add(command);
}

} // namespace cucu::service::expression
