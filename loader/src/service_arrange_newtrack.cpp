// cubays.exp.arrange: a new track of each kind, and the folder Cubase puts FX, group and VCA tracks into. The project makes the
// track (IProject::createTrack, which takes the class name of any kind); what the Add Track dialog does besides (0x1CDC220) was
// read there: the width before the track is in the project, the folder of its kind.
#include <iterator>
#include "cubase.h"
#include "service_arrange_internal.h"
#include "symbols.h"

namespace cucu::service::arrange {

namespace {

struct {
    int32_t sortIn, kind, audio, edit;
} O;

struct TrackClass { uint32_t type; const char* name; };
constexpr TrackClass kClasses[] = {
    { CU_TRACK_MIDI, "midi" }, { CU_TRACK_INSTRUMENT, "instrument" }, { CU_TRACK_AUDIO, "audio" }, { CU_TRACK_GROUP, "group" },
    { CU_TRACK_FX, "FX Channel" }, { CU_TRACK_VCA, "VCA Fader" }, { CU_TRACK_FOLDER, "Folder" }, { CU_TRACK_SAMPLER, "sampler" },
};

const char* classOf(uint32_t type)
{
    for (const TrackClass& c : kClasses)
        if (c.type == type) return c.name;
    return nullptr;
}

// Of a track that is in no project yet. A group or FX track left without one stays without speakers for good: what goes into it is
// silent, and Cubase's Export Audio Mixdown never ends for a track routed there.
bool setWidth(void* event, uint32_t type, uint32_t channels)
{
    if (type == CU_TRACK_GROUP || type == CU_TRACK_FX)
        return !sym::fn<int32_t(__fastcall*)(void*, uint64_t)>("MDeviceTrackEvent::setSpeakers")(static_cast<char*>(event) + O.audio, logic::speakersOf(channels));
    return channels <= 1 || !sym::fn<int32_t(__fastcall*)(void*, void*, int32_t, uint8_t)>("PProjectAccessor::setTrackWidth")(
                                nullptr, event, static_cast<int32_t>(channels), 0);
}

} // namespace

bool resolveNewTrack(std::string& why)
{
    const char* const symbols[] = { "gTrackCreator", "PTrackCreator::create", "PProjectAccessor::setTrackWidth", "MDeviceTrackEvent::setSpeakers",
                                    "PArrangement::folderOfKind", "PArrangement::newFolderOfKind", "PProjectEdit::steps" };
    if (!sym::allResolved(symbols, std::size(symbols), why)) { why = "missing symbols: " + why; return false; }
    // The one creator there is has to be the class the flag was read in.
    void* creator = *reinterpret_cast<void**>(sym::get("gTrackCreator"));
    if (!creator || cb::at<uintptr_t*>(creator, 0)[0] != sym::get("PTrackCreator::create")) { why = "Cubase has another track creator"; return false; }
    return requireOff("PTrackCreator.sortIn", O.sortIn, why) && requireOff("MDeviceTrackEvent.kind", O.kind, why) &&
           requireOff("MDeviceTrackEvent.audio", O.audio, why) && requireOff("PProjectEdit.iface", O.edit, why);
}

bool canMakeTrack(uint32_t type) { return classOf(type) != nullptr; }

Ref newTrack(void* project, uint32_t type, uint32_t channels, void* listContext, const std::u16string* name)
{
    Ref object = makeTrack(project, classOf(type));
    // Else Cubase would take every FX, group and VCA track of the top level into a folder at the next commit, also those the user
    // has put there. Where ours goes is said by whoever makes it.
    *(*reinterpret_cast<uint8_t**>(sym::get("gTrackCreator")) + O.sortIn) = 0;
    if (!object) return object;
    if (!setWidth(eventOfObject(object.p), type, channels)) return Ref();
    if (name && !setNewName(object.p, listContext, *name)) return Ref();
    return object;
}

void* folderOfKind(void* project, void* track)
{
    void* tracks = arrangement();
    const int32_t kind = cb::at<int32_t>(eventOfObject(track), O.kind);
    auto find = [&] {
        void* event = tracks ? sym::fn<void*(__fastcall*)(void*, int32_t)>("PArrangement::folderOfKind")(tracks, kind) : nullptr;
        return event ? objectOfEvent(event) : nullptr;
    };
    if (void* folder = find()) return folder;
    ProjectEdit step;
    if (!tracks || !step) return nullptr;
    void* steps = sym::fn<void*(__fastcall*)(void*, uint8_t)>("PProjectEdit::steps")(static_cast<char*>(step.iface()) - O.edit, 1);
    if (!steps || !sym::fn<void*(__fastcall*)(void*, int32_t, void*)>("PArrangement::newFolderOfKind")(tracks, kind, steps)) return nullptr;
    step.commit(project);
    return find();
}

} // namespace cucu::service::arrange
