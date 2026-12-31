// cubays.exp.arrange: a track put elsewhere in the Track List the way a drag does it. Its command keeps the output for Undo when
// the track comes into or out of a folder with a group channel; IProjectEdit::moveTrack (0x2729440) does not.
#include <iterator>
#include "cubase.h"
#include "service_arrange_internal.h"
#include "symbols.h"

namespace cucu::service::arrange {

namespace {

struct Slots {
    int32_t mayGo, takes;
    int32_t folder, edit, contextIface, contextList;
} S;

constexpr SlotNeed<Slots> kNeeds[] = {
    { &Slots::mayGo, "MTrackEvent.vslot.mayGo",  ".?AVMMidiTrackEvent@Steinberg@@", 0, "MTrackEvent::mayGo" },
    { &Slots::mayGo, "MTrackEvent.vslot.mayGo",  ".?AVMInstrumentTrackEvent@Steinberg@@", 0, "MTrackEvent::mayGo" },
    { &Slots::mayGo, "MTrackEvent.vslot.mayGo",  ".?AVMAudioTrackEvent@Steinberg@@", 0, "MTrackEvent::mayGo" },
    { &Slots::mayGo, "MTrackEvent.vslot.mayGo",  ".?AVMSamplerTrackEvent@Steinberg@@", 0, "MTrackEvent::mayGo" },
    { &Slots::mayGo, "MTrackEvent.vslot.mayGo",  ".?AVMDrumTrackEvent@DrumTrack@Steinberg@@", 0, "MTrackEvent::mayGo" },
    { &Slots::mayGo, "MTrackEvent.vslot.mayGo",  ".?AVMFolderTrack@Steinberg@@", 0, "MTrackEvent::mayGo" },
    { &Slots::mayGo, "MTrackEvent.vslot.mayGo",  ".?AVMDeviceTrackEvent@Steinberg@@", 0, "MDeviceTrackEvent::mayGo" },
    { &Slots::takes, "IFolderTrack.vslot.takes", ".?AVMFolderTrack@Steinberg@@", 0x1D8, "MFolderTrack::takes" },
};

void* listOf(void* context) { return cb::at(static_cast<char*>(context) - S.contextIface, S.contextList); }

// What the drag's step takes: the track of the list it goes beside, by its number there with the moved one counted.
struct Target { int32_t index; void* list; };

} // namespace

bool resolveMove(std::string& why)
{
    const char* const symbols[] = { "MTrackEvent::mayGo", "MDeviceTrackEvent::mayGo", "MFolderTrack::takes", "MTrackEvent::partOfList",
                                    "TrackDrag::addSteps", "PProjectEdit::steps" };
    if (!sym::allResolved(symbols, std::size(symbols), why)) { why = "missing symbols: " + why; return false; }
    return resolveSlots(S, kNeeds, why) && requireOff("MFolderTrack.folder", S.folder, why) && requireOff("PProjectEdit.iface", S.edit, why) &&
           requireOff("MEditContext.iface", S.contextIface, why) && requireOff("MContext.list", S.contextList, why);
}

bool mayGo(void* track, void* folder, void* context)
{
    return cb::vcall<uint8_t>(eventOfObject(track), S.mayGo, listOf(context), folder ? eventOfObject(folder) : nullptr) != 0;
}

bool mayGoNew(uint32_t type, void* folder)
{
    if (!midiTrackOf(folder)) return true;
    return type == CU_TRACK_INSTRUMENT && cb::vcall<uint8_t>(static_cast<char*>(eventOfObject(folder)) + S.folder, S.takes, static_cast<void*>(nullptr)) != 0;
}

bool ProjectEdit::place(void* context, void* track, int index)
{
    void* event = eventOfObject(track);
    void* steps = sym::fn<void*(__fastcall*)(void*, uint8_t)>("PProjectEdit::steps")(static_cast<char*>(edit_.p) - S.edit, 1);
    if (!steps) return false;
    Target target{ index, listOf(context) };
    // The part of a divided list it is in already, so it stays there; 0 = above the track at the index, or at the end when there is none.
    void* part = sym::fn<void*(__fastcall*)(void*)>("MTrackEvent::partOfList")(event);
    sym::fn<void(__fastcall*)(void*, void*, void*, int32_t, const Target*, uint8_t)>("TrackDrag::addSteps")(event, part, steps, 0, &target, 0);
    return true;
}

} // namespace cucu::service::arrange
