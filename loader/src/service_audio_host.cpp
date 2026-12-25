// cubays.exp.audio: the calls into Cubase. An audio event (MAudioEvent) is a project object as a part or a note is, with an
// interface of its own for volume, fades, name and crossfades (IAudioEvent2); it shows a part of a clip (PAudioClip). What no
// interface changes (pitch, stretch, snap point, cutting) is one of Cubase's own commands, given to the edit object. The slots
// are checked at start against the functions that were read (resolveHost).
#include <windows.h>
#include <algorithm>
#include "cubase.h"
#include "log.h"
#include "service_audio_internal.h"
#include "service_checks.h"
#include "symbols.h"

namespace cucu::service::audio {

namespace {

constexpr GUID kProjectObject { 0x744BD8D2, 0x5042, 0x4DB1, { 0xB1, 0x82, 0xEE, 0x91, 0x03, 0x92, 0x87, 0x74 } };

struct Slots {
    int32_t name, setName, muted, setMuted, start, setStart, end, setEnd, offset, setOffset, children, selected, locked;
    int32_t clone, partClone, clip;
    int32_t ownName, setOwnName, gain, setGain, fadeIn, setFadeIn, fadeOut, setFadeOut, next, previous, crossfade;
    int32_t clipName, clipFormat, clipPath, clipFrames, clipRate, clipBpm;
    int32_t object, audio, curve, clipTempo, context, contextProject, contextList, listFormat, projectEdit, curvePoints, factorSize, trimSize;
} S;

constexpr const char* kEvent = ".?AVMAudioEvent@Steinberg@@";
constexpr const char* kPart = ".?AVMAudioPartEvent@Steinberg@@";
constexpr const char* kTrack = ".?AVMAudioTrackEvent@Steinberg@@";
constexpr const char* kClip = ".?AVPAudioClip@Steinberg@@";
constexpr SlotNeed<Slots> kNeeds[] = {
    { &Slots::name,       "IProjectObject.vslot.getName",     kEvent, 0x20, "MEvent::objectName" },
    { &Slots::name,       "IProjectObject.vslot.getName",     kPart,  0x20, "MEvent::objectName" },
    { &Slots::setName,    "IProjectObject.vslot.setName",     kPart,  0x20, "MEvent::objectSetName" },
    { &Slots::setMuted,   "IProjectObject.vslot.setMuted",    kEvent, 0x20, "MEvent::objectSetMuted" },
    { &Slots::setMuted,   "IProjectObject.vslot.setMuted",    kPart,  0x20, "MEvent::objectSetMuted" },
    { &Slots::start,      "IProjectObject.vslot.getStart",    kEvent, 0x20, "MEvent::objectStart" },
    { &Slots::start,      "IProjectObject.vslot.getStart",    kPart,  0x20, "MEvent::objectStart" },
    { &Slots::setStart,   "IProjectObject.vslot.setStart",    kEvent, 0x20, "MEvent::objectSetStart" },
    { &Slots::setStart,   "IProjectObject.vslot.setStart",    kPart,  0x20, "MEvent::objectSetStart" },
    { &Slots::end,        "IProjectObject.vslot.getEnd",      kEvent, 0x20, "MEvent::objectEnd" },
    { &Slots::end,        "IProjectObject.vslot.getEnd",      kPart,  0x20, "MEvent::objectEnd" },
    { &Slots::setEnd,     "IProjectObject.vslot.setEnd",      kEvent, 0x20, "MEvent::objectSetEnd" },
    { &Slots::setEnd,     "IProjectObject.vslot.setEnd",      kPart,  0x20, "MEvent::objectSetEnd" },
    { &Slots::offset,     "IProjectObject.vslot.getOffset",   kEvent, 0x20, "MEvent::objectOffset" },
    { &Slots::setOffset,  "IProjectObject.vslot.setOffset",   kEvent, 0x20, "MEvent::objectSetOffset" },
    { &Slots::children,   "IProjectObject.vslot.getChildren", kPart,  0x20, "MEvent::objectChildren" },
    { &Slots::children,   "IProjectObject.vslot.getChildren", kTrack, 0x20, "MEvent::objectChildren" },
    { &Slots::muted,      "MEvent.vslot.isMuted",             kEvent, 0, "MEvent::isMuted" },
    { &Slots::muted,      "MEvent.vslot.isMuted",             kPart,  0, "MEvent::isMuted" },
    { &Slots::selected,   "MEvent.vslot.isSelected",          kEvent, 0, "MEvent::isSelected" },
    { &Slots::selected,   "MEvent.vslot.isSelected",          kPart,  0, "MEvent::isSelected" },
    { &Slots::locked,     "MEvent.vslot.isEditLocked",        kEvent, 0, "MEvent::isEditLocked" },
    { &Slots::locked,     "MEvent.vslot.isEditLocked",        kPart,  0, "MEvent::isEditLocked" },
    { &Slots::clone,      "MAudioEvent.vslot.clone",          kEvent, 0, "MAudioEvent::clone" },
    { &Slots::partClone,  "MAudioPartEvent.vslot.clone",      kPart,  0, "MAudioPartEvent::clone" },
    { &Slots::clip,       "MAudioEvent.vslot.getClip",        kEvent, 0, "MAudioEvent::clip" },
    { &Slots::ownName,    "IAudioEvent2.vslot.getName",       kEvent, 0x40, "MAudioEvent::ownName" },
    { &Slots::setOwnName, "IAudioEvent2.vslot.setName",       kEvent, 0x40, "MAudioEvent::setOwnName" },
    { &Slots::gain,       "IAudioEvent2.vslot.getVolume",     kEvent, 0x40, "MAudioEvent::volume" },
    { &Slots::setGain,    "IAudioEvent2.vslot.setVolume",     kEvent, 0x40, "MAudioEvent::setVolume" },
    { &Slots::fadeIn,     "IAudioEvent2.vslot.getFadeIn",     kEvent, 0x40, "MAudioEvent::fadeIn" },
    { &Slots::setFadeIn,  "IAudioEvent2.vslot.setFadeIn",     kEvent, 0x40, "MAudioEvent::setFadeIn" },
    { &Slots::fadeOut,    "IAudioEvent2.vslot.getFadeOut",    kEvent, 0x40, "MAudioEvent::fadeOut" },
    { &Slots::setFadeOut, "IAudioEvent2.vslot.setFadeOut",    kEvent, 0x40, "MAudioEvent::setFadeOut" },
    { &Slots::next,       "IAudioEvent2.vslot.getNext",       kEvent, 0x40, "MAudioEvent::crossfadeNext" },
    { &Slots::previous,   "IAudioEvent2.vslot.getPrevious",   kEvent, 0x40, "MAudioEvent::crossfadePrevious" },
    { &Slots::crossfade,  "IAudioEvent2.vslot.setCrossfade",  kEvent, 0x40, "MAudioEvent::setCrossfade" },
    { &Slots::clipName,   "PAudioClip.vslot.getName",         kClip,  0, "PAudioClip::name" },
    { &Slots::clipFormat, "PAudioClip.vslot.timeFormat",      kClip,  0, "PAudioClip::timeFormat" },
    { &Slots::clipPath,   "PAudioClip.vslot.getPath",         kClip,  0, "PAudioClip::path" },
    { &Slots::clipFrames, "PAudioClip.vslot.getFrames",       kClip,  0, "PAudioClip::frames" },
    { &Slots::clipRate,   "PAudioClip.vslot.getSampleRate",   kClip,  0, "PAudioClip::sampleRate" },
    { &Slots::clipBpm,    "IAudioClip.vslot.getTempo",        kClip,  0x198, "PAudioClip::tempo" },
};

struct Field { int32_t Slots::*slot; const char* offset; };
constexpr Field kFields[] = {
    { &Slots::object, "MEvent.projectObject" }, { &Slots::audio, "MAudioEvent.iaudioEvent2" }, { &Slots::curve, "MAudioEvent.volumeCurve" },
    { &Slots::clipTempo, "PAudioClip.iaudioClip" },
    { &Slots::context, "MEditContext.iface" }, { &Slots::contextProject, "MEditContext.vslot.getProject" }, { &Slots::contextList, "MContext.list" }, { &Slots::listFormat, "MListNode.vslot.timeFormat" }, { &Slots::projectEdit, "PProjectEdit.iface" },
    { &Slots::curvePoints, "MListNode.vslot.count" }, { &Slots::factorSize, "PAudioPitchCommand.size" }, { &Slots::trimSize, "MSizeStartCommand.size" },
};

bool  done(int32_t result) { return result == 0; }
void* eventOf(void* object) { return static_cast<char*>(object) - S.object; }
void* audioOf(void* object) { return static_cast<char*>(eventOf(object)) + S.audio; }
void* objectOfAudio(void* audio) { return audio ? static_cast<char*>(audio) - S.audio + S.object : nullptr; }
double factorOf(const char* fn, void* object) { return sym::fn<double(__fastcall*)(void*)>(fn)(eventOf(object)); }
void* memory(int32_t size) { return sym::fn<void*(__fastcall*)(size_t)>("Cubase::operatorNew")(static_cast<size_t>(size)); }

} // namespace

bool resolveHost(std::string& why)
{
    std::vector<const char*> symbols{ "Cubase::operatorNew", "PProjectEdit::addCommand", "MAudioEvent::pitchFactor", "MAudioEvent::stretchFactor", "MAudioEvent::snapPoint",
                                      "MNode::useCount", "ProjectPreferences::automationFollowsEvents", "MSizeStartCommand::ctor", "MEditContext::fromSeconds", "MRoot::sampleRate",
                                      "PAudioPitchCommand::ctor", "PAudioStretchCommand::ctor", "MSnapPointCommand::ctor" };
    for (const SlotNeed<Slots>& n : kNeeds) symbols.push_back(n.fn);
    std::string missing;
    if (!sym::allResolved(symbols.data(), symbols.size(), missing)) { why = "missing symbols: " + missing; return false; }
    for (const Field& f : kFields)
        if (!requireOff(f.offset, S.*f.slot, why)) return false;
    return resolveSlots(S, kNeeds, why);
}

bool followsEvents() { return sym::fn<uint8_t(__fastcall*)()>("ProjectPreferences::automationFollowsEvents")() != 0; }

int32_t kindOf(void* object)
{
    const std::string cls = cb::className(arrange::eventOfObject(object));
    return cls == "MAudioEvent" ? CU_AUDIO_EVENT : cls == "MAudioPartEvent" ? CU_AUDIO_PART : 0;
}

// ------------------------------------------------------------------ reading
// The one Cubase keeps for a part still has the old place of a part that was just moved.
Context::Context(void* project, void* holder)
    : iface_(kindOf(holder) ? arrange::newContextFor(project, holder) : arrange::contextFor(project, holder)) {}
void* Context::main() const { return static_cast<char*>(iface_.p) - S.context; }
void* Context::list() const { return cb::at(main(), S.contextList); }
void* Context::root() const { return cb::vcall<void*>(main(), S.contextProject); }

bool isLinear(const Context& c)
{
    void* const list = c.list();
    return list && *cb::vcall<int32_t*>(list, S.listFormat) != 0;
}

double startSeconds(void* object, const Context& c) { return cb::vcall<double>(object, S.start, c.iface()); }
double endSeconds(void* object, const Context& c) { return cb::vcall<double>(object, S.end, c.iface()); }
double offsetSeconds(void* object, const Context& c) { return logic::tidy(cb::vcall<double>(object, S.offset, c.iface())); }

std::vector<void*> eventsOf(void* holder, const Context& c)
{
    std::vector<std::pair<double, void*>> found;
    for (void* object : arrange::childrenOf(holder))
        if (kindOf(object)) found.emplace_back(startSeconds(object, c), object);
    std::stable_sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<void*> all;
    for (const auto& f : found) all.push_back(f.second);
    return all;
}

void* clipOf(void* object)
{
    void* clip = cb::vcall<void*>(eventOf(object), S.clip);
    return clip && cb::isTypeOfCached(clip, "PAudioClip") ? clip : nullptr;
}

bool inMusicalMode(void* clip) { return *cb::vcall<const int32_t*>(clip, S.clipFormat) == 0; }

logic::Event readEvent(void* object, const Context& c)
{
    logic::Event e;
    void* audio = audioOf(object);
    e.start = startSeconds(object, c);
    e.end = endSeconds(object, c);
    e.offset = offsetSeconds(object, c);
    e.gain = cb::vcall<float>(audio, S.gain);
    e.fadeIn = logic::tidy(cb::vcall<double>(audio, S.fadeIn, c.iface()));
    e.fadeOut = logic::tidy(cb::vcall<double>(audio, S.fadeOut, c.iface()));
    e.crossfadedIn = crossfadedBefore(object) != nullptr;
    e.crossfadedOut = crossfadedAfter(object) != nullptr;
    e.pitch = factorOf("MAudioEvent::pitchFactor", object);
    e.stretch = factorOf("MAudioEvent::stretchFactor", object);
    if (void* clip = clipOf(object)) {
        // Cubase plays the frames of a clip at the rate of the project, also when the file has another one.
        const double rate = sym::fn<double(__fastcall*)(void*)>("MRoot::sampleRate")(c.root());
        if (rate > 0) e.clipLength = static_cast<double>(cb::vcall<int64_t>(clip, S.clipFrames)) / rate * e.stretch;
    }
    return e;
}

void* crossfadedBefore(void* object) { return objectOfAudio(cb::vcall<void*>(audioOf(object), S.previous)); }
void* crossfadedAfter(void* object) { return objectOfAudio(cb::vcall<void*>(audioOf(object), S.next)); }

std::string ownName(void* object)
{
    const auto* text = cb::vcall<const wchar_t*>(audioOf(object), S.ownName);
    return text ? narrow(text) : std::string();
}

bool hasVolumeCurve(void* object)
{
    void* curve = cb::at(eventOf(object), S.curve);
    return curve && cb::vcall<int32_t>(curve, S.curvePoints) > 0;
}

Clip readClip(void* clip)
{
    Clip c;
    c.frames = cb::vcall<int64_t>(clip, S.clipFrames);
    c.sampleRate = cb::vcall<float>(clip, S.clipRate);
    c.bpm = cb::vcall<double>(static_cast<char*>(clip) + S.clipTempo, S.clipBpm);
    c.uses = sym::fn<int32_t(__fastcall*)(void*, int32_t)>("MNode::useCount")(clip, -1);
    c.name = cb::fstringText(cb::vcall<void*>(clip, S.clipName));
    std::wstring file;
    if (cb::fnpathFile(cb::vcall<void*>(clip, S.clipPath, static_cast<int32_t>(0)), file)) c.file = narrow(file);   // the first of its files
    return c;
}

// ------------------------------------------------------------------ edits
Ref copyOf(void* object, const Context& c, double start, bool shared)
{
    // 0: a part gets events of its own, 2: it has the same ones. The copy comes with one reference, on the class itself.
    const Ref copy(cb::vcall<void*>(eventOf(object), kindOf(object) == CU_AUDIO_PART ? S.partClone : S.clone, static_cast<int32_t>(shared ? 2 : 0)));
    Ref made = arrange::query(copy.p, kProjectObject);
    if (!made || !done(cb::vcall<int32_t>(made.p, S.setStart, c.iface(), start, static_cast<void*>(nullptr)))) return Ref();
    return made;
}

bool EventEdit::setOffset(void* object, double seconds) { return done(cb::vcall<int32_t>(object, S.setOffset, context_.iface(), seconds, edit_.iface())); }
bool EventEdit::setGain(void* object, double gain) { return done(cb::vcall<int32_t>(audioOf(object), S.setGain, context_.iface(), static_cast<float>(gain), edit_.iface())); }
bool EventEdit::setFadeIn(void* object, double seconds) { return done(cb::vcall<int32_t>(audioOf(object), S.setFadeIn, context_.iface(), seconds, edit_.iface())); }
bool EventEdit::setFadeOut(void* object, double seconds) { return done(cb::vcall<int32_t>(audioOf(object), S.setFadeOut, context_.iface(), seconds, edit_.iface())); }
bool EventEdit::setOwnName(void* object, const std::u16string& name) { return done(cb::vcall<int32_t>(audioOf(object), S.setOwnName, context_.iface(), name.c_str(), edit_.iface())); }
bool EventEdit::setCrossfade(void* first, void* second)
{
    return done(cb::vcall<int32_t>(audioOf(first), S.crossfade, context_.iface(), second ? audioOf(second) : nullptr, edit_.iface()));
}

void EventEdit::add(void* command)
{
    sym::fn<void(__fastcall*)(void*, void*)>("PProjectEdit::addCommand")(static_cast<char*>(edit_.iface()) - S.projectEdit, command);
}

// (memory, MAudioEvent*, MListNode* it is in, double)
using ValueCommand = void*(__fastcall*)(void*, void*, void*, double);
void EventEdit::setPitch(void* object, double factor) { add(sym::fn<ValueCommand>("PAudioPitchCommand::ctor")(memory(S.factorSize), eventOf(object), context_.list(), factor)); }
void EventEdit::setStretch(void* object, double factor) { add(sym::fn<ValueCommand>("PAudioStretchCommand::ctor")(memory(S.factorSize), eventOf(object), context_.list(), factor)); }
void EventEdit::scaleSnapPoint(void* object, double by)
{
    const double snap = sym::fn<double(__fastcall*)(void*, uint8_t)>("MAudioEvent::snapPoint")(eventOf(object), 1);
    add(sym::fn<ValueCommand>("MSnapPointCommand::ctor")(memory(S.factorSize), eventOf(object), context_.list(), snap * by));
}
void EventEdit::trimStart(void* object, double seconds)
{
    const double start = sym::fn<double(__fastcall*)(void*, double)>("MEditContext::fromSeconds")(context_.main(), seconds);
    add(sym::fn<void*(__fastcall*)(void*, void*, void*, double)>("MSizeStartCommand::ctor")(memory(S.trimSize), eventOf(object), context_.main(), start));
}
void EventEdit::cut(void* object, double seconds) { arrange::addCut(edit_, context_.iface(), object, seconds); }

} // namespace cucu::service::audio
