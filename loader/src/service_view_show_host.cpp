// Core service "cubays.exp.view": the project window (service_view_internal.h): its Track List, the time it shows, and the
// editor in its Lower Zone.
#include <windows.h>
#include <array>
#include <iterator>
#include <string>
#include <utility>
#include <vector>
#include "cubase.h"
#include "service_chain_internal.h"
#include "service_checks.h"
#include "service_view_internal.h"
#include "symbols.h"

namespace cucu::service::view {

namespace {

constexpr GUID kAccessorCls  { 0x8CE7BC0B, 0xC306, 0x4A00, { 0x9E, 0xA1, 0x47, 0xF2, 0x64, 0x79, 0x63, 0xBF } };   // PProjectControllerAccessor
constexpr GUID kTrackScroll  { 0x146598E5, 0x90E9, 0x44B7, { 0x8A, 0xBB, 0x53, 0xA7, 0x8E, 0x0D, 0x7E, 0x43 } };   // of SkiProjectController
constexpr GUID kZoneProvider { 0x6F03F5C3, 0xFF42, 0x45F6, { 0xB9, 0xAD, 0x18, 0x39, 0xFF, 0xA5, 0x2D, 0x29 } };   // ProjectWindowContextProvider

using TimeFn    = void* (__fastcall*)(void* time, const void* domain, double value);
using EndTimeFn = void (__fastcall*)(void* time);
using PushFn    = void (__fastcall*)(void* controller);

struct {
    TimeFn         makeTime = nullptr;
    EndTimeFn      endTime = nullptr;
    PushFn         pushZoom = nullptr;
    const void*    seconds = nullptr;
    const uint8_t* follows = nullptr;
    int32_t vsWindow = 0, vsAccess = 0, vsScroll = 0, vsRange = 0, vsZoom = 0, vsShow = 0, vsShown = 0, offController = 0, offTime = 0;
} a;

struct Time {
    explicit Time(double seconds) { a.makeTime(bytes.data(), a.seconds, seconds); }
    ~Time() { a.endTime(bytes.data()); }
    double value() { return cb::at<double>(bytes.data(), a.offTime); }
    std::array<void*, 16> bytes{};      // more than it needs
};

void* objectBehind(void* iface, const char* cls)
{
    const auto* iid = reinterpret_cast<const GUID*>(sym::get("FObject::iid"));
    arrange::Ref object = arrange::query(iface, *iid);
    return object && cb::isTypeOfCached(object.p, cls) ? object.p : nullptr;      // its owner keeps it for this turn
}

// Where the editor is among the project window's zones. Cubase reads it, and it is laid out as in Cubase's own runtime.
const std::vector<std::string>& editorTab()
{
    static const std::vector<std::string> path{ "project", "lowerzone", "EditorZoneID" };
    return path;
}

using ToPixelFn = uint8_t (*)(void* converter, const void* time, int32_t* pixel);
struct Scroll {
    ToPixelFn toPixel = nullptr;
    int32_t offConverter = 0, offScroller = 0, offValue = 0, offControl = 0, vsChange = 0, vsUpdate = 0;
} g_scroll;

bool askZones(int32_t slot)
{
    void* c = windowController();
    const arrange::Ref zones = c ? arrange::query(c, kZoneProvider) : arrange::Ref();
    return zones && cb::className(zones.p) == "ProjectWindowContextProvider" && cb::vcall<uint8_t>(zones.p, slot, &editorTab()) != 0;
}

} // namespace

bool resolveShow(std::string& why)
{
    const char* syms[] = { "TTime::ctor", "TTime::dtor", "gSecondsDomain", "gEditorFollowsSelection", "FObject::iid", "PTimeEditController::pushZoom", "PTimeEditController::zoomToRange",
                           "PTimeEditController::visibleRange", "SkiProjectController::scrollToTrack", "ProjectZones::show", "ProjectZones::isShown", "MRoot::projectWindow" };
    std::string missing;
    if (!sym::allResolved(syms, std::size(syms), missing)) { why = "missing symbols: " + missing; return false; }
    a.makeTime = sym::fn<TimeFn>("TTime::ctor");
    a.endTime = sym::fn<EndTimeFn>("TTime::dtor");
    a.pushZoom = sym::fn<PushFn>("PTimeEditController::pushZoom");
    a.seconds = reinterpret_cast<const void*>(sym::get("gSecondsDomain"));
    a.follows = reinterpret_cast<const uint8_t*>(sym::get("gEditorFollowsSelection"));
    const std::pair<const char*, int32_t*> offs[] = {
        { "IProject.vslot.getWindow", &a.vsWindow }, { "ProjectControllerAccessor.vslot.controllerOf", &a.vsAccess }, { "TrackScroll.vslot.scrollToTrack", &a.vsScroll },
        { "PTimeEditController.vslot.visibleRange", &a.vsRange }, { "PTimeEditController.vslot.zoomToRange", &a.vsZoom }, { "ProjectZones.vslot.show", &a.vsShow },
        { "ProjectZones.vslot.isShown", &a.vsShown }, { "UWindow.controller", &a.offController }, { "TTime.value", &a.offTime },
    };
    for (const auto& [name, dst] : offs)
        if (!requireOff(name, *dst, why)) return false;
    const char* time = ".?AVMTimeEditController@Steinberg@@";
    const char* zones = ".?AVProjectWindowContextProvider@ZoneComponents@Steinberg@@";
    return chain_internal::checkSlots({
        { ".?AVMRoot@Steinberg@@", sym::off("MRoot.projectIface", 0), a.vsWindow, "MRoot::projectWindow" },
        { ".?AVPProjectControllerAccessor@Steinberg@@", 0x10, a.vsAccess, nullptr },      // cubase-number-ok: which of its bases, the vtable is searched for by it
        { ".?AVSkiProjectController@Steinberg@@", 0x18, a.vsScroll, "SkiProjectController::scrollToTrack" },   // cubase-number-ok: as above
        { time, 0, a.vsRange, "PTimeEditController::visibleRange" }, { time, 0, a.vsZoom, "PTimeEditController::zoomToRange" },
        { zones, 0x10, a.vsShow, "ProjectZones::show" }, { zones, 0x10, a.vsShown, "ProjectZones::isShown" },   // cubase-number-ok: as above
    }, why);
}

bool resolveScroll(std::string& why)
{
    const char* syms[] = { "TimeConverter::timeToPixel", "PTimeEditController::updateViews", "UScrollValue::change" };
    std::string missing;
    if (!sym::allResolved(syms, std::size(syms), missing)) { why = "missing symbols: " + missing; return false; }
    g_scroll.toPixel = sym::fn<ToPixelFn>("TimeConverter::timeToPixel");
    const std::pair<const char*, int32_t*> offs[] = {
        { "PTimeEditController.converter", &g_scroll.offConverter }, { "PTimeEditController.scroller", &g_scroll.offScroller },
        { "PTimeEditController.vslot.updateViews", &g_scroll.vsUpdate }, { "TimeScroller.value", &g_scroll.offValue },
        { "UScrollValue.control", &g_scroll.offControl }, { "UScrollValue.vslot.change", &g_scroll.vsChange },
    };
    for (const auto& [name, dst] : offs)
        if (!requireOff(name, *dst, why)) return false;
    return chain_internal::checkSlots({
        { ".?AVMTimeEditController@Steinberg@@", 0, g_scroll.vsUpdate, "PTimeEditController::updateViews" },
        { ".?AVUScrollValue@Steinberg@@", g_scroll.offControl, g_scroll.vsChange, "UScrollValue::change" },
    }, why);
}

void* projectWindow()
{
    void* project = arrange::activeProject();
    return project ? objectBehind(cb::vcall<void*>(project, a.vsWindow), "UWindow") : nullptr;
}

void* windowController()
{
    void* window = projectWindow();
    return window ? objectBehind(cb::at(window, a.offController), "MTimeEditController") : nullptr;
}

bool windowHidden()
{
    void* hwnd = nullptr;
    return cb::activeProjectWindow(hwnd) && (!hwnd || IsIconic(static_cast<HWND>(hwnd)) || !IsWindowVisible(static_cast<HWND>(hwnd)));
}

bool scrollToTrack(void* track)
{
    const arrange::Ref accessor = arrange::createInstance(kAccessorCls);
    const arrange::Ref scroll = accessor ? arrange::query(cb::vcall<void*>(accessor.p, a.vsAccess, cb::activeRoot()), kTrackScroll) : arrange::Ref();
    return scroll && cb::vcall<int32_t>(scroll.p, a.vsScroll, arrange::eventOfObject(track)) == 0;
}

bool visibleSeconds(double& start, double& end)
{
    void* c = windowController();
    if (!c) return false;
    Time from(0), to(0);
    if (!cb::vcall<uint8_t>(c, a.vsRange, static_cast<void*>(from.bytes.data()), static_cast<void*>(to.bytes.data()))) return false;
    start = from.value();
    end = to.value();
    return true;
}

bool zoomToSeconds(double start, double end)
{
    void* c = windowController();
    if (!c) return false;
    a.pushZoom(c);
    Time from(start), to(end);
    // The two switches: the other views of the window follow, and there is some room on both sides.
    return cb::vcall<uint8_t>(c, a.vsZoom, static_cast<void*>(from.bytes.data()), static_cast<void*>(to.bytes.data()), uint8_t(1), uint8_t(1), int64_t(0), uint8_t(0)) != 0;
}

bool scrollToSeconds(double start)
{
    void* c = windowController();
    if (!c) return false;
    void* converter = cb::at(c, g_scroll.offConverter);
    void* scroller = cb::at(c, g_scroll.offScroller);
    void* value = scroller ? cb::at(scroller, g_scroll.offValue) : nullptr;
    if (!converter || cb::className(value) != "UScrollValue") return false;
    Time from(start);
    int32_t pixel = 0;
    if (!g_scroll.toPixel(converter, from.bytes.data(), &pixel)) return false;
    // As zoomToRange does it, without its new scale: the position of the scroll bar, then the views that follow.
    cb::vcall<void>(static_cast<char*>(value) + g_scroll.offControl, g_scroll.vsChange, pixel);
    cb::vcall<void>(c, g_scroll.vsUpdate, uint8_t(1));
    return true;
}

bool editorShown() { return askZones(a.vsShown); }
bool openEditor() { return askZones(a.vsShow); }
bool editorFollowsSelection() { return *a.follows != 0; }

void* controllerOf(void* window) { return objectBehind(cb::at(window, a.offController), "GEditController"); }

} // namespace cucu::service::view
