// cubays.exp.expression: the calls into Cubase for expression maps and articulations. A map (ExpressionMap) is in the project's
// pool, a MIDI track plays through one of them. What a note or a part has of it are the score editor's own attributes: on the note
// itself, or on a MScoreEvent in the part. They do not know the map, Cubase finds out by comparing which articulation one is.
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <pluginterfaces/base/funknown.h>
#include "cubase.h"
#include "service_abi_logic.h"
#include "service_checks.h"
#include "service_expression_internal.h"
#include "service_song_host.h"
#include "symbols.h"

namespace cucu::service::expression {

namespace {

struct Slots {
    int32_t count, at, position, setPosition;
    int32_t attributes, commandTarget;
    int32_t maps, name, articulations, slots, groups, groupSize, groupName;
    int32_t display, direction, text, description, group;
    int32_t slotName, slotColor, slotKind, slotOutput, slotRemote, slotArticulations, key, keyMode;
    int32_t notes, messages, status, channel, velocity, length, minVelocity, maxVelocity, transpose, minPitch, maxPitch;
    int32_t addSize, replaceSize, eventSize, eventText, eventSymbol, textSize, addMapSize, addMapRoot, addMapMap;
} S;

constexpr const char* kArray = ".?AVCmArray@Steinberg@@";
constexpr const char* kAttributes = ".?AVCmAttribCollection@Scores@Steinberg@@";
constexpr const char* kScoreEvent = ".?AVMScoreEvent@Steinberg@@";
constexpr SlotNeed<Slots> kNeeds[] = {
    { &Slots::count,       "CmContainer.vslot.count",   kArray,      0, "CmArray::count" },
    { &Slots::count,       "CmContainer.vslot.count",   kAttributes, 0, "CmArray::count" },
    { &Slots::at,          "CmArray.vslot.at",          kArray,      0, "CmArray::at" },
    { &Slots::at,          "CmArray.vslot.at",          kAttributes, 0, "CmArray::at" },
    { &Slots::position,    "MEvent.vslot.position",     kScoreEvent, 0, "MScoreEvent::position" },
    { &Slots::setPosition, "MEvent.vslot.setPosition",  kScoreEvent, 0, "MScoreEvent::setPosition" },
};

struct Field { int32_t Slots::*slot; const char* offset; };
constexpr Field kFields[] = {
    { &Slots::attributes, "MEvent.attributes" }, { &Slots::commandTarget, "MCommand.actionTarget" },
    { &Slots::maps, "ExpressionMapPool.maps" }, { &Slots::name, "ExpressionMap.name" }, { &Slots::articulations, "ExpressionMap.articulations" },
    { &Slots::slots, "ExpressionMap.slots" }, { &Slots::groups, "ExpressionMap.groups" }, { &Slots::groupSize, "ExpressionMapTechniqueGroup.size" },
    { &Slots::groupName, "ExpressionMapTechniqueGroup.name" }, { &Slots::display, "USlotVisuals.display" }, { &Slots::direction, "USlotVisuals.direction" },
    { &Slots::text, "USlotVisuals.text" }, { &Slots::description, "USlotVisuals.description" }, { &Slots::group, "USlotVisuals.group" },
    { &Slots::slotName, "PSoundSlot.name" }, { &Slots::slotColor, "PSoundSlot.color" }, { &Slots::slotKind, "PSoundSlot.kind" },
    { &Slots::slotOutput, "PSoundSlot.output" }, { &Slots::slotRemote, "PSoundSlot.remote" }, { &Slots::slotArticulations, "PSoundSlot.articulations" },
    { &Slots::key, "PSlotThruTrigger.key" }, { &Slots::keyMode, "PSlotThruTrigger.mode" }, { &Slots::notes, "PSlotMidiAction.notes" },
    { &Slots::messages, "PSlotMidiAction.messages" }, { &Slots::status, "POutputEvent.status" }, { &Slots::channel, "PSlotNoteChanger.channel" },
    { &Slots::velocity, "PSlotNoteChanger.velocity" }, { &Slots::length, "PSlotNoteChanger.length" }, { &Slots::minVelocity, "PSlotNoteChanger.minVelocity" },
    { &Slots::maxVelocity, "PSlotNoteChanger.maxVelocity" }, { &Slots::transpose, "PSlotNoteChanger.transpose" }, { &Slots::minPitch, "PSlotNoteChanger.minPitch" },
    { &Slots::maxPitch, "PSlotNoteChanger.maxPitch" }, { &Slots::addSize, "MAddData.size" }, { &Slots::replaceSize, "MReplaceData.size" },
    { &Slots::eventSize, "MScoreEvent.size" }, { &Slots::eventText, "MScoreEvent.sort.text" }, { &Slots::eventSymbol, "MScoreEvent.sort.symbol" },
    { &Slots::textSize, "ScTextAttrib.size" }, { &Slots::addMapSize, "MExpressionMapAddToPoolCommand.size" },
    { &Slots::addMapRoot, "MExpressionMapAddToPoolCommand.root" }, { &Slots::addMapMap, "MExpressionMapAddToPoolCommand.map" },
};

// The command of the Expression Map Setup's Load. It has no constructor of its own in the program.
struct { uintptr_t own = 0, target = 0; } g_addMap;

constexpr uint32_t kMapPool = 'IMpl', kScoreData = 'ScAr';    // attributes of an MEvent

void* field(void* object, int32_t offset) { return static_cast<char*>(object) + offset; }
std::vector<void*> itemsOf(void* container)
{
    std::vector<void*> all;
    const int32_t count = container ? cb::vcall<int32_t>(container, S.count) : 0;
    for (int32_t i = 0; i < count; ++i)
        if (void* item = cb::vcall<void*>(container, S.at, i)) all.push_back(item);
    return all;
}
void* attributeOf(void* event, uint32_t id)
{
    return sym::fn<void*(__fastcall*)(void*, uint32_t, const char*)>("AttributeList::find")(field(event, S.attributes), id, nullptr);
}
bool isTextual(void* visual) { return cb::at<int16_t>(visual, S.display) == 1; }
Ref newAttribute(const Articulation& a) { return Ref(sym::fn<void*(__fastcall*)(void*)>("USlotVisuals::newAttribute")(a.visual)); }

} // namespace

bool resolveMaps(std::string& why)
{
    std::vector<const char*> symbols{ "ExpressionMapPool::of", "ExpressionMapPool::same", "ExpressionMap::fromFile", "MMidiTrack::expressionMap", "MMidiTrack::setExpressionMap",
                                      "USlotVisuals::matches", "USlotVisuals::newAttribute", "AttributeList::find", "MCommand::ctor",
                                      "Scores::MAddData::ctor", "Scores::MRemoveData::ctor", "Scores::MReplaceData::ctor", "MScoreEvent::ctor", "MEvent::addScoreData",
                                      "ScTextAttrib::ctorEndOfGroup", "ExpressionMap::endOfGroup" };
    for (const SlotNeed<Slots>& n : kNeeds) symbols.push_back(n.fn);
    std::string missing;
    if (!sym::allResolved(symbols.data(), symbols.size(), missing)) { why = "missing symbols: " + missing; return false; }
    for (const Field& f : kFields)
        if (!requireOff(f.offset, S.*f.slot, why)) return false;
    constexpr const char* kAddMap = ".?AVMExpressionMapAddToPoolCommand@Steinberg@@";
    const std::vector<std::pair<std::string, uint32_t>> parts{ { kAddMap, 0 }, { kAddMap, static_cast<uint32_t>(S.commandTarget) } };
    const std::vector<uintptr_t> vts = hooks::vtablesOf(parts);
    g_addMap = { vts[0], vts[1] };
    if (!vts[0] || !vts[1]) { why = "no MExpressionMapAddToPoolCommand"; return false; }
    return resolveSlots(S, kNeeds, why) && song::resolveClips(why);
}

// ------------------------------------------------------------------ maps
// The active project is the one of the call (arrange::findProject).
std::vector<void*> mapsOf()
{
    void* pool = attributeOf(cb::activeRoot(), kMapPool);
    return pool ? itemsOf(field(pool, S.maps)) : std::vector<void*>{};
}
std::string nameOfMap(void* map) { return cb::fstringText(field(map, S.name)); }
void addRef(void* map) { static_cast<Steinberg::FUnknown*>(map)->addRef(); }
int32_t slotCount(void* map) { return cb::vcall<int32_t>(field(map, S.slots), S.count); }

Ref mapFromFile(const std::u16string& path)
{
    // of a file with something else in it Cubase makes an empty map, "Untitled"
    std::string head(4096, '\0');
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    in.read(head.data(), static_cast<std::streamsize>(head.size()));
    if (head.find("<InstrumentMap") == std::string::npos) return {};
    in.close();
    const Ref file = song::pathObject(path);
    return Ref(sym::fn<void*(__fastcall*)(void*)>("ExpressionMap::fromFile")(file.p));
}
static void* pool() { return sym::fn<void*(__fastcall*)(void*)>("ExpressionMapPool::of")(cb::activeRoot()); }
void* sameMap(void* map) { return sym::fn<void*(__fastcall*)(void*, void*, uint8_t)>("ExpressionMapPool::same")(pool(), map, 1); }

void addMap(Commands& commands, void* map)
{
    void* command = sym::fn<void*(__fastcall*)(void*, uint8_t)>("MCommand::ctor")(memory(S.addMapSize), 1);
    *static_cast<uintptr_t*>(command) = g_addMap.own;
    *static_cast<uintptr_t*>(field(command, S.commandTarget)) = g_addMap.target;
    *static_cast<void**>(field(command, S.addMapRoot)) = cb::activeRoot();
    *static_cast<void**>(field(command, S.addMapMap)) = map;
    addRef(map);
    commands.add(command);
}

void* mapOfTrack(void* midiTrack) { return sym::fn<void*(__fastcall*)(void*)>("MMidiTrack::expressionMap")(midiTrack); }
void setMapOfTrack(void* midiTrack, void* map) { sym::fn<uint8_t(__fastcall*)(void*, void*)>("MMidiTrack::setExpressionMap")(midiTrack, map); }

std::vector<Articulation> articulationsOf(void* map)
{
    std::vector<Articulation> all;
    for (void* visual : itemsOf(field(map, S.articulations))) {
        Articulation a;
        a.visual = visual;
        a.number = static_cast<int32_t>(all.size());
        a.group = cb::at<int16_t>(visual, S.group);
        a.direction = cb::at<int16_t>(visual, S.direction) == 1;
        if (isTextual(visual)) a.text = cb::fstringText(field(visual, S.text));
        a.name = cb::fstringText(field(visual, S.description));
        if (a.name.empty()) a.name = a.text;
        all.push_back(std::move(a));
    }
    return all;
}

std::string groupName(void* map, int32_t group)
{
    const auto& bytes = *static_cast<const std::vector<char>*>(field(map, S.groups));
    const size_t at = static_cast<size_t>(group) * static_cast<size_t>(S.groupSize);
    if (group < 0 || at + static_cast<size_t>(S.groupSize) > bytes.size()) return {};
    return *reinterpret_cast<const std::string*>(bytes.data() + at + S.groupName);
}

void readSlot(void* map, int32_t index, CuExprSlot& out)
{
    void* slot = cb::vcall<void*>(field(map, S.slots), S.at, index);
    out = {};
    out.number = index;
    out.remoteKey = out.channel = -1;
    out.maxPitch = out.maxVelocity = 127;
    out.velocityFactor = out.lengthFactor = 1;
    if (!slot) return;
    out.isAddOn = cb::at<int16_t>(slot, S.slotKind) == 1;
    out.color = cb::at<int16_t>(slot, S.slotColor);
    abi::copyUtf8Z(out.nameUtf8, sizeof out.nameUtf8, cb::fstringText(field(slot, S.slotName)));
    for (int32_t number : *static_cast<const std::vector<int32_t>*>(field(slot, S.slotArticulations))) {
        if (number < 0) continue;
        if (out.articulationCount < CU_EXPR_SLOT_ARTICULATIONS) out.articulations[out.articulationCount] = number;
        ++out.articulationCount;
    }
    void* remote = cb::at(slot, S.slotRemote);
    if (remote && cb::isTypeOfCached(remote, "PSlotThruTrigger")) {
        out.remoteKey = cb::at<int16_t>(remote, S.key);
        out.remoteIsProgram = cb::at<int32_t>(remote, S.keyMode) != 0;
    }
    void* output = cb::at(slot, S.slotOutput);
    if (!output || !cb::isTypeOfCached(output, "PSlotMidiAction")) return;
    if (const std::vector<void*> notes = itemsOf(field(output, S.notes)); !notes.empty()) {
        void* n = notes.front();
        out.channel = cb::at<int16_t>(n, S.channel);
        out.transpose = cb::at<int16_t>(n, S.transpose);
        out.minPitch = cb::at<int16_t>(n, S.minPitch);
        out.maxPitch = cb::at<int16_t>(n, S.maxPitch);
        out.minVelocity = cb::at<int16_t>(n, S.minVelocity);
        out.maxVelocity = cb::at<int16_t>(n, S.maxVelocity);
        out.velocityFactor = cb::at<double>(n, S.velocity);
        out.lengthFactor = cb::at<double>(n, S.length);
    }
    for (void* message : itemsOf(field(output, S.messages))) {
        const auto* data = static_cast<const uint8_t*>(field(message, S.status));
        if (out.messageCount < CU_EXPR_SLOT_MESSAGES) out.messages[out.messageCount] = { static_cast<uint8_t>(data[0] & 0xF0), data[1], data[2], 0 };
        ++out.messageCount;
    }
}

// ------------------------------------------------------------------ articulations of notes
std::vector<Mark> marksOn(void* event, const std::vector<Articulation>& all, bool isNote)
{
    std::vector<Mark> marks;
    const auto matches = sym::fn<uint8_t(__fastcall*)(void*, void*, uint8_t, uint8_t)>("USlotVisuals::matches");
    for (void* attribute : itemsOf(attributeOf(event, kScoreData)))
        for (const Articulation& a : all)
            if (a.direction != isNote && matches(a.visual, attribute, isNote, 1)) { marks.push_back({ attribute, &a }); break; }
    return marks;
}

using DataCommand = void*(__fastcall*)(void*, void*, void*, void*);     // (memory, MEvent*, MListNode*, attribute)

void addMark(Commands& commands, void* note, const List& list, const Articulation& what)
{
    commands.add(sym::fn<DataCommand>("Scores::MAddData::ctor")(memory(S.addSize), note, list.node(), newAttribute(what).p));
}
void removeMark(Commands& commands, void* note, const List& list, void* attribute)
{
    commands.add(sym::fn<DataCommand>("Scores::MRemoveData::ctor")(memory(S.addSize), note, list.node(), attribute));
}
void replaceMark(Commands& commands, void* note, const List& list, void* attribute, const Articulation& what)
{
    commands.add(sym::fn<void*(__fastcall*)(void*, void*, void*, void*, void*)>("Scores::MReplaceData::ctor")(
        memory(S.replaceSize), note, list.node(), attribute, newAttribute(what).p));
}

// ------------------------------------------------------------------ directions
std::vector<DirectionEvent> directionsIn(CubaseTimeMap& map, void* partObject, const List& list, const std::vector<Articulation>& all)
{
    std::vector<DirectionEvent> found;
    for (void* object : arrange::childrenOf(partObject)) {
        void* event = arrange::eventOfObject(object);
        if (cb::className(event) != "MScoreEvent") continue;
        logic::Direction d{ arrange::spanOf(map, object, list.iface()).start };
        if (const std::vector<Mark> marks = marksOn(event, all, false); !marks.empty()) {
            d.number = marks.front().of->number;
            d.group = marks.front().of->group;
        } else {
            int16_t group = -1;
            sym::fn<int16_t*(__fastcall*)(void*, int16_t*, void*)>("ExpressionMap::endOfGroup")(nullptr, &group, event);
            if (group < 0) continue;               // something of the score editor's
            d.group = group;
        }
        found.push_back({ object, d });
    }
    std::stable_sort(found.begin(), found.end(), [](const DirectionEvent& a, const DirectionEvent& b) { return a.is.ppq < b.is.ppq; });
    return found;
}

void* newDirection(const Articulation* what, int32_t group, double position)
{
    const bool symbol = what && !isTextual(what->visual);
    void* event = sym::fn<void*(__fastcall*)(void*, uint8_t)>("MScoreEvent::ctor")(memory(S.eventSize), static_cast<uint8_t>(symbol ? S.eventSymbol : S.eventText));
    const Ref attribute = what ? newAttribute(*what)
                               : Ref(sym::fn<void*(__fastcall*)(void*, int16_t)>("ScTextAttrib::ctorEndOfGroup")(memory(S.textSize), static_cast<int16_t>(group)));
    sym::fn<void(__fastcall*)(void*, void*, int16_t)>("MEvent::addScoreData")(event, attribute.p, -1);
    cb::vcall<void>(event, S.setPosition, position);
    return event;
}

} // namespace cucu::service::expression
