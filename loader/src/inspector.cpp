#include <windows.h>
#include <algorithm>
#include <cwctype>
#include <map>
#include <memory>
#include <set>
#include <vector>
#include "canvas.h"
#include "cubase.h"
#include "inspector.h"
#include "inspector_logic.h"
#include "log.h"
#include "model.h"
#include "product.h"
#include "runtime.h"
#include "symbols.h"
#include "zonecheck.h"
#include "zoneregistry.h"
#include "zonetab.h"

using namespace Steinberg;

namespace cucu::inspector {

namespace {

constexpr const char* kSectionPrefix = "project:leftzone:inspectoraudio:";   // the item: header, Set up Sections
constexpr const char* kViewPrefix = "project:leftzone:";                     // flags 1: only for the body lookup
constexpr const char* kSectionNode = "project:leftzone:inspectoraudio";       // bare registry node above the items
constexpr const char* kSectionNodeId = "inspectoraudio";                      // its last segment: no section / tab id
constexpr int kMaxFitTicks = 150;                                            // ~5 s of canvas timer ticks
constexpr uint32_t kTrackStructV1 = 280;                                     // 0.6.0's CuInspectorTrack (the first)
static_assert(offsetof(CuInspectorTrack, name) + sizeof(CuInspectorTrack::name) <= kTrackStructV1 &&
              sizeof(CuInspectorTrack) >= kTrackStructV1, "CuInspectorTrack: 0.6.0's fields moved");
constexpr ULONGLONG kHeightQuietMs = 250;                                    // applyHeights: quiet time before a rebuild
constexpr int kChainHops = 10;                                               // diagnostics: views logged above a body

// CuTrackType bits in Cubase's trackType: order (inspector_logic.cpp), for the track a canvas shows.
constexpr uint32_t kTypeBits[] = { CU_TRACK_AUDIO, CU_TRACK_INSTRUMENT, CU_TRACK_MIDI, CU_TRACK_SAMPLER, CU_TRACK_DRUM,
                                   CU_TRACK_GROUP, CU_TRACK_FX, CU_TRACK_VCA, CU_TRACK_FOLDER };
// Track types with a mixer channel: the model's activeTrack() can be the track an Inspector section shows.
constexpr uint32_t kChannelTypes = CU_TRACK_AUDIO | CU_TRACK_INSTRUMENT | CU_TRACK_SAMPLER | CU_TRACK_DRUM |
                                   CU_TRACK_GROUP | CU_TRACK_FX;

class Provider;

struct Section {
    std::string id, owner, condition;
    std::u16string title;
    int height = kDefaultHeight;
    uint32_t types = 0;
    std::shared_ptr<CanvasBinding> binding = std::make_shared<CanvasBinding>();
    Provider* provider = nullptr;          // registered in Cubase right now (our reference)
    bool bound = false;                    // binding runs the mod's class
    bool detachedSinceLoad = false;        // the mod unloaded; dropped at endOwnerLoad unless registered again
    bool conditionSet = false;             // the item carries `condition`
    int conditionMisses = 0;
    bool heightPending = false;            // a new height waits for the ticker (applyHeights)
    ULONGLONG heightAt = 0;                // when it was asked for
};

std::map<std::string, std::shared_ptr<Section>> g_sections;
std::set<std::string> g_loadingOwners;

// The canvases Cubase shows (views are not reported back for native bodies, so entries go when the canvas dies).
struct ViewEntry {
    std::string section;
    void* controller = nullptr;            // the Inspector, add-ref'd; the track the canvas shows is read through it.
                                           // Only while the canvas is in the view tree: dropped when it is taken out
    bool held = false;                     // controller is set and referenced
};
std::map<Canvas*, ViewEntry> g_views;

// Bodies handed to Cubase whose canvas goes in once the section list has attached them (the zone tabs' wrapper does
// the same in its attached(): a UPlugView added to an attached parent at the canvas's own size asks for that size,
// so nothing reaches the main window; sized before attach, the difference did and un-maximised it).
struct PendingBody {
    void* view = nullptr;                  // our reference
    std::weak_ptr<Section> section;
    void* controller = nullptr;            // NOT add-ref'd: the Inspector the body was built for; add-ref'd only when its
                                           // canvas is in (hostIn), so a body that never shows holds nothing
    int ticks = 0;
};
std::vector<PendingBody> g_pending;
bool g_pendingPosted = false;

std::set<int> g_templates;                 // body heights whose template is in the skin
int g_ticker = 0;
int g_tick = 0;

zone::IZoneComponentsProviderRegistry* registry()
{
    return static_cast<zone::IZoneComponentsProviderRegistry*>(cb::zoneRegistry());
}

std::string templateName(int h) { return std::string(product::kId) + ".InspectorSection." + std::to_string(h); }

std::string utf8(const std::u16string& s) { return narrow(std::wstring(s.begin(), s.end())); }

// The body, as Cubase's own section bodies (InspectorSectionNotepad): a container with a vertical flow layout (the
// section list takes a body's height from its layout) around a view of the section's height that follows the
// width; the canvas goes into that view once it is attached (PendingBody). No view-style="allowStripping".
bool ensureTemplate(int h)
{
    if (g_templates.count(h) && cb::skinHasTemplate(templateName(h).c_str())) return true;
    std::string xml = "<skin>\n<template name=\"" + templateName(h) + "\">\n<container attach=\"all\">\n"
                      "<flow-layout dir=\"vertical\"/>\n<view size=\"0,0," + std::to_string(kAttachWidth) + "," +
                      std::to_string(h) + "\" resizable=\"horizontal\"/>\n</container>\n</template>\n</skin>\n";
    if (!cb::skinAddXml(xml.c_str())) { CU_LOGE("inspector sections: body template for height %d did not merge", h); return false; }
    g_templates.insert(h);
    return true;
}

// A canvas's Inspector controller is referenced only while the canvas is in Cubase's view tree: released the moment
// Cubase takes the canvas out (canvasRemoved, inside Cubase's own teardown, before a closing project goes), never
// later on a tick (the controller's destructor reads the project's track and preferences), and the pointer is
// dropped with it: nothing is kept that could outlive the controller. A canvas Cubase attaches again (a DPI change)
// has no controller then; trackOf answers from the selected track for it (type unknown) until the Inspector is
// built again (track selection). The entry goes with the canvas. applyHeights holds its own reference across a rebuild, so a canvas the rebuild
// takes out never drops the last one of the controller being rebuilt. The count release returns is logged: 0 would
// mean the destructor ran inside our release.
void releaseView(Canvas* c, bool dying)
{
    auto it = g_views.find(c);
    if (it == g_views.end()) return;
    ViewEntry& v = it->second;
    bool held = v.held;
    void* ctrl = v.controller;
    std::string section = v.section;
    v.held = false;
    v.controller = nullptr;
    if (dying) g_views.erase(it);
    if (!held || !ctrl) return;
    uint32_t left = 0;
    callCore("inspector section controller", [&] { left = cb::releaseUnknown(ctrl); });
    if (left == 0) CU_LOGW("inspector section %s: our release of its Inspector controller was the last", section.c_str());
    else CU_LOGI("inspector section %s: Inspector controller released (%u references left)", section.c_str(), left);
}

Canvas* g_hosting = nullptr;               // hostIn: the canvas going in right now
bool g_hostingRemoved = false;             // ... and Cubase took it out again during the insert

void canvasRemoved(Canvas* c, bool dying)
{
    if (c == g_hosting) g_hostingRemoved = true;
    releaseView(c, dying);
}


void pruneViews()
{
    std::vector<Canvas*> dead;
    for (auto& [c, v] : g_views) if (!Canvas::isAlive(c)) dead.push_back(c);
    for (auto* c : dead) releaseView(c, true);
}

// Canvas timer (Canvas::setHostedViewHook, per binding): keeps the canvas at its body's size (it follows the body by
// its size flags; this catches a body resized before they were set).
void hostedCheck(Canvas* c, bool afterAttach)
{
    cb::ZoneViewFit f;
    cb::ZoneFit r = cb::ZoneFit::NotZone;
    if (!callCore("inspector section fit", [&] { r = cb::fitSectionView(static_cast<IPlugView*>(c), c->frame(), &f); })) {
        c->stopHostedChecks();
        return;
    }
    CanvasBinding* b = c->binding();
    int ticks = c->ticksSinceAttach();
    switch (r) {
    case cb::ZoneFit::Fitted: {
        bool capped = ++c->zoneCheck().fits >= zone::kMaxZoneFits;   // as zone tabs: a size Cubase keeps setting is not fought
        CU_LOGI("[%s] section %s: canvas fitted (%s, %d ticks after attach): %dx%d -> body %dx%d%s", b->owner.c_str(),
                b->section.c_str(), afterAttach ? "posted" : "timer", ticks, f.uplug[2] - f.uplug[0],
                f.uplug[3] - f.uplug[1], f.wrapper[2] - f.wrapper[0], f.wrapper[3] - f.wrapper[1],
                capped ? "; no more fits until it is attached again" : "");
        if (capped) c->stopHostedChecks();
        return;
    }
    case cb::ZoneFit::Settled:
        if (afterAttach) {
            std::string chain;
            callCore("inspector section chain", [&] { chain = cb::viewChain(cb::sectionBody(static_cast<IPlugView*>(c), c->frame()), kChainHops); });
            CU_LOGI("[%s] section %s: body %s", b->owner.c_str(), b->section.c_str(), chain.c_str());
        }
        if (ticks >= zone::kSettleTicks) c->stopHostedChecks();
        return;
    case cb::ZoneFit::Pending:
        if (ticks >= kMaxFitTicks) {
            CU_LOGW("[%s] section %s: body not laid out %d ticks after attach", b->owner.c_str(), b->section.c_str(), ticks);
            c->stopHostedChecks();
        }
        return;
    case cb::ZoneFit::Faulted:                              // not returned for sections (a fault leaves through callCore)
    case cb::ZoneFit::NotZone:
        c->stopHostedChecks();
        return;
    }
}

// The canvas into an attached body.
void hostIn(PendingBody& p, Section& s)
{
    auto* c = new Canvas(s.binding);
    c->setInitialSize(kAttachWidth, attachHeight(s.height));
    bool adopted = false;
    void* upv = nullptr;
    g_hosting = c;
    g_hostingRemoved = false;
    callCore("inspector section canvas", [&] { upv = cb::hostCanvas(p.view, static_cast<IPlugView*>(c), &adopted); });
    g_hosting = nullptr;
    if (!adopted) c->release();
    if (!upv) {
        CU_LOGE("[%s] section %s: canvas could not be hosted in its body", s.owner.c_str(), s.id.c_str());
        return;
    }
    // Only a canvas still in the tree gets an entry (one taken out during the insert would keep it for good).
    if (adopted && Canvas::isAlive(c) && !g_hostingRemoved && p.controller) {
        cb::addRefUnknown(p.controller);
        g_views[c] = { s.id, p.controller, true };
    }
}

void processPending()
{
    g_pendingPosted = false;
    for (size_t i = 0; i < g_pending.size();) {
        PendingBody& q = g_pending[i];
        auto sp = q.section.lock();
        bool attached = false;
        int refs = cb::viewState(q.view, &attached);
        if (sp && sp->provider && refs > 1 && !attached && ++q.ticks < kMaxFitTicks) { ++i; continue; }
        // Out of the list before anything that calls Cubase: a fault in hostIn must not have it retried every tick.
        PendingBody p = q;
        g_pending.erase(g_pending.begin() + i);
        if (!sp || !sp->provider || refs <= 1) {
            // section gone, or Cubase let the body go before showing it
            CU_LOGI("inspector sections: a body was let go before it was shown (refs %d, %s)", refs,
                    sp && sp->provider ? "section live" : "section gone");
        } else if (attached) {
            hostIn(p, *sp);
        } else {
            CU_LOGW("[%s] section %s: body not attached %d ticks after it was built", sp->owner.c_str(), sp->id.c_str(), p.ticks);
        }
        cb::viewRef(p.view, false);
    }
}

class Provider final : public zone::IZoneComponentProvider, public RefCounted {
public:
    explicit Provider(std::shared_ptr<Section> s) : s_(std::move(s)) {}

    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override
    {
        if (iidEq(iid, FUnknown_iid) || iidEq(iid, zone::kIZoneComponentProvider.t)) {
            addRef(); *obj = static_cast<zone::IZoneComponentProvider*>(this); return kResultOk;
        }
        *obj = nullptr; return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return addRefImpl(); }
    uint32 PLUGIN_API release() override { return releaseImpl(); }

    tresult PLUGIN_API createView(const char* path, FUnknown* context, FUnknown** out) override
    {
        *out = nullptr;
        tresult r = kResultFalse;
        callCore("inspector section body", [&] { r = build(path, context, out); });
        return r;
    }

    tresult PLUGIN_API viewRemoved(const char*, FUnknown*, FUnknown*) override { return kResultOk; }

private:
    tresult build(const char* path, FUnknown* context, FUnknown** out)
    {
        Section& s = *s_;
        if (s.provider != this) return kResultFalse;      // unregistered meanwhile
        pruneViews();
        if (!ensureTemplate(s.height)) return kResultFalse;
        void* view = cb::skinCreateView(templateName(s.height).c_str(), nullptr);
        if (!view) {
            CU_LOGE("[%s] section %s: body did not build (%s)", s.owner.c_str(), s.id.c_str(), path ? path : "-");
            return kResultFalse;
        }
        // The canvas goes into the template's innermost view (the section list strips a template root that only
        // wraps one child, 0x358CA00, so only that view is sure to stay).
        void* body = view;
        for (int i = 0; i < 4; ++i) { void* c = cb::onlyChildView(body); if (!c) break; body = c; }
        cb::viewRef(body, true);                             // ours until the canvas is in (Cubase adopts the first)
        void* ctrl = cb::contextController(context);
        cb::releaseUnknown(ctrl);                            // kept unreferenced until hostIn (PendingBody)
        g_pending.push_back({ body, s_, ctrl, 0 });
        if (!g_pendingPosted) { g_pendingPosted = true; postToUi([] { processPending(); }); }
        CU_LOGI("[%s] section %s: body created (%s, height %d)", s.owner.c_str(), s.id.c_str(), path ? path : "-", s.height);
        *out = (FUnknown*)view;                              // native UView, used as-is by Cubase
        return kResultOk;
    }

    std::shared_ptr<Section> s_;
};

std::string sectionPath(const Section& s) { return kSectionPrefix + s.id; }
std::string viewPath(const Section& s) { return kViewPrefix + s.id; }

zone::ZoneComponentDesc itemDesc(const Section& s)
{
    zone::ZoneComponentDesc d{};
    d.id = s.id.c_str();
    d.title = s.title.c_str();
    d.shortTitle = s.title.c_str();
    d.priority = 1200;
    return d;
}

// Both registry entries. -3 no registry, -4 refused.
int goLive(const std::shared_ptr<Section>& sp)
{
    Section& s = *sp;
    if (s.provider) return 0;
    auto* reg = registry();
    if (!reg) return -3;
    auto* p = new Provider(sp);
    zone::ZoneComponentDesc d = itemDesc(s);
    s.provider = p;                                       // createView may run inside registerProvider
    std::string sp1 = sectionPath(s), sp2 = viewPath(s);
    if (reg->registerProvider(sp1.c_str(), &d, p) != kResultOk) {
        CU_LOGE("[%s] registerProvider(%s) failed", s.owner.c_str(), sp1.c_str());
        s.provider = nullptr;
        p->release();
        return -4;
    }
    // Registering sp2 live syncs every child of project:leftzone into the Left Zone tab model, the bare
    // "inspectoraudio" node sp1 created too: without flags 1 on it the tab bar shows an "error: zone-tab..." tab.
    static bool nodeWarned = false;
    int marked = -1;
    callCore("inspector section node", [&] { marked = cb::zoneNodeNoTab(kSectionNode); });
    if (marked < 0 && !nodeWarned) {
        nodeWarned = true;
        CU_LOGW("inspector sections: could not mark %s tab-less; a live register may add a stray Left Zone tab",
                kSectionNode);
    }
    d.flags = 1;                                            // no Left Zone tab
    if (reg->registerProvider(sp2.c_str(), &d, p) != kResultOk) {
        CU_LOGE("[%s] registerProvider(%s) failed", s.owner.c_str(), sp2.c_str());
        reg->unregisterProvider(sp1.c_str());
        s.provider = nullptr;
        p->release();
        return -4;
    }
    CU_LOGI("[%s] section %s registered in the track Inspector", s.owner.c_str(), s.id.c_str());
    return 0;
}

// The creators Cubase made for the two paths put a view listener on every body root they were given, and
// unregisterProvider frees a creator without taking it off (zonetab.cpp detachCreator): off the roots we can vouch for. A
// root sits above an attached canvas of the section, or nothing proves it alive: the section list may strip a root and let
// it go, and its creator entry outlives it (no viewRemoved for native bodies).
void detachCreators(Section& s)
{
    auto alive = [&s](void* view, void*) {
        for (auto& [c, v] : g_views)
            if (v.section == s.id && Canvas::isAlive(c) && !c->isDying() &&
                cb::viewAboveCanvas(view, static_cast<IPlugView*>(c), c->frame(), kChainHops))
                return true;
        return false;
    };
    for (const std::string& path : { sectionPath(s), viewPath(s) }) {
        cb::ZoneDetach d = cb::zoneDetachCreator(path.c_str(), alive);
        if (!d.layout)
            CU_LOGW("[%s] section %s: the creator's view listener at %s was not found: nothing detached", s.owner.c_str(),
                    s.id.c_str(), path.c_str());
        else if (d.skipped || d.failed)
            CU_LOGW("[%s] section %s: creator view listener at %s detached from %d of %d view(s): %d not proven alive (left alone), "
                    "%d failed", s.owner.c_str(), s.id.c_str(), path.c_str(), d.detached, d.observed, d.skipped, d.failed);
        else if (d.observed)
            CU_LOGI("[%s] section %s: creator view listener at %s detached from %d view(s)", s.owner.c_str(), s.id.c_str(),
                    path.c_str(), d.detached);
    }
}

// ProviderRegistry::remove deletes the entries synchronously (zonetab.cpp Provider::retire): nothing calls the provider
// after unregisterProvider returns. The section list drops the item and its body views with it. The item first: when
// it was the last one its bare node goes with it, and the Left Zone item a sync made for that node has to be out
// before the view entry's unregister rebuilds the Left Zone tab bar (else an "error: zone-tab..." tab).
void leaveLive(Section& s, bool releaseProvider = true)
{
    if (!s.provider) return;
    Provider* p = s.provider;
    s.provider = nullptr;
    if (auto* reg = registry()) {
        detachCreators(s);                      // both before either unregister: the first rebuilds the zone and drops bodies
        reg->unregisterProvider(sectionPath(s).c_str());
        callCore("inspector section node", [] {
            if (cb::zoneNodeNoTab(kSectionNode) == 0) cb::dropLeftZoneItem("inspectoraudio");   // the node is gone
        });
        reg->unregisterProvider(viewPath(s).c_str());
    }
    if (releaseProvider) p->release();
    CU_LOGI("[%s] section %s unregistered", s.owner.c_str(), s.id.c_str());
}

void unbind(Section& s)
{
    if (!s.bound) return;
    s.bound = false;
    CuCanvasClass old = s.binding->cls;                     // placeholder first (zonetab.cpp Tab::unbind)
    s.binding->cls = zone::placeholderClass(s.binding.get());
    s.binding->placeholder = true;
    std::vector<Canvas*> live;
    for (auto* c : s.binding->live) if (c && !c->isDying()) { c->addRef(); live.push_back(c); }
    for (auto* c : live) {
        if (s.binding->live.count(c)) c->unbind(old);
        c->release();
    }
}

void bind(Section& s, const CuCanvasClass& cls, bool rebindLive)
{
    if (s.bound) unbind(s);
    s.binding->cls = cls;
    s.binding->placeholder = false;
    s.binding->title = utf8(s.title);
    s.bound = true;
    if (!rebindLive) return;
    std::vector<Canvas*> live;
    for (auto* c : s.binding->live) if (c && !c->isDying()) { c->addRef(); live.push_back(c); }
    for (auto* c : live) {
        if (s.binding->live.count(c)) c->rebind();
        c->release();
    }
}

// The track-type filter on Cubase's item. The item may come a little after registerProvider, and Cubase may build
// it again (Set up Sections "Reset all"): the ticker keeps it there.
void applyCondition(Section& s, bool fromTicker)
{
    if (!s.provider) return;
    int r = -1;
    callCore("inspector section condition", [&] { r = cb::inspectorItemCondition(s.id.c_str(), s.condition, true); });
    if (r == 1) {
        if (!s.conditionSet)
            CU_LOGI("[%s] section %s: track types %s", s.owner.c_str(), s.id.c_str(),
                    s.condition.empty() ? "all" : s.condition.c_str());
        s.conditionSet = true;
        s.conditionMisses = 0;
        return;
    }
    if (s.conditionSet && fromTicker) CU_LOGW("[%s] section %s: item not found", s.owner.c_str(), s.id.c_str());
    s.conditionSet = false;
    if (++s.conditionMisses == 30)
        CU_LOGW("[%s] section %s: the Inspector's item is not there (%d) - shown for every track type", s.owner.c_str(),
                s.id.c_str(), r);
}

void applyHeights();

void tick()
{
    if (!g_pending.empty()) processPending();
    applyHeights();
    if (++g_tick % 30) return;                              // ~1 s
    pruneViews();
    for (auto& [id, s] : g_sections) {
        if (s->provider) applyCondition(*s, true);
    }
}

void ensureTicker()
{
    if (!g_ticker) g_ticker = addTicker(&tick, "inspector sections");
}

// The section list sizes a body once, when it builds the item: Section@CustomSettings keeps that height whatever the
// views below or above do, and taking the item out and back in re-attaches the old body (a re-attached canvas's
// rounded size request reached the main window). A new height is the Inspector built again, as a track switch does:
// the new body comes from the new height's template, and every other section's body (Cubase's and other mods') is
// made anew too. So the ticker applies new heights together, once kHeightQuietMs passed since the last change and
// only while the user is not in the middle of something there (userBusy: an edit or a drag elsewhere in the Inspector
// would be thrown away, a menu or dialog would lose the views it was opened on): one rebuild per Inspector for all
// pending sections. Only Inspectors that show a pending section now; the others build it at that height when they do.
// Not while mod code is on the stack (a ticker runs inside a mod's modal loop too: its canvas would be detached
// inside its own callback), nor in a menu / move-size loop, with the mouse captured, or while a window the section
// is in is disabled (a modal dialog, Cubase's Set up Sections too). A native edit control with the keyboard focus
// counts (Cubase's Notepad, inline edits); a mod's own text editing in a canvas does not.
bool userBusy(const std::vector<HWND>& roots)
{
    if (inModCall()) return true;
    if ((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON) | GetAsyncKeyState(VK_MBUTTON)) & 0x8000) return true;
    GUITHREADINFO gi{ sizeof gi };
    if (GetGUIThreadInfo(GetCurrentThreadId(), &gi)) {
        if (gi.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE | GUI_INMOVESIZE)) return true;
        if (gi.hwndCapture) return true;
    }
    for (HWND r : roots) if (r && IsWindow(r) && !IsWindowEnabled(r)) return true;
    HWND f = GetFocus();
    wchar_t cls[64]{};
    if (f && GetClassNameW(f, cls, 64)) {
        std::wstring c(cls);
        for (auto& ch : c) ch = (wchar_t)towlower(ch);
        if (c.find(L"edit") != std::wstring::npos) return true;   // a native edit control (Cubase's inline edits too)
    }
    return false;
}

void applyHeights()
{
    ULONGLONG now = GetTickCount64(), last = 0;
    std::vector<std::shared_ptr<Section>> due;
    for (auto& [id, s] : g_sections) {
        if (!s->heightPending) continue;
        if (!s->provider) { s->heightPending = false; continue; }
        due.push_back(s);
        last = std::max(last, s->heightAt);
    }
    if (due.empty() || now - last < kHeightQuietMs) return;
    std::vector<void*> ctrls;
    std::vector<HWND> roots;
    for (auto& s : due) {
        for (auto& [c, v] : g_views) {
            if (v.section != s->id || !v.held || !Canvas::isAlive(c)) continue;
            if (std::find(ctrls.begin(), ctrls.end(), v.controller) == ctrls.end()) ctrls.push_back(v.controller);
            if (HWND h = c->hwnd()) roots.push_back(GetAncestor(h, GA_ROOT));
        }
    }
    if (userBusy(roots)) return;
    for (auto& s : due) s->heightPending = false;
    // A rebuild takes our canvases out (canvasRemoved releases their references at once): our own reference keeps the
    // controller being rebuilt alive until it is done. A fault in a rebuild leaves through the ticker's guard and
    // leaks these references (never a late release).
    for (void* ctrl : ctrls) cb::addRefUnknown(ctrl);
    int built = 0;
    for (void* ctrl : ctrls) if (cb::rebuildInspector(ctrl)) ++built;
    for (void* ctrl : ctrls)
        if (cb::releaseUnknown(ctrl) == 0) CU_LOGW("inspector sections: an Inspector controller went with our release after its rebuild");
    for (auto& s : due) {
        if (built < (int)ctrls.size())
            CU_LOGW("[%s] section %s: height %d - %d of %zu Inspectors not built again", s->owner.c_str(), s->id.c_str(),
                    s->height, (int)ctrls.size() - built, ctrls.size());
        else CU_LOGI("[%s] section %s: height %d (%d Inspectors built again, %zu sections)", s->owner.c_str(),
                     s->id.c_str(), s->height, built, due.size());
    }
}

void setLiveHeight(const std::shared_ptr<Section>& sp)
{
    if (!sp->provider) return;
    sp->heightPending = true;
    sp->heightAt = GetTickCount64();
    ensureTicker();
}

void drop(const std::shared_ptr<Section>& s)
{
    g_sections.erase(s->id);
    unbind(*s);
    leaveLive(*s);
}

} // namespace

bool available()
{
    static int ok = -1;
    if (ok < 0) {
        ok = cb::inspectorAvailable() && cb::zoneRegistry() ? 1 : 0;
        if (!ok) CU_LOGW("inspector sections: unavailable on this Cubase build");
    }
    return ok == 1;
}

bool sectionIdTaken(const std::string& id) { return id == kSectionNodeId || g_sections.count(id) > 0; }

int registerSection(const CuInspectorSectionDesc& d, const std::string& owner)
{
    if (d.structSize && d.structSize < offsetof(CuInspectorSectionDesc, trackTypes) + sizeof(d.trackTypes)) return -1;
    if (!validId(d.id) || !d.canvas || !d.title || std::string(d.id) == kSectionNodeId) return -1;
    if (!available()) return -3;
    std::u16string title(reinterpret_cast<const char16_t*>(d.title));
    int height = bodyHeight(d.height);
    uint32_t types = d.trackTypes & kAllTrackTypes;
    auto it = g_sections.find(d.id);
    if (it != g_sections.end()) {
        auto sp = it->second;
        Section& s = *sp;
        if (s.owner != owner) {
            CU_LOGE("[%s] section id '%s' already registered by %s", owner.c_str(), d.id, s.owner.c_str());
            return -2;
        }
        s.detachedSinceLoad = false;
        bool titleChanged = s.title != title;
        s.title = title;
        bind(s, *d.canvas, true);
        if (titleChanged && s.provider) {
            if (auto* reg = registry()) {
                zone::ZoneComponentDesc zd = itemDesc(s);
                reg->setDescription(sectionPath(s).c_str(), &zd);
                zd.flags = 1;
                reg->setDescription(viewPath(s).c_str(), &zd);
            }
        }
        if (types != s.types) { s.types = types; s.condition = trackTypeCondition(types); applyCondition(s, false); }
        if (height != s.height) { s.height = height; ensureTemplate(height); setLiveHeight(sp); }
        if (!s.provider) {
            if (int rc = goLive(sp); rc != 0) { drop(sp); return rc; }
            applyCondition(s, false);
        }
        CU_LOGI("[%s] section %s re-bound", owner.c_str(), s.id.c_str());
        return 0;
    }
    if (zone::tabIdTaken(d.id)) {                 // same project:leftzone:<id> as a Left Zone tab would use
        CU_LOGE("[%s] section id '%s' is a zone tab's id", owner.c_str(), d.id);
        return -5;
    }
    auto sp = std::make_shared<Section>();
    Section& s = *sp;
    s.id = d.id;
    s.owner = owner;
    s.title = title;
    s.height = height;
    s.types = types;
    s.condition = trackTypeCondition(types);
    s.binding->owner = owner;
    s.binding->section = s.id;
    s.binding->hostedCheck = &hostedCheck;
    s.binding->removed = &canvasRemoved;
    bind(s, *d.canvas, false);
    g_sections[s.id] = sp;
    ensureTemplate(height);
    if (int rc = goLive(sp); rc != 0) { g_sections.erase(s.id); return rc; }
    applyCondition(s, false);
    ensureTicker();
    return 0;
}

void unregisterSection(const std::string& id, const std::string& owner)
{
    auto it = g_sections.find(id);
    if (it == g_sections.end() || it->second->owner != owner) return;
    drop(it->second);
}

int setHeight(const std::string& id, float height, const std::string& owner)
{
    auto it = g_sections.find(id);
    if (it == g_sections.end() || it->second->owner != owner) return -1;
    Section& s = *it->second;
    int h = bodyHeight(height);
    if (h == s.height) return 0;
    s.height = h;
    ensureTemplate(h);
    setLiveHeight(it->second);
    return 0;
}

int trackOf(CuCanvas cc, CuInspectorTrack* out)
{
    if (!cc || !out) return -1;
    // 0.6.0's struct is the smallest accepted; a mod built against a later, bigger one gets the fields known here.
    uint32_t size = out->structSize ? out->structSize : (uint32_t)sizeof(CuInspectorTrack);
    if (size < kTrackStructV1) return -1;
    auto* c = reinterpret_cast<Canvas*>(cc);
    auto it = g_views.find(c);
    if (it == g_views.end() || !Canvas::isAlive(c)) return -1;
    if (!it->second.held) {
        // Attached again without a controller (see releaseView): the selected track, which the Inspector shows.
        if (!c->hwnd()) return -1;
        CuTrack a = model::activeTrack();
        char buf[256]{};
        if (!a || model::trackName(a, buf, sizeof buf) < 0) return -1;
        CuInspectorTrack t{};
        t.structSize = out->structSize;
        t.track = a;
        strncpy_s(t.name, buf, _TRUNCATE);
        memcpy(out, &t, std::min<size_t>(size, sizeof t));
        return 0;
    }
    static const char* names[std::size(kTypeBits)];
    static const bool init = [] { for (size_t i = 0; i < std::size(kTypeBits); ++i) names[i] = trackTypeName(kTypeBits[i]); return true; }();
    (void)init;
    int idx = -1;
    std::string name;
    bool ok = false;
    callCore("inspector section track", [&] { ok = cb::inspectorTrack(it->second.controller, names, std::size(names), &idx, &name); });
    if (!ok) return -1;
    CuInspectorTrack t{};
    t.structSize = out->structSize;
    t.type = idx >= 0 ? kTypeBits[idx] : CU_TRACK_OTHER;
    strncpy_s(t.name, name.c_str(), _TRUNCATE);
    if (t.type & kChannelTypes) {
        CuTrack a = model::activeTrack();
        char buf[256]{};
        if (a && model::trackName(a, buf, sizeof buf) >= 0 && name == buf) t.track = a;
    }
    memcpy(out, &t, std::min<size_t>(size, sizeof t));
    return 0;
}

void detachOwner(const std::string& owner)
{
    for (auto& [id, s] : g_sections) {
        if (s->owner != owner) continue;
        s->detachedSinceLoad = true;
        unbind(*s);
    }
}

void removeOwner(const std::string& owner)
{
    std::vector<std::shared_ptr<Section>> owned;
    for (auto& [id, s] : g_sections) if (s->owner == owner) owned.push_back(s);
    for (auto& s : owned) { CU_LOGI("[%s] section %s removed", owner.c_str(), s->id.c_str()); drop(s); }
}

void beginOwnerLoad(const std::string& owner)
{
    if (!owner.empty()) g_loadingOwners.insert(owner);
}

void endOwnerLoad(const std::string& owner, bool succeeded)
{
    g_loadingOwners.erase(owner);
    if (!succeeded) return;                                 // its sections keep the placeholder, as zone tabs do
    std::vector<std::shared_ptr<Section>> dropped;
    for (auto& [id, s] : g_sections) if (s->owner == owner && s->detachedSinceLoad) dropped.push_back(s);
    for (auto& s : dropped) { CU_LOGI("[%s] section %s dropped after reload", owner.c_str(), s->id.c_str()); drop(s); }
}

void unregisterAll()
{
    // Process shutdown: unbind every section canvas while mods are still alive, then remove from the registry;
    // providers and the Inspector's controllers are deliberately leaked (views may still be released after terminate()).
    std::vector<std::shared_ptr<Section>> all;
    all.reserve(g_sections.size());
    for (auto& [id, s] : g_sections) all.push_back(s);
    for (auto& s : all) {
        unbind(*s);
        leaveLive(*s, false);
    }
    g_sections.clear();
    g_views.clear();
    g_pending.clear();
    if (g_ticker) { removeTicker(g_ticker); g_ticker = 0; }
}

} // namespace cucu::inspector
