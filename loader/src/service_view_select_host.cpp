// Core service "cubays.exp.view": Cubase's own ways to select (service_view_internal.h).
#include <array>
#include <iterator>
#include <string>
#include <utility>
#include <vector>
#include "cubase.h"
#include "hooks.h"
#include "service_chain_internal.h"
#include "service_checks.h"
#include "service_view_internal.h"
#include "symbols.h"

namespace cucu::service::view {

namespace {

using CtorFn    = void* (__fastcall*)(void*);
using DtorFn    = void (__fastcall*)(void*);
using AppendFn  = void (__fastcall*)(void* list, void* item);
using MessageFn = void* (__fastcall*)(void* message, const char* id);
using SetFn     = void (__fastcall*)(void* attributes, const char* name, void* object, uint8_t owned);
using RemoveFn  = void (__fastcall*)(void* queue, void* target, void* message);
using FirstFn   = void* (__fastcall*)(void* trackList, int32_t index);
using PathFn    = const void* (__fastcall*)();
using CopyFn    = void* (__fastcall*)(void* path, const void* from);
using BoolFn    = uint8_t (__fastcall*)(void* path, uint8_t otherwise);

struct {
    CtorFn    makeList = nullptr;
    DtorFn    endList = nullptr, endMessage = nullptr;
    AppendFn  append = nullptr;
    MessageFn makeMessage = nullptr;
    SetFn     setObject = nullptr;
    RemoveFn  removePosted = nullptr;
    FirstFn   trackAt = nullptr;
    PathFn    followsPath = nullptr;
    CopyFn    copyPath = nullptr;
    BoolFn    readBool = nullptr;
    void**    posted = nullptr;
    uintptr_t listVtable = 0;
    int32_t   vsIsSelected = 0, vsSelect = 0, vsNotify = 0, vsRows = 0, offHead = 0, offAttributes = 0, offRowsFlags = 0, flagRows = 0;
} a;

using Room = std::array<void*, 16>;                         // for one of Cubase's own objects on our side; none of them needs so much

// The track Cubase arms for this one: the rows of one track (its lanes) share a list, and the first of them stands for all.
void* armedFor(void* event)
{
    void* rows = cb::vcall<void*>(event, a.vsRows);
    void* first = rows && (cb::at<uint32_t>(rows, a.offRowsFlags) & static_cast<uint32_t>(a.flagRows)) ? a.trackAt(rows, 0) : nullptr;
    return first && cb::isTypeOfCached(first, "MTrackEvent") ? first : event;
}

} // namespace

bool resolveSelect(std::string& why)
{
    const char* syms[] = { "CmLinkedList::baseCtor", "CmLinkedList::append", "CmLinkedList::dtor", "FMessage::ctor", "FMessage::dtor", "FMessage::setObject", "PostedMessages::remove",
                           "gPostedMessages", "MTrackList::at", "MEvent::objectIsSelected", "MEvent::objectSelect", "MTrackEvent::objectSelect", "PTrackViewList::notify",
                           "Preferences::Path::trackFollowsEvents", "Preferences::Path::copy", "Preferences::readBool" };
    std::string missing;
    if (!sym::allResolved(syms, std::size(syms), missing)) { why = "missing symbols: " + missing; return false; }
    a.makeList = sym::fn<CtorFn>("CmLinkedList::baseCtor");
    a.append = sym::fn<AppendFn>("CmLinkedList::append");
    a.endList = sym::fn<DtorFn>("CmLinkedList::dtor");
    a.makeMessage = sym::fn<MessageFn>("FMessage::ctor");
    a.endMessage = sym::fn<DtorFn>("FMessage::dtor");
    a.setObject = sym::fn<SetFn>("FMessage::setObject");
    a.removePosted = sym::fn<RemoveFn>("PostedMessages::remove");
    a.posted = reinterpret_cast<void**>(sym::get("gPostedMessages"));
    a.trackAt = sym::fn<FirstFn>("MTrackList::at");
    a.followsPath = sym::fn<PathFn>("Preferences::Path::trackFollowsEvents");
    a.copyPath = sym::fn<CopyFn>("Preferences::Path::copy");
    a.readBool = sym::fn<BoolFn>("Preferences::readBool");
    const std::pair<const char*, int32_t*> offs[] = {
        { "IProjectObject.vslot.isSelected", &a.vsIsSelected }, { "IProjectObject.vslot.select", &a.vsSelect }, { "CmObject.vslot.notify", &a.vsNotify },
        { "MTrackEvent.vslot.rows", &a.vsRows }, { "CmLinkedList.head", &a.offHead },
        { "FMessage.attrSubobj", &a.offAttributes }, { "MTrackList.flags", &a.offRowsFlags }, { "MTrackList.flag.oneTrack", &a.flagRows },
    };
    for (const auto& [name, dst] : offs)
        if (!requireOff(name, *dst, why)) return false;
    a.listVtable = hooks::vtablesOf(std::vector<std::pair<std::string, uint32_t>>{ { ".?AVCmLinkedList@Steinberg@@", 0u } }).front();
    if (!checkVtable(a.listVtable, 0, "CmLinkedList", why)) return false;
    std::vector<chain_internal::SlotNeed> slots{ { ".?AVPTrackViewList@Steinberg@@", 0, a.vsNotify, "PTrackViewList::notify" } };
    const int32_t object = sym::off("MEvent.projectObject", 0);
    for (const char* cls : { ".?AVMMidiTrackEvent@Steinberg@@", ".?AVMInstrumentTrackEvent@Steinberg@@", ".?AVMAudioTrackEvent@Steinberg@@", ".?AVMDeviceTrackEvent@Steinberg@@",
                             ".?AVMFolderTrack@Steinberg@@", ".?AVMMidiPartEvent@Steinberg@@", ".?AVMMidiNote@Steinberg@@", ".?AVMAudioEvent@Steinberg@@" }) {
        const bool track = std::string(cls).find("Track") != std::string::npos;
        slots.push_back({ cls, object, a.vsIsSelected, "MEvent::objectIsSelected" });
        slots.push_back({ cls, object, a.vsSelect, track ? "MTrackEvent::objectSelect" : "MEvent::objectSelect" });
    }
    return chain_internal::checkSlots(slots, why);
}

bool isSelected(void* object) { return cb::vcall<uint8_t>(object, a.vsIsSelected) != 0; }
void setSelected(void* object, bool on) { cb::vcall<int32_t>(object, a.vsSelect, static_cast<void*>(nullptr), static_cast<uint8_t>(on)); }

bool tracksFollowEvents()
{
    Room path{};
    return a.readBool(a.copyPath(path.data(), a.followsPath()), 0) != 0;
}

bool selectInWindow(const std::vector<void*>& objects)
{
    void* window = projectWindow();
    if (!window) return false;
    Room list{}, message{};
    a.makeList(list.data());                                // of the base class, as every caller in Cubase finishes it itself
    list[0] = reinterpret_cast<void*>(a.listVtable);
    auto** ends = reinterpret_cast<void**>(reinterpret_cast<char*>(list.data()) + a.offHead);
    ends[0] = ends[1] = nullptr;
    for (void* object : objects) a.append(list.data(), arrange::eventOfObject(object));
    a.makeMessage(message.data(), "Select Objects");
    a.setObject(reinterpret_cast<char*>(message.data()) + a.offAttributes, "List", list.data(), 0);
    cb::vcall<int32_t>(window, a.vsNotify, static_cast<void*>(message.data()));
    a.endMessage(message.data());
    a.endList(list.data());
    return true;
}

// The two things Cubase does itself at each turn of its message loop, in its order.
void tellSelection()
{
    cb::flushDeferredUpdates();
    void* window = windowController();
    if (!window) return;
    Room message{};
    a.makeMessage(message.data(), "Idle");
    cb::vcall<int32_t>(window, a.vsNotify, static_cast<void*>(message.data()));
    a.endMessage(message.data());
}

void dropArming(const std::vector<void*>& tracks)
{
    if (tracks.empty() || !*a.posted) return;
    Room message{};
    a.makeMessage(message.data(), "TriggerRecordEnable");   // its text finds the ones that wait
    for (void* track : tracks) a.removePosted(*a.posted, armedFor(arrange::eventOfObject(track)), message.data());
    a.endMessage(message.data());
}

} // namespace cucu::service::view
