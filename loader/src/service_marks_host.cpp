// The Cubase side of cubays.exp.marks. Both frames are painted last: the one around an event after MEventViewer::drawEvent has
// drawn it, the one around a row of the Track List after PTrackControls::draw, which paints its own overlays (the grey of a
// disabled track, the line below) over the controls the same way. They are drawn with the port's draw device, whose lines may
// lie between two logical pixels: at 150 % a frame of whole logical pixels would be 1 here and 2 device pixels there.
#include <windows.h>
#include <algorithm>
#include <cstddef>
#include <iterator>
#include <unordered_set>
#include "cubase.h"
#include "hooks.h"
#include "log.h"
#include "service_checks.h"
#include "service_marks_host.h"
#include "service_marks_logic.h"
#include "service_view_internal.h"
#include "service_view_pointing.h"
#include "symbols.h"

namespace cucu::service::marks {

namespace {

constexpr int32_t kIDrawDevice = 7;                          // for PortDevice::drawDevice
constexpr int32_t kNotSmoothed = 0;

struct Offsets {
    int32_t idevice, line, mode, color, width, style, save, restore;
    int32_t draw, entry, event, selected, client, portLast;
    int32_t node, children, owner, frame;
} O;

struct {
    void*   (*drawDevice)(void* idevice, int32_t which);
    double  (*getScale)(void* idevice);
    double* (*toWindow)(void* view, double* point);
    const Box* (*getBounds)(void* view);
    void    (*invalidRect)(void* view, const Box* r);
    void*   (*makePort)(void* memory, void* client, int32_t own);
    void    (*endPort)(void* port);
    void*   (*controlsOf)(void* entry);
    const void* plain;                                       // Cubase's line style: flat ends, no dashes
} F;

struct { const char* name; ColorOf colorOf = nullptr; bool broken = false; } g_kinds[] = { { "events" }, { "tracks" } };
// The Project window draws an event through a view of its track; the Audio Part Editor and others go through the same function.
constexpr const char* kTrackViews[] = { ".?AVPMidiTrackView@Steinberg@@", ".?AVPAudioTrackView@Steinberg@@", ".?AVPLaneTrackView@Steinberg@@" };
void* g_trackViews[std::size(kTrackViews)] = {};
enum RowPiece { kBand, kLine, kStrip };                      // what a row's dark part lies between
constexpr const char* kRowPieces[] = { ".?AVMTrackEventColorPopup@Steinberg@@", ".?AVVstChanRemotedControl@Steinberg@@", ".?AVUFrame@Steinberg@@" };
void* g_rowPieces[std::size(kRowPieces)] = {};

// `f` with a guard; no object with a destructor in its frame.
template <class T> bool guarded(Kind kind, T f)
{
    auto& k = g_kinds[(int)kind];
    if (k.broken) return false;
    if (runGuarded([](void* p) { (*static_cast<T*>(p))(); }, &f)) return true;
    k.broken = true;
    CU_LOGE("cubays.exp.marks: a call into Cubase faulted; no frames around %s for the rest of this session", k.name);
    return false;
}

void paint(void* port, void* view, const Box& box, CuColor color)
{
    void* device = static_cast<char*>(port) + O.idevice;
    void* d = F.drawDevice(device, kIDrawDevice);
    const double scale = F.getScale(device);
    if (!d || !(scale >= 0.5 && scale <= 8)) return;
    double zero[2] = {};
    F.toWindow(view, zero);
    Line lines[4];
    const int n = frameOf(box, scale, zero[0], zero[1], lines);
    cb::vcall<void>(d, O.save);
    cb::vcall<void>(d, O.mode, kNotSmoothed);
    cb::vcall<void>(d, O.style, F.plain);                    // whoever drew before may have left square ends
    cb::vcall<void>(d, O.color, color);
    for (int i = 0; i < n; ++i) {
        cb::vcall<void>(d, O.width, lines[i].width);
        cb::vcall<void>(d, O.line, static_cast<const double*>(&lines[i].x0), static_cast<const double*>(&lines[i].x1));
    }
    cb::vcall<void>(d, O.restore);
}

template <class T> void eachChild(void* node, T f)                // f(node, vtable of its view or null)
{
    void* const* child = cb::at<void* const*>(node, O.children);
    for (uint64_t n = cb::at<uint64_t>(node, O.children + 8) / sizeof(void*); child && n--; ++child)
        if (void* c = *child) {
            void* owner = cb::at(c, O.owner);
            f(c, owner ? cb::at(owner, 0) : nullptr);
        }
}

// The dark part of a row: from its colour band and the line beside it to the black strip its meter stands on. All rows are
// made of the same pieces; the controls of a track in a folder begin further right.
Box darkOf(void* row)
{
    const Box all = *F.getBounds(row);
    Box dark = all;
    eachChild(cb::at(row, O.node), [&](void* controls, void*) {
        const Box& in = cb::at<const Box>(controls, O.frame);
        eachChild(controls, [&](void* piece, void* type) {
            const Box& f = cb::at<const Box>(piece, O.frame);
            if (type == g_rowPieces[kBand] || type == g_rowPieces[kLine]) dark.l = std::max(dark.l, in.l + f.r);
            else if (f.r >= in.r - in.l)
                eachChild(piece, [&](void* strip, void* what) {
                    if (what == g_rowPieces[kStrip]) dark.r = std::min(dark.r, in.l + f.l + cb::at<const Box>(strip, O.frame).l);
                });
        });
    });
    return dark.l < dark.r ? dark : all;
}

// --- hooks --------------------------------------------------------------------------------------------------------------

uint64_t (*g_drawEvent)(void*, void*, void*, void*, const Box*, const Box*, const void*) = nullptr;
uint64_t (*g_drawRow)(void*, void*, void*, void*) = nullptr;

uint64_t hkDrawEvent(void* viewer, void* event, void* context, void* port, const Box* rect, const Box* dirty, const void* extra)
{
    const uint64_t r = g_drawEvent(viewer, event, context, port, rect, dirty, extra);
    if (const CuColor color = g_kinds[0].colorOf(event))
        guarded(Kind::Event, [=] {
            if (std::find(std::begin(g_trackViews), std::end(g_trackViews), cb::at(viewer, 0)) != std::end(g_trackViews)) paint(port, viewer, *rect, color);
        });
    return r;
}

uint64_t hkDrawRow(void* row, void* a, void* b, void* c)
{
    const uint64_t r = g_drawRow(row, a, b, c);
    void* entry = cb::at(row, O.entry);
    void* track = entry ? cb::at(entry, O.event) : nullptr;
    if (const CuColor color = track ? g_kinds[1].colorOf(track) : 0)
        guarded(Kind::Track, [=] {
            alignas(std::max_align_t) char port[0x100];      // cubase-number-ok: more than it needs, Cubase's own function has room for 0xA0
            F.makePort(port, static_cast<char*>(row) + O.client, 1);
            paint(port, row, darkOf(row), cb::vcall<uint8_t>(track, O.selected) ? onLight(color) : color);
            F.endPort(port + O.portLast);
        });
    return r;
}

constexpr SlotNeed<Offsets> kRowSlots[] = {
    { &Offsets::draw, "PTrackControls.vslot.draw", ".?AVPTrackControls@Steinberg@@", 0, "PTrackControls::draw" },
    { &Offsets::draw, "PTrackControls.vslot.draw", ".?AVPAudioTrackControls@Steinberg@@", 0, "PTrackControls::draw" },
    { &Offsets::draw, "PTrackControls.vslot.draw", ".?AVPFolderTrackControls@Steinberg@@", 0, "PTrackControls::draw" },
};
struct FieldNeed { const char* name; int32_t Offsets::*to; };
constexpr FieldNeed kBoth[] = {
    { "PortDevice.idevice", &Offsets::idevice }, { "IDrawDevice.vslot.line", &Offsets::line }, { "IDrawDevice.vslot.setMode", &Offsets::mode },
    { "IDrawDevice.vslot.setColor", &Offsets::color }, { "IDrawDevice.vslot.setWidth", &Offsets::width }, { "IDrawDevice.vslot.setStyle", &Offsets::style },
    { "IDrawDevice.vslot.save", &Offsets::save }, { "IDrawDevice.vslot.restore", &Offsets::restore },
};
constexpr FieldNeed kRow[] = {
    { "PTrackControls.entry", &Offsets::entry }, { "PTrackListEntry.event", &Offsets::event }, { "MTrackEvent.vslot.isSelected", &Offsets::selected },
    { "UView.deviceClient", &Offsets::client },
    { "PortDevice.last", &Offsets::portLast }, { "UView.node", &Offsets::node }, { "UINode.children", &Offsets::children },
    { "UINode.owner", &Offsets::owner }, { "UINode.frame", &Offsets::frame },
};

template <size_t N> bool needFields(const FieldNeed (&needs)[N], std::string& why)
{
    for (const FieldNeed& n : needs) if (!requireOff(n.name, O.*n.to, why)) return false;
    return true;
}
template <class T> bool need(const char* name, T& to, std::string& why)
{
    to = sym::fn<T>(name);
    if (!to) why = std::string("missing symbol ") + name;
    return to != nullptr;
}

template <size_t N> bool needClasses(const char* const (&names)[N], void* (&vtables)[N], std::string& why)
{
    const std::vector<uintptr_t> found = hooks::vtablesOf(std::vector<std::string>(names, names + N));
    for (size_t i = 0; i < N; ++i) {
        if (!found[i]) { why = std::string("no vtable of ") + names[i]; return false; }
        vtables[i] = reinterpret_cast<void*>(found[i]);
    }
    return true;
}

void invalidate(void* view)
{
    const Box all = *F.getBounds(view);
    if (all.r > all.l && all.b > all.t) F.invalidRect(view, &all);
}

} // namespace

bool resolve(Kind kind, std::string& why)
{
    if (!needFields(kBoth, why) || !need("PortDevice::drawDevice", F.drawDevice, why) || !need("PortDevice::getScale", F.getScale, why)
        || !need("gPlainLineStyle", F.plain, why)
        || !need("UView::toWindow", F.toWindow, why) || !need("UView::getBounds", F.getBounds, why) || !need("UView::invalidRect", F.invalidRect, why)
        || !view::resolveShow(why) || !view::resolvePointing(why)) return false;      // the event displays of the Project window
    if (kind == Kind::Event) {
        if (!sym::get("MEventViewer::drawEvent")) { why = "missing symbol MEventViewer::drawEvent"; return false; }
        return needClasses(kTrackViews, g_trackViews, why);
    }
    return needClasses(kRowPieces, g_rowPieces, why) && resolveSlots(O, kRowSlots, why) && needFields(kRow, why) && need("PortDevice::ctor", F.makePort, why)
        && need("PortDevice::dtor", F.endPort, why) && need("PTrackListEntry::controls", F.controlsOf, why);
}

bool install(Kind kind, ColorOf colorOf)
{
    auto& k = g_kinds[(int)kind];
    k.colorOf = colorOf;
    const hooks::HookSpec spec = kind == Kind::Event
        ? hooks::HookSpec{ sym::get("MEventViewer::drawEvent"), reinterpret_cast<void*>(&hkDrawEvent), reinterpret_cast<void**>(&g_drawEvent), "MEventViewer::drawEvent" }
        : hooks::HookSpec{ sym::get("PTrackControls::draw"), reinterpret_cast<void*>(&hkDrawRow), reinterpret_cast<void**>(&g_drawRow), "PTrackControls::draw" };
    if (hooks::installCoreBatch(&spec, 1, CU_SVC_MARKS_NAME, /*keepOnExit=*/false)) return true;
    k.broken = true;
    CU_LOGE("cubays.exp.marks: the hook could not be installed; no frames around %s in this session", k.name);
    return false;
}

bool broken(Kind kind) { return g_kinds[(int)kind].broken; }

void repaintEvents()
{
    guarded(Kind::Event, [] { for (void* list : view::trackLists()) invalidate(list); });
}

void repaintRows(const std::vector<const void*>& events)
{
    guarded(Kind::Track, [&events] {
        const std::unordered_set<const void*> wanted(events.begin(), events.end());
        for (void* list : view::trackLists())
            for (void* entry : view::listRows(list))
                if (entry && wanted.contains(cb::at(entry, O.event)))
                    if (void* row = F.controlsOf(entry)) invalidate(row);
    });
}

void repaintAll(Kind kind)
{
    if (kind == Kind::Event) return repaintEvents();
    guarded(Kind::Track, [] {
        for (void* list : view::trackLists())
            for (void* entry : view::listRows(list))
                if (void* row = entry ? F.controlsOf(entry) : nullptr) invalidate(row);
    });
}

} // namespace cucu::service::marks
