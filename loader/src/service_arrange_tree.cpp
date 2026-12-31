// cubays.exp.arrange: every track of the project with its place, in sight or not. The project window makes its list from the
// same tree (0x2E21ED0): it leaves out what is marked as hidden, and does not go into a closed folder.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <set>
#include "cubase.h"
#include "kept_walk.h"
#include "log.h"
#include "model.h"
#include "service_abi_logic.h"
#include "service_arrange_internal.h"
#include "service_arrange_tree_logic.h"

namespace cucu::service::arrange {

namespace {

struct Slots {
    int32_t groupTrack, midiTrack;
    int32_t folder, flags, expanded;
    int32_t channelValues, lookup, value, getInt;
} S;

constexpr const char* kFolder = ".?AVMFolderTrack@Steinberg@@";
constexpr SlotNeed<Slots> kNeeds[] = {
    { &Slots::groupTrack, "IFolderTrack.vslot.groupTrack", kFolder, 0x1D8, "MFolderTrack::groupTrack" },
    { &Slots::midiTrack,  "IFolderTrack.vslot.midiTrack",  kFolder, 0x1D8, "MFolderTrack::midiTrack" },
};

bool marked(const char* mark, void* track) { return sym::fn<uint8_t(__fastcall*)(void*)>(mark)(eventOfObject(track)) != 0; }

void* ownTrack(void* folder, int32_t slot)
{
    void* event = isFolder(folder) ? cb::vcall<void*>(static_cast<char*>(eventOfObject(folder)) + S.folder, slot) : nullptr;
    return event ? objectOfEvent(event) : nullptr;
}

// A value of a channel by its name, as an integer; `none` when it has no such value.
int32_t channelValue(void* track, const char* name, int32_t none)
{
    void* channel = track ? cb::trackDeviceNode(trackOf(eventOfObject(track))) : nullptr;
    if (!channel || !cb::isTypeOfCached(channel, "PMixerChannel")) return none;
    void* value = cb::vcall<void*>(static_cast<char*>(channel) + S.channelValues, S.lookup, name);
    return value && cb::isTypeOfCached(value, "Binding::Value") ? cb::vcall<int32_t>(static_cast<char*>(value) + S.value, S.getInt) : none;
}

// The stack plays its layer n through MIDI send n of its own MIDI track (0x27BD730).
bool layerOn(void* stack, int layer)
{
    char name[32];
    std::snprintf(name, sizeof name, "sends:slot%d:on", layer);
    return channelValue(midiTrackOf(stack), name, 1) != 0;
}

struct Tree {
    std::vector<void*> objects;
    std::vector<TreeTrack> tracks;
};

void read(const std::vector<void*>& list, int folder, Tree& tree)
{
    for (void* object : list) {
        void* event = eventOfObject(object);
        const bool isOne = isFolder(object);
        TreeTrack t;
        t.folder = folder;
        t.stack = midiTrackOf(object) != nullptr;
        t.closed = isOne && !(static_cast<uint32_t>(cb::at<int32_t>(event, S.flags)) & static_cast<uint32_t>(S.expanded));
        t.hidden = marked("MTrackEvent::isHidden", object) || marked("MTrackEvent::isFiltered", object);
        t.banned = marked("MTrackEvent::isBanned", object);
        t.instrument = cb::isTypeOfCached(event, "MInstrumentTrackEvent");
        t.io = isOne && !t.stack && tree.tracks.empty();         // the first of all, as for trackPlace
        const int here = static_cast<int>(tree.tracks.size());
        tree.objects.push_back(object);
        tree.tracks.push_back(t);
        if (isOne) read(childrenOf(object), here, tree);
    }
}

Tree readTree(void* project)
{
    Tree tree;
    if (const Ref top = projectObject(project)) read(childrenOf(top.p), -1, tree);
    std::vector<cb::ListedTrack> rows;
    std::set<void*> upper;
    if (cb::listedTracks(rows))
        for (const cb::ListedTrack& row : rows) if (row.upper) upper.insert(row.trackEvent);
    for (size_t i = 0; !upper.empty() && i < tree.objects.size(); ++i) tree.tracks[i].upper = upper.count(eventOfObject(tree.objects[i])) != 0;
    answer(tree.tracks);
    return tree;
}

// For the model: every track the user has.
bool projectTracks(std::vector<cb::ListedTrack>& out)
{
    out.clear();
    return guarded([&] {
        void* project = activeProject();
        static kept::List<cb::ListedTrack> last;
        if (!project || last.get(project, out)) return;
        const std::vector<void*> all = allTracks(project);
        for (void* object : all) {
            if (isBanned(object)) continue;
            cb::ListedTrack t;
            t.trackEvent = eventOfObject(object);
            t.track = trackOf(t.trackEvent);
            t.vtable = cb::at<uintptr_t>(t.trackEvent, 0);
            out.push_back(t);
        }
        last.put(project, out);
    });
}

} // namespace

bool resolveTree(std::string& why)
{
    const char* const symbols[] = { "MTrackEvent::isHidden", "MTrackEvent::isBanned", "MTrackEvent::isFiltered", "MFolderTrack::groupTrack", "MFolderTrack::midiTrack" };
    if (!sym::allResolved(symbols, std::size(symbols), why)) { why = "missing symbols: " + why; return false; }
    const bool ok = resolveSlots(S, kNeeds, why) && requireOff("MFolderTrack.folder", S.folder, why) && requireOff("MTrackEvent.flags", S.flags, why) &&
                    requireOff("MTrackEvent.flag.expanded", S.expanded, why) && requireOff("Channel.icontroller", S.channelValues, why) &&
                    requireOff("IController.vslot.lookupValue", S.lookup, why) && requireOff("BindingValue.ivalue", S.value, why) &&
                    requireOff("IValue.vslot.getInt", S.getInt, why);
    if (ok) model::setProjectTracks(projectTracks);
    return ok;
}

bool isBanned(void* track) { return marked("MTrackEvent::isBanned", track); }
void* midiTrackOf(void* folder) { return ownTrack(folder, S.midiTrack); }

int layersOf(void* stack)
{
    const std::vector<void*> in = childrenOf(stack);
    const auto played = std::count_if(in.begin(), in.end(), [](void* object) { return cb::isTypeOfCached(eventOfObject(object), "MInstrumentTrackEvent"); });
    return std::min(static_cast<int>(played), logic::kStackLayers);
}

void* stackOfMidiTrack(void* track)
{
    void* folder = folderOf(track);
    return folder && midiTrackOf(folder) == track ? folder : nullptr;
}

int listAllTracks(CuArrTrack* out, int cap)
{
    if (cap < 0 || (out && cap && out[0].structSize < sizeof(CuArrTrack))) return CU_ARR_BAD_ARG;
    const size_t stride = out && cap ? out[0].structSize : 0;
    return reading("trackListAll", [&](const Project& project) -> int {
        const Tree tree = readTree(project.iface);
        std::vector<CuTrack> handles;
        for (size_t i = 0; i < tree.objects.size(); ++i) {
            handles.push_back(tree.tracks[i].banned ? nullptr : handleOf(tree.objects[i]));
            if (!handles[i] && !tree.tracks[i].banned) return CU_ARR_BUSY;
        }
        int count = 0;
        for (size_t i = 0; i < tree.objects.size(); ++i) {
            const TreeTrack& t = tree.tracks[i];
            if (t.banned) continue;
            if (stride && count < cap) {
                void* object = tree.objects[i];
                void* channel = isFolder(object) ? ownTrack(object, S.groupTrack) : object;
                const tracks::Info info = model::infoOfEvent(handles[i], eventOfObject(object), trackOf(eventOfObject(object)));
                CuArrTrack row{};
                row.structSize = sizeof row;
                row.type = static_cast<uint32_t>(model::trackType(info.kind));
                row.track = handles[i];
                row.folder = t.folder < 0 ? nullptr : handles[static_cast<size_t>(t.folder)];
                row.infoFlags = static_cast<uint32_t>(model::trackFlags(info) | (t.listed ? CU_TRACK_LISTED : 0));
                row.flags = (t.closed ? CU_ARR_TRACK_CLOSED : 0) | (t.hidden ? CU_ARR_TRACK_HIDDEN : 0) | (t.stack ? CU_ARR_TRACK_STACK : 0) |
                            (t.layer && !layerOn(tree.objects[static_cast<size_t>(t.folder)], t.layer) ? CU_ARR_TRACK_LAYER_OFF : 0);
                row.flags |= (t.io ? CU_ARR_TRACK_IO : 0) | (t.upper ? CU_ARR_TRACK_UPPER : 0);
                row.colorArgb = info.hasColor ? info.color : 0;
                row.number = std::max(0, channelValue(channel, "mixerIndex", 0));
                row.layer = t.layer;
                abi::copyUtf8Z(row.nameUtf8, sizeof row.nameUtf8, info.name);
                std::memcpy(reinterpret_cast<char*>(out) + static_cast<size_t>(count) * stride, &row, sizeof row);
            }
            ++count;
        }
        return count;
    });
}

} // namespace cucu::service::arrange
