// cubays.exp.arrange: the edits of whole tracks: made, named, deleted, put elsewhere in the Track List, coloured. Track versions
// are in service_arrange_versions.cpp and service_arrange_edit.cpp.
#include <algorithm>
#include "cubase.h"
#include "mixer_jobs.h"
#include "service_abi_logic.h"
#include "service_arrange_edit_internal.h"
#include "service_color_internal.h"

namespace cucu::service::arrange {

namespace {

bool isTrackThere(void* project, void* track)
{
    const std::vector<void*> all = allTracks(project);
    return std::find(all.begin(), all.end(), track) != all.end();
}

std::vector<void*> topTracks(void* project)
{
    const Ref top = projectObject(project);
    return top ? childrenOf(top.p) : std::vector<void*>{};
}

// The tracks in `folder`, null: those of the top level.
std::vector<void*> tracksIn(void* project, void* folder) { return folder ? childrenOf(folder) : topTracks(project); }

// A place in the Track List: a folder (null: the top level) and how many of its other tracks are above.
struct Place { void* folder = nullptr; std::vector<void*> others; size_t index = 0; };

// `moving`: the track that goes there, null: a new one.
Verdict findPlace(const Project& project, CuTrack before, CuTrack after, CuTrack folder, void* moving, Place& out)
{
    if ((before != nullptr) + (after != nullptr) + (folder != nullptr) > 1)
        return refuse(CU_ARR_BAD_ARG, -1, "only one of before, after and folder can say the place");
    TrackRef beside;
    if (CuTrack said = before ? before : after ? after : folder)
        if (Verdict v = findTrack(said, beside); !v.ok()) return v;
    if (moving && beside.object == moving) return refuse(CU_ARR_BAD_ARG, -1, "a track cannot go beside or into itself");
    if (folder && beside.kind != tracks::Kind::Folder) return refuse(CU_ARR_WRONG_KIND, -1, "this track is not a folder");
    const std::vector<void*> tops = topTracks(project.iface);
    if (tops.empty()) return cubaseRefused("open the track list");
    out.folder = folder ? beside.object : beside.object ? folderOf(beside.object) : nullptr;
    // The first track of all is the Input/Output folder.
    if (out.folder == tops.front() || (before && beside.object == tops.front()))
        return refuse(CU_ARR_WRONG_KIND, -1, "no track can go above or into the Input/Output folder");
    for (void* f = out.folder; f && moving; f = folderOf(f))
        if (f == moving) return refuse(CU_ARR_BAD_ARG, -1, "a folder cannot go into itself");
    out.others = tracksIn(project.iface, out.folder);
    std::erase(out.others, moving);
    const auto at = folder || !beside.object ? out.others.end() : std::find(out.others.begin(), out.others.end(), beside.object);
    if (beside.object && !folder && at == out.others.end()) return cubaseRefused("find the place in the track list");
    out.index = static_cast<size_t>(at - out.others.begin()) + (after ? 1 : 0);
    return {};
}

// Puts a track that is in the project there, when Cubase would let the user drop it there.
Verdict moveTo(const Project& project, void* track, const Place& to)
{
    std::vector<void*> want = to.others;
    want.insert(want.begin() + static_cast<std::ptrdiff_t>(to.index), track);
    if (tracksIn(project.iface, to.folder) == want) return {};
    const Ref list = contextFor(project.iface, to.folder);
    if (!list) return cubaseRefused("open the list of tracks");
    if (!mayGo(track, to.folder, list.p)) return refuse(CU_ARR_WRONG_KIND, -1, "Cubase does not let this track go there");
    // The index is that of the track it goes above, with the moved one still counted when it is in the same list.
    const std::vector<void*> now = tracksIn(project.iface, to.folder);
    const auto next = to.index < to.others.size() ? std::find(now.begin(), now.end(), to.others[to.index]) : now.end();
    ProjectEdit step;
    if (!step || !step.place(list.p, track, static_cast<int>(next - now.begin()))) return cubaseRefused("move the track");
    step.commit(project.iface);
    return tracksIn(project.iface, to.folder) == want ? Verdict{} : cubaseRefused("move the track there");
}

// Besides the group channel it has for itself.
bool hasOthersIn(void* folder)
{
    const std::vector<void*> in = childrenOf(folder);
    return std::any_of(in.begin(), in.end(), [](void* t) { return !belongsToFolder(t); });
}

bool hasChannelFolder(uint32_t type) { return type == CU_TRACK_GROUP || type == CU_TRACK_FX || type == CU_TRACK_VCA; }

} // namespace

int editTrackCreate(const CuHost* self, const CuArrTrackNew* spec, CuTrack* out)
{
    if (out) *out = nullptr;
    return editing(self, [&](const Project& project, Edits::Edit&) -> Verdict {
        CuArrTrackNew want{};
        std::u16string name;
        if (!out || !abi::copyIn(spec, offsetof(CuArrTrackNew, after), want)) return refuse(CU_ARR_BAD_ARG, -1, "no spec, or no place for the track");
        if (!canMakeTrack(want.type)) return refuse(CU_ARR_WRONG_KIND, -1, "tracks of type %u cannot be created", want.type);
        if (want.nameUtf8 && !textOk(want.nameUtf8, name)) return refuse(CU_ARR_BAD_ARG, -1, "the name is empty or not UTF-8");
        if (want.reserved || !channelsOk(want.type, want.channels))
            return refuse(CU_ARR_BAD_ARG, -1, "an audio, group or FX track has 1, 2 or 6 channels, the others are as Cubase makes them (0)");
        Place place;
        if (Verdict v = findPlace(project, want.before, want.after, want.folder, nullptr, place); !v.ok()) return v;
        if (place.folder && !mayGoNew(want.type, place.folder)) return refuse(CU_ARR_WRONG_KIND, -1, "the instrument stack does not take this track");

        const Ref top = contextFor(project.iface, nullptr);
        Ref track = top ? newTrack(project.iface, want.type, want.channels, top.p, want.nameUtf8 ? &name : nullptr) : Ref();
        void* object = track.p;
        if (!object) return cubaseRefused("create the track");
        if (hasChannelFolder(want.type) && !want.before && !want.after && !want.folder) {
            place.folder = folderOfKind(project.iface, object);
            if (!place.folder) return cubaseRefused("open its folder for such tracks");
            place.others = childrenOf(place.folder);
            place.index = place.others.size();
        }
        const Ref list = contextFor(project.iface, place.folder);
        ProjectEdit step;
        if (!list || !step || !step.insert(list.p, track)) return cubaseRefused("add the track to the project");
        step.commit(project.iface);
        if (!isTrackThere(project.iface, object)) return cubaseRefused("add the track to the project");
        if (Verdict v = moveTo(project, object, place); !v.ok()) return v;
        *out = handleOf(object);
        if (!*out) return cubaseRefused("read the track list");
        rememberNewTrack(*out, project.id);
        return {};
    });
}

int editTrackRename(const CuHost* self, CuTrack track, const char* nameUtf8)
{
    return editing(self, [&](const Project& project, Edits::Edit&) -> Verdict {
        TrackRef t;
        std::u16string name;
        if (!textOk(nameUtf8, name)) return refuse(CU_ARR_BAD_ARG, -1, "the name is empty or not UTF-8");
        if (Verdict v = findTrack(track, t); !v.ok()) return v;
        if (t.kind == tracks::Kind::Folder || t.kind == tracks::Kind::Other)
            return refuse(CU_ARR_WRONG_KIND, -1, "this kind of track cannot be renamed here");
        const Ref list = contextOfTrackList(project.iface, t.object);
        ProjectEdit step;
        if (!list || !step || !step.setName(t.object, list.p, name)) return cubaseRefused("rename the track");
        step.commit(project.iface);
        return nameOf(t.object) == nameUtf8 ? Verdict{} : cubaseRefused("give the track this name");
    });
}

int editTrackDelete(const CuHost* self, CuTrack track)
{
    return editing(self, [&](const Project& project, Edits::Edit&) -> Verdict {
        TrackRef t;
        if (Verdict v = findTrack(track, t); !v.ok()) return v;
        const bool folder = t.kind == tracks::Kind::Folder;
        if (!folder && t.kind != tracks::Kind::Midi && t.kind != tracks::Kind::Instrument && t.kind != tracks::Kind::Audio &&
            t.kind != tracks::Kind::Group && t.kind != tracks::Kind::Fx && t.kind != tracks::Kind::Vca && t.kind != tracks::Kind::Sampler)
            return refuse(CU_ARR_WRONG_KIND, -1, "this kind of track cannot be deleted here");
        // Cubase would delete them with it.
        if (midiTrackOf(t.object)) return refuse(CU_ARR_WRONG_KIND, -1, "an instrument stack cannot be deleted here");
        if (folder && hasOthersIn(t.object)) return refuse(CU_ARR_WRONG_KIND, -1, "there are tracks in the folder: move or delete them first");
        if (Verdict v = checkLocks(t, nullptr); !v.ok()) return v;
        if (Verdict v = checkTyping(); !v.ok()) return v;
        if (!mayDeleteTrack(t.object)) return refuse(CU_ARR_WRONG_KIND, -1, "Cubase does not delete this track: it belongs to its folder, or it is a fixed one");
        if (!mixer_jobs::runWaiting()) return refuse(CU_ARR_BUSY, -1, "Cubase is still writing a change of the mixer into its history");
        const Ref list = contextOfTrackList(project.iface, t.object);
        ProjectEdit step;
        if (!list || !step || !step.remove(list.p, t.object)) return cubaseRefused("delete the track");
        step.commit(project.iface);
        return isTrackThere(project.iface, t.object) ? cubaseRefused("delete the track") : Verdict{};
    });
}

int editTrackMove(const CuHost* self, CuTrack track, CuTrack above)
{
    return editing(self, [&](const Project& project, Edits::Edit&) -> Verdict {
        TrackRef t, before;
        if (Verdict v = findTrack(track, t); !v.ok()) return v;
        if (above)
            if (Verdict v = findTrack(above, before); !v.ok()) return v;
        if (t.object == before.object) return refuse(CU_ARR_BAD_ARG, -1, "a track cannot go above itself");
        Place to{ folderOf(t.object), tracksBeside(project.iface, t.object) };
        std::erase(to.others, t.object);
        const auto at = above ? std::find(to.others.begin(), to.others.end(), before.object) : to.others.end();
        if (above && at == to.others.end()) return refuse(CU_ARR_WRONG_KIND, -1, "the two tracks are not in the same folder");
        const Ref top = projectObject(project.iface);
        const std::vector<void*> tops = top ? childrenOf(top.p) : std::vector<void*>{};
        if (tops.empty() || tops.front() == t.object || tops.front() == before.object)
            return refuse(CU_ARR_WRONG_KIND, -1, "the Input/Output folder stays the first one");
        to.index = static_cast<size_t>(at - to.others.begin());
        return moveTo(project, t.object, to);
    });
}

int editTrackPlace(const CuHost* self, CuTrack track, const CuArrTrackPlace* place)
{
    return editing(self, [&](const Project& project, Edits::Edit&) -> Verdict {
        CuArrTrackPlace want{};
        TrackRef t;
        Place to;
        if (!abi::copyIn(place, sizeof(CuArrTrackPlace), want) || want.reserved) return refuse(CU_ARR_BAD_ARG, -1, "no place");
        if (Verdict v = findTrack(track, t); !v.ok()) return v;
        const std::vector<void*> tops = topTracks(project.iface);
        void* from = folderOf(t.object);
        if (!tops.empty() && t.object == tops.front()) return refuse(CU_ARR_WRONG_KIND, -1, "the Input/Output folder stays the first one");
        if (Verdict v = findPlace(project, want.before, want.after, want.folder, t.object, to); !v.ok()) return v;
        if (to.folder != from && ((!tops.empty() && from == tops.front()) || belongsToFolder(t.object)))
            return refuse(CU_ARR_WRONG_KIND, -1, "this track belongs to its folder");
        return moveTo(project, t.object, to);
    });
}

int editTrackColor(const CuHost* self, CuTrack track, int32_t slot)
{
    return editing(self, [&](const Project&, Edits::Edit&) -> Verdict {
        namespace color = colorInternal;
        TrackRef t;
        std::string why;
        if (Verdict v = findTrack(track, t); !v.ok()) return v;
        if (!color::ensureCoreSyms(false, why)) return refuse(CU_ARR_WRONG_KIND, -1, "colours cannot be set in this Cubase: %s", why.c_str());
        void* root = color::activeProjectRoot();
        void* palette = color::activeProjectPalette(root);
        if (!root || !palette) return cubaseRefused("show the colours of the project");
        if (slot < -1 || slot >= color::palCount(palette)) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the project has no colour %d", slot);
        int32_t now = -1;
        if (!color::setTrackColorSlot(root, t.event, slot, u"Track Color")) return cubaseRefused("colour the track");
        color::farbOfObject(t.event, now);
        return now == slot ? Verdict{} : cubaseRefused("give the track this colour");
    });
}

} // namespace cucu::service::arrange
