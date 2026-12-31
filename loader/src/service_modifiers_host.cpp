// cubays.exp.modifiers: the calls into Cubase. A track with MIDI has a MIDI channel (PMidiChannel, an instrument track's is one of
// its instrument). The channel's first insert slot, which is not shown as one, holds the MIDI Modifiers (TrackParaEffect). All
// values have a name, and are written as the Inspector's fields write them.
#include <iterator>
#include <vector>
#include "cubase.h"
#include "service_arrange_internal.h"
#include "service_checks.h"
#include "service_mixer_internal.h"
#include "service_modifiers_host.h"
#include "service_modifiers_logic.h"
#include "symbols.h"
#include "undo.h"

namespace cucu::service::modifiers {
namespace {

using logic::Triple;

struct Slots {
    int32_t channelOf, lookup, getInt, setInt, edit, setFloat, numerator, denominator, modifierMode;
    int32_t controller, ivalue, sends, mouseIface;
} S;

constexpr const char* kFloat = ".?AVFloatDefValue@Binding@Steinberg@@";
constexpr const char* kEffect = ".?AVTrackParaEffect@Steinberg@@";
constexpr const char* kChannel = ".?AVPMidiChannel@Steinberg@@";
constexpr const char* kOfInstrument = ".?AVVstInstrumentMidiChannel@Steinberg@@";

constexpr SlotNeed<Slots> kNeeds[] = {
    { &Slots::channelOf,   "MMidiTrack.vslot.midiChannel",    ".?AVMMidiTrack@Steinberg@@", 0, "MMidiTrack::midiChannel" },
    { &Slots::channelOf,   "MMidiTrack.vslot.midiChannel",    ".?AVMInstrumentTrack@Steinberg@@", 0, "MInstrumentTrack::midiChannel" },
    { &Slots::lookup,      "IController.vslot.lookupValue",   kEffect, 0x40, "TrackParaEffect::lookupValue" },
    { &Slots::lookup,      "IController.vslot.lookupValue",   kChannel, 0x40, "PMidiChannel::lookupValue" },
    { &Slots::lookup,      "IController.vslot.lookupValue",   kOfInstrument, 0x40, "VstInstrumentMidiChannel::lookupValue" },
    { &Slots::setFloat,    "FloatValue.vslot.editFloat",      kFloat, 0, "FloatValue::editFloat" },
};

struct Field { int32_t Slots::*slot; const char* offset; };
constexpr Field kFields[] = {
    { &Slots::getInt, "IValue.vslot.getInt" }, { &Slots::setInt, "IValue.vslot.setInt" },
    { &Slots::edit, "IValue.vslot.edit" },
    { &Slots::numerator, "RationalValue.vslot.numerator" }, { &Slots::denominator, "RationalValue.vslot.denominator" },
    { &Slots::modifierMode, "MouseTool.vslot.modifierMode" }, { &Slots::controller, "Channel.icontroller" }, { &Slots::ivalue, "BindingValue.ivalue" },
    { &Slots::sends, "PMidiChannel.sends" }, { &Slots::mouseIface, "MouseTool.iface" },
};

constexpr const char* kTriples[4][3] = {                     // target, lower end, upper end
    { "random1Target", "random1Min", "random1Max" }, { "random2Target", "random2Min", "random2Max" },
    { "range1Target", "range1Min", "range1Max" }, { "range2Target", "range2Min", "range2Max" },
};

// A Binding::Value of the channel or of the effect.
void* valueOf(void* node, const char* name)
{
    void* v = cb::vcall<void*>(static_cast<char*>(node) + S.controller, S.lookup, name);
    return v && cb::isTypeOfCached(v, "Binding::Value") ? v : nullptr;
}
void* plugOf(void* value) { return static_cast<char*>(value) + S.ivalue; }

int32_t readInt(void* node, const char* name, int32_t none = 0)
{
    void* v = valueOf(node, name);
    return v ? cb::vcall<int32_t>(plugOf(v), S.getInt) : none;
}
void writeInt(void* node, const char* name, int32_t to)
{
    void* v = valueOf(node, name);
    if (!v) return;
    cb::vcall<void>(plugOf(v), S.edit, static_cast<uint8_t>(1));
    cb::vcall<void>(plugOf(v), S.setInt, to);
    cb::vcall<void>(plugOf(v), S.edit, static_cast<uint8_t>(0));
}

// The ratio is what is played; the percentage beside it is what the Inspector shows and takes.
double readPercent(void* effect, const char* ratio)
{
    void* v = valueOf(effect, ratio);
    return v ? logic::percentOf(cb::vcall<int32_t>(v, S.numerator), cb::vcall<int32_t>(v, S.denominator)) : 0;
}
void writePercent(void* effect, const char* percent, double to)
{
    void* v = valueOf(effect, percent);
    if (!v || !cb::isTypeOfCached(v, "Binding::FloatValue")) return;
    cb::vcall<void>(plugOf(v), S.edit, static_cast<uint8_t>(1));
    cb::vcall<void>(v, S.setFloat, logic::percentFor(logic::tenthsOf(to)));
    cb::vcall<void>(plugOf(v), S.edit, static_cast<uint8_t>(0));
}

Triple readTriple(void* effect, const char* const (&names)[3])
{
    return { readInt(effect, names[0]), readInt(effect, names[1]), readInt(effect, names[2]) };
}
void writeTriple(void* effect, const char* const (&names)[3], bool random, const Triple& to)
{
    for (const logic::Step& s : logic::stepsTo(random, readTriple(effect, names), to)) writeInt(effect, names[static_cast<int>(s.what)], s.value);
}

struct Channel { void* node = nullptr; bool ofStack = false; int layers = 0; };

int channelOf(CuTrack track, Channel& out)
{
    arrange::TrackRef t;
    if (!arrange::findTrack(track, t).ok()) return CU_MODIFIERS_GONE;
    if (void* own = arrange::midiTrackOf(t.object)) {
        t.event = arrange::eventOfObject(own);
        out.ofStack = true;
        out.layers = arrange::layersOf(t.object);
    }
    void* own = arrange::trackOf(t.event);
    out.node = own && cb::isTypeOfCached(own, "MMidiTrack") ? cb::vcall<void*>(own, S.channelOf) : nullptr;     // null: a disabled instrument track
    return out.node && cb::isTypeOfCached(out.node, "PMidiChannel") ? CU_MODIFIERS_OK : CU_MODIFIERS_WRONG_KIND;
}

} // namespace

bool resolve(std::string& why)
{
    std::vector<const char*> symbols{ "PMidiChannel::trackPara", "gMouseTool" };
    for (const auto& n : kNeeds) symbols.push_back(n.fn);
    if (!sym::allResolved(symbols.data(), symbols.size(), why)) { why = "missing symbols: " + why; return false; }
    for (const Field& f : kFields)
        if (!requireOff(f.offset, S.*f.slot, why)) return false;
    return resolveSlots(S, kNeeds, why) && mixer_internal::resolve(why);
}

// The stack plays its layer n through MIDI send n of its own channel, whose plug-in is a set of MIDI Modifiers (0x27BDD50). Those of
// its own that the Inspector does not show are left out.
int find(CuTrack track, int32_t layer, Owner& out)
{
    if (layer < 0) return CU_MODIFIERS_BAD_ARG;
    Channel ch;
    if (const int r = channelOf(track, ch)) return r;
    if (ch.ofStack != (layer != 0) || layer > ch.layers) return CU_MODIFIERS_WRONG_KIND;
    void* effect = layer ? cb::at(ch.node, S.sends + (layer - 1) * static_cast<int32_t>(sizeof(void*)))
                         : sym::fn<void*(__fastcall*)(void*)>("PMidiChannel::trackPara")(ch.node);
    if (!effect || !cb::isTypeOfCached(effect, "TrackParaEffect")) return CU_MODIFIERS_WRONG_KIND;
    out = { ch.node, effect, layer != 0 };
    return CU_MODIFIERS_OK;
}

void read(const Owner& o, CuModifiers& out)
{
    out = {};
    out.fields = o.layer ? CU_MODIFIERS_OF_LAYER : CU_MODIFIERS_ALL;
    out.on = o.layer || !readInt(o.channel, "tparamsBypass");
    out.transpose = readInt(o.effect, "transpose");
    out.velocityShift = readInt(o.effect, "velocityShift");
    out.velocityPercent = readPercent(o.effect, "velocityCompression");
    out.lengthPercent = readPercent(o.effect, "lengthCompression");
    for (int i = 0; i < 2; ++i) {
        const Triple random = readTriple(o.effect, kTriples[i]), range = readTriple(o.effect, kTriples[2 + i]);
        out.random[i] = { random.target, random.min, random.max };
        out.range[i] = { range.target, range.min, range.max };
    }
    out.changes = o.layer ? logic::layerChanges(out) : readInt(o.channel, "tparamsActive") != 0;
}

static void writeAll(const Owner& o, const CuModifiers& want, uint32_t fields)
{
    if (fields & CU_MODIFIERS_TRANSPOSE) writeInt(o.effect, "transpose", want.transpose);
    if (fields & CU_MODIFIERS_VEL_SHIFT) writeInt(o.effect, "velocityShift", want.velocityShift);
    if (fields & CU_MODIFIERS_VEL_COMP) writePercent(o.effect, "velocityPercent", want.velocityPercent);
    if (fields & CU_MODIFIERS_LEN_COMP) writePercent(o.effect, "lengthPercent", want.lengthPercent);
    for (int i = 0; i < 2; ++i) {
        if (fields & (CU_MODIFIERS_RANDOM_1 << i)) writeTriple(o.effect, kTriples[i], true, logic::tripleOf(want.random[i]));
        if (fields & (CU_MODIFIERS_RANGE_1 << i)) writeTriple(o.effect, kTriples[2 + i], false, logic::tripleOf(want.range[i]));
    }
    if (fields & CU_MODIFIERS_ON) writeInt(o.channel, "tparamsBypass", !want.on);
}

// With Q-Link on, Cubase switches the section on every selected MIDI track.
void write(const Owner& o, const CuModifiers& want, uint32_t fields)
{
    struct Call { const Owner& o; const CuModifiers& want; uint32_t fields; } call{ o, want, fields };
    mixer_internal::withoutLinks([](void* c) { const Call& k = *static_cast<Call*>(c); writeAll(k.o, k.want, k.fields); }, &call);
}

bool canWrite()
{
    void* tool = *reinterpret_cast<void**>(sym::get("gMouseTool"));
    const bool toAllSelected = tool && cb::vcall<int32_t>(static_cast<char*>(tool) + S.mouseIface, S.modifierMode) == 3;
    return !toAllSelected && dialogOpen() == 0 && popupOpen() == 0 && !undo::inProgress();
}

} // namespace cucu::service::modifiers
