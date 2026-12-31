#include <windows.h>
#include <map>
#include <memory>
#include <set>
#include <vector>
#include "canvas.h"
#include "com.h"
#include "cubase.h"
#include "controller.h"
#include "hooks.h"
#include "i18n.h"
#include "inspector.h"
#include "log.h"
#include "mods.h"
#include "pagehost.h"
#include "modtext_logic.h"
#include "runtime.h"
#include "style.h"
#include "symbols.h"
#include "tabhost.h"
#include "zone_logic.h"
#include "zonecheck.h"
#include "zoneregistry.h"
#include "zonetab.h"

using namespace Steinberg;

namespace cucu::zone {

namespace {

PreferredZoneFn g_prefZoneFn = nullptr;
OwnerZonesChangedFn g_ownerZonesChangedFn = nullptr;

std::string zonePath(uint32_t z, const std::string& id)
{
    return pathPrefix(z) + id;
}

// ---- Channel column (project:leftzone2) ----------------------------------------------------------------------
// Cubase's public registerProvider checks a path with ProviderRegistry::validatePath (0x36F6900): segment 0
// project | mixer, segment 1 lowerzone | rightzone | leftzone | toolbar, nothing else. The core's hook takes
// project:leftzone2:<id> after Cubase's own check said no, only for ids the core registers there itself (g_ids,
// UI thread; registerProvider / setDescription / unregisterProvider all check the path): every other path keeps
// Cubase's answer. The validator splits the path into its segments vector before it checks them, so the vector the
// caller reads afterwards is complete. Without the symbol (another build) or the hook, CU_ZONE_CHANNEL is not
// available and registering only there fails (zoneTabRegisterIn -6).
namespace channel {

using ValidateFn = bool(__fastcall*)(const char* path, void* segs);
ValidateFn g_orig = nullptr;
bool g_ready = false;
std::set<std::string> g_ids;

// Cubase's std::vector<std::string> (begin, end, capacity; 0x20-byte strings), read as raw pointers.
size_t segCount(void* segs)
{
    uintptr_t be[2]{};
    if (!segs || !hooks::safeCopy(segs, be, sizeof be) || be[1] < be[0]) return 0;
    return (size_t)((be[1] - be[0]) / 0x20);
}

bool __fastcall hkValidate(const char* path, void* segs)
{
    bool ok = g_orig(path, segs);
    if (ok || !g_ready || !path || !onUiThread()) return ok;   // not ready: Cubase's answer only
    bool accept = false;
    callCore("channel column path check", [&] {
        std::string id;
        accept = channelPathId(path, id) && g_ids.count(id) > 0 && segCount(segs) == 3;
    });
    return accept;
}

} // namespace channel

uint32_t available()
{
    return CU_ZONE_LOWER | CU_ZONE_RIGHT | CU_ZONE_LEFT | (channel::g_ready ? CU_ZONE_CHANNEL : 0u);
}

// ---- placeholder shown while a tab's mod is unloaded / reloading -------------
void placeholderPaint(void* user, CuCanvas c)
{
    auto* b = static_cast<CanvasBinding*>(user);
    auto* k = reinterpret_cast<Canvas*>(c);
    CuRect r = k->bounds();
    const char* lang = i18n::uiLanguage();
    bool zh = lang && !strcmp(lang, "zh");
    const ModInfo* m = (b && !b->owner.empty()) ? findMod(b->owner) : nullptr;
    std::string displayName = m ? m->nameFor(lang) : (b && !b->owner.empty() ? b->owner : std::string("mod"));
    std::string err = m ? m->error : std::string();
    std::string msg = modtext::formatZonePlaceholder(displayName, err, zh);
    k->text({ 16, 0, r.w - 32, r.h }, msg.c_str(), CU_FONT_LABEL, style::color(CU_COL_TEXT_DIM), CU_ALIGN_CENTER);
}

CuCanvasClass placeholderFor(CanvasBinding* b)
{
    CuCanvasClass c{};
    c.user = b;
    c.paint = placeholderPaint;
    return c;
}

std::string utf8(const std::u16string& s)
{
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, (const wchar_t*)s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string o(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, (const wchar_t*)s.c_str(), (int)s.size(), o.data(), n, nullptr, nullptr);
    return o;
}

// Per-zone owned copy of a mod's CuZoneTabDesc.
struct ZoneDesc {
    std::u16string title;
    std::string icon;
    std::string tmpl;
    int32 priority = 1100;
    CuCanvasClass canvas{};
    CuControllerClass ctrl{};
    bool hasTitle = false;
    bool hasPriority = false;
    bool hasCanvas = false;
    bool hasCtrl = false;

    static ZoneDesc from(const CuZoneTabDesc& d)
    {
        ZoneDesc z;
        if (d.title) { z.title = std::u16string((const char16_t*)d.title); z.hasTitle = true; }
        if (d.icon) z.icon = d.icon;
        if (d.priority) { z.priority = d.priority; z.hasPriority = true; }
        if (d.templateName) z.tmpl = d.templateName;
        if (d.canvas) { z.canvas = *d.canvas; z.hasCanvas = true; }
        if (d.controller) { z.ctrl = *d.controller; z.hasCtrl = true; }
        return z;
    }
};

// One registered tab: its content (the mod's callbacks), wherever it is shown.
struct Tab {
    std::string id, owner, path, icon, tmpl;
    std::u16string title;
    int32 priority = 1100;
    uint32_t supportedZones = CU_ZONE_LOWER;
    uint32_t activeZone = CU_ZONE_LOWER;
    std::map<uint32_t, ZoneDesc> zoneDescs;
    std::shared_ptr<CanvasBinding> binding = std::make_shared<CanvasBinding>();
    CuControllerClass ctrl{};
    bool hasCanvas = false, hasCtrl = false, bound = false;
    int32_t light = 0;
    bool detachedSinceLoad = false;         // reset supportedZones on first register after unload
    bool pendingLoadReconcile = false;      // deferred until endOwnerLoad() finishes CubaysModMain
    bool pendingNewTab = false;             // newly created during beginOwnerLoad(), not yet published
    bool forceNative = false;               // the host tabs themselves, and factory tabs
    Factory factory;                        // builds the tab's native view (registerFactoryIn); null result: the canvas
    class Provider* native = nullptr;       // in Cubase's tab bar right now

    void applyDesc(const ZoneDesc& d, bool rebindLive)
    {
        if (bound) unbind();                // let the old class free its per-canvas data
        if (d.hasTitle) title = d.title;
        if (d.hasPriority) priority = d.priority;
        icon = d.icon;
        tmpl = d.tmpl;
        hasCtrl = d.hasCtrl;
        if (hasCtrl) ctrl = d.ctrl;
        hasCanvas = d.hasCanvas;
        binding->cls = hasCanvas ? d.canvas : placeholderFor(binding.get());
        binding->placeholder = !hasCanvas;
        binding->title = utf8(title);
        binding->zone = activeZone;
        bound = true;
        if (!rebindLive) return;
        std::vector<Canvas*> live;
        live.reserve(binding->live.size());
        for (auto* c : binding->live) {
            if (c && !c->isDying()) { c->addRef(); live.push_back(c); }
        }
        for (auto* c : live) {
            if (binding->live.count(c)) c->rebind();
            c->release();
        }
    }

    void unbind()
    {
        if (!bound) return;
        bound = false;
        light = 0;
        // Placeholder first, so anything the old class triggers (repaint, timers)
        // already lands on loader code; then let the old class clean up.
        CuCanvasClass old = binding->cls;
        binding->cls = placeholderFor(binding.get());
        binding->placeholder = true;
        std::vector<Canvas*> live;
        live.reserve(binding->live.size());
        for (auto* c : binding->live) {
            if (c && !c->isDying()) { c->addRef(); live.push_back(c); }
        }
        for (auto* c : live) {
            if (binding->live.count(c)) c->unbind(old);
            c->release();
        }
        hasCtrl = false;
    }

    // a template or factory tab cannot live in the strip (it is a native UView, not a canvas)
    bool embeddable() const { return !forceNative && tmpl.empty() && !factory; }
};

void setDescs(Tab& t, uint32_t zones, const ZoneDesc& zd)
{
    for (uint32_t z : kZoneOrder)
        if (zones & z) t.zoneDescs[z] = zd;
}

// Cubase's ZoneComponentDesc for a tab in its active zone.
ZoneComponentDesc componentDesc(const Tab& t)
{
    ZoneComponentDesc d{};
    d.id = t.id.c_str();
    d.title = t.title.c_str();
    if (t.activeZone == CU_ZONE_RIGHT) {
        // Right Zone tabs MUST carry a non-null skin icon (nullptr breaks the entire
        // Right Zone tab bar layout and blocks icon-only collapse at <= 320 DIP).
        static constexpr char16_t kShortCu[] = u"Cu";
        d.shortTitle = (t.id == "CubaysRightHostID") ? kShortCu : t.title.c_str();
        d.icon = t.icon.empty() ? "pluginIcon" : t.icon.c_str();
    } else {
        // Lower Zone, Left Zone and Channel column tabs carry no icon, like every built-in one (DrumTrack 0x1A4C6A0
        // passes NULL; the Left Zone strips have no icon mode): with an icon Cubase lays the tab out compact,
        // narrower than the rest. So every such tab gets the standard width.
        d.icon = nullptr;
    }
    d.priority = t.priority;
    return d;
}

// Keeps a zone tab's canvas at its zone's size (cb::fitZoneView). Cubase sizes the view absolutely only in the
// wrapper's attached() and afterwards passes on only the wrapper's size changes, so a stale size comes from around the
// attach: checked once right after attached() (posted), then on the timer, as a zone stretching the view sends no
// window message, until the check has settled (zonecheck.h nextCheck: the zone laid out and the view at its size, at
// least kSettleTicks after attach, or kUnchangedSettleTicks when no layout was seen since attach; a fit is checked
// again on the next tick) or the view is still not a zone view kSettleTicks after attach. Then the timer does no
// more walks until the view is attached again. A view still pending after kMaxPendingTicks is left alone; a setFrame
// fault is logged and stops the fits for this attach; at most kMaxZoneFits fits per attach, so a size Cubase keeps
// setting is never fought over.
void fitHostedView(Canvas* c, bool afterAttach)
{
    cb::ZoneViewFit f;
    cb::ZoneFit r = cb::ZoneFit::NotZone;
    if (!callCore("zone view fit", [&] { r = cb::fitZoneView(static_cast<IPlugView*>(c), c->frame(), &f); })) {
        c->stopHostedChecks();      // logged as a core fault: not walked again for this attach
        return;
    }
    CanvasBinding* b = c->binding();
    const char* zone = zoneLabel(b->zone ? b->zone : CU_ZONE_LOWER);
    const char* path = afterAttach ? "posted" : "timer";
    int ticks = c->ticksSinceAttach();
    CheckState& s = c->zoneCheck();
    CheckNext next = nextCheck(s, r, ticks, f.wrapper[2] - f.wrapper[0], f.wrapper[3] - f.wrapper[1]);
    switch (next) {
    case CheckNext::Again:
        return;
    case CheckNext::Fitted:
    case CheckNext::Capped:
        CU_LOGI("[%s] zone view fitted (%s, %s, %d ticks after attach, fit %d): %dx%d -> %dx%d, container %dx%d%s",
                b->owner.c_str(), zone, path, ticks, s.fits, f.uplug[2] - f.uplug[0], f.uplug[3] - f.uplug[1],
                f.wrapper[2] - f.wrapper[0], f.wrapper[3] - f.wrapper[1], f.container[2] - f.container[0],
                f.container[3] - f.container[1], next == CheckNext::Capped ? "; no more fits until it is attached again" : "");
        if (next == CheckNext::Capped) c->stopHostedChecks();
        return;
    case CheckNext::Faulted:
        CU_LOGE("[%s] zone view fit faulted in UView::setFrame (%s, %s, %d ticks after attach): %dx%d -> %dx%d; "
                "no more fits until it is attached again", b->owner.c_str(), zone, path, ticks,
                f.uplug[2] - f.uplug[0], f.uplug[3] - f.uplug[1], f.wrapper[2] - f.wrapper[0], f.wrapper[3] - f.wrapper[1]);
        c->stopHostedChecks();
        return;
    case CheckNext::Settled:
        CU_LOGI("[%s] zone view settled (%s, %d ticks after attach, %d fits%s): %dx%d; checks stop until it is attached again",
                b->owner.c_str(), zone, ticks, s.fits, s.moved ? "" : ", no layout seen",
                f.uplug[2] - f.uplug[0], f.uplug[3] - f.uplug[1]);
        c->stopHostedChecks();
        return;
    case CheckNext::NotLaidOut:
        CU_LOGW("[%s] zone view: not attached, frames unreadable or the zone not laid out %d ticks after attach (%s), "
                "checks stop until it is attached again", b->owner.c_str(), ticks, zone);
        c->stopHostedChecks();
        return;
    case CheckNext::NotZone:
        c->stopHostedChecks();      // Insert Rack embeds, floats, child canvases: never a zone tab's view
        return;
    }
}

class Provider final : public IZoneComponentProvider, public RefCounted {
public:
    explicit Provider(std::shared_ptr<Tab> t) : t_(std::move(t)) {}

    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override
    {
        if (iidEq(iid, FUnknown_iid) || iidEq(iid, kIZoneComponentProvider.t)) {
            addRef(); *obj = static_cast<IZoneComponentProvider*>(this); return kResultOk;
        }
        *obj = nullptr; return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return addRefImpl(); }
    uint32 PLUGIN_API release() override { return releaseImpl(); }

    tresult PLUGIN_API createView(const char* path, FUnknown*, FUnknown** out) override
    {
        *out = nullptr;
        Tab& t = *t_;
        if (t.factory && t.bound) {
            // A native page from the factory, inside a live-swappable host (pagehost.h). None: the canvas below.
            void* page = nullptr;
            Factory make = t.factory;
            callCore("zone tab factory", [&] { page = make(); });
            if (void* view = page ? pagehost::wrap(pagehost::kZone, page) : nullptr) {
                live_[view] = nullptr;
                hosts_.insert(view);
                *out = (FUnknown*)view;               // native UView, used as-is by Cubase
                CU_LOGI("[%s] tab %s: native page created", t.owner.c_str(), path);
                return kResultOk;
            }
        }
        if (t.hasCanvas || !t.bound || t.tmpl.empty()) {
            static const bool hooked = (Canvas::setHostedViewHook(&fitHostedView), true);
            (void)hooked;
            auto* c = new Canvas(t.binding);          // refcount 1 handed to Cubase
            *out = static_cast<IPlugView*>(c);
            live_[(void*)*out] = nullptr;
            CU_LOGI("[%s] tab %s: canvas view created", t.owner.c_str(), path);
            return kResultOk;
        }
        // ctrl::create fires CuControllerClass.created, so the mod adds its values
        // before the template binds name= controls.
        CuController c = t.hasCtrl ? ctrl::create(t.ctrl, t.owner) : nullptr;
        void* view = cb::skinCreateView(t.tmpl.c_str(), c ? cb::controllerIController(ctrl::native(c)) : nullptr);
        if (!view) {
            CU_LOGE("[%s] tab %s: template '%s' did not build", t.owner.c_str(), path, t.tmpl.c_str());
            if (c) ctrl::release(c);
            return kResultFalse;
        }
        live_[view] = c;
        *out = (FUnknown*)view;                   // native UView, used as-is by Cubase
        return kResultOk;
    }

    tresult PLUGIN_API viewRemoved(const char*, FUnknown*, FUnknown* view) override
    {
        hosts_.erase(view);
        auto it = live_.find(view);
        if (it != live_.end()) {
            if (it->second) ctrl::release(it->second);
            live_.erase(it);
        }
        if (t_->factory) postToUi([] { pagehost::prune(); });   // its host, once Cubase has let go of it
        return kResultOk;
    }

    // ProviderRegistry::remove (0x36FE2E0) deletes the PathEntry (and its
    // PlugZoneComponentCreator + IViewListener) synchronously inside
    // unregisterProvider() BEFORE notifying ZoneViewsDynamicConfiguration to
    // rebuild the zone. So viewRemoved() will NEVER be called after
    // unregisterProvider() returns; release immediately so Provider / Tab do not leak.
    void retire()
    {
        std::vector<CuController> ctrls;
        for (auto& [view, c] : live_)
            if (c) ctrls.push_back(c);
        live_.clear();
        hosts_.clear();
        if (!ctrls.empty()) {
            postToUi([ctrls = std::move(ctrls)] {
                for (CuController c : ctrls) ctrl::release(c);
            });
        }
        release();
    }

    bool registerWith(IZoneComponentsProviderRegistry* reg)
    {
        Tab& t = *t_;
        ZoneComponentDesc d = componentDesc(t);
        return reg->registerProvider(t.path.c_str(), &d, this) == kResultOk;
    }

    // Whether this provider can vouch that the creator's entry for `view` (`out`: what createView returned for it) is alive: a
    // page host we still hold, or the zone wrapper of a canvas of ours that is attached (the parent of the UPlugView that
    // hosts the canvas). Nothing vouches for a template tab's view or a page that came unwrapped (no reference of ours): the
    // entry can outlive such a view (~UView tells the creator nothing), so it is not touched.
    bool vouches(void* view, void* out) const
    {
        if (hosts_.count(view)) return pagehost::held(pagehost::kZone, view);
        for (Canvas* c : Canvas::all())
            if ((void*)static_cast<IPlugView*>(c) == out && !c->isDying() && cb::viewAboveCanvas(view, out, c->frame(), 1))
                return true;
        return false;
    }

private:
    std::shared_ptr<Tab> t_;
    std::map<void*, CuController> live_;     // view -> controller (null for canvas views)
    std::set<void*> hosts_;                  // the native page hosts among them (a page that came unwrapped too)
};

std::map<std::string, std::shared_ptr<Tab>> g_tabs;
std::set<std::string> g_loadingOwners;

IZoneComponentsProviderRegistry* registry()
{
    return static_cast<IZoneComponentsProviderRegistry*>(cb::zoneRegistry());
}

uint32_t pickZoneFor(uint32_t supported, const std::string& owner, uint32_t current = 0)
{
    supported &= available();
    uint32_t pref = (g_prefZoneFn && !singleZone(supported)) ? g_prefZoneFn(owner) : 0;
    return pickZone(supported, pref, current);
}

// every zone in `touched`, the Lower Zone last (a zone losing tabs first: an emptied on-demand host tab goes before
// the zone they went to gets its own)
void notifyZones(uint32_t touched, uint32_t last = CU_ZONE_LOWER)
{
    for (uint32_t z : kZoneOrder)
        if ((touched & z) && z != last) tabhost::changed(z);
    if (touched & last) tabhost::changed(last);
}

void notifyOwnerZones(const std::string& owner)
{
    if (!g_ownerZonesChangedFn || owner == "cubays") return;
    g_ownerZonesChangedFn(owner, ownerSupportedZones(owner));
}

// Into Cubase's tab bar. -4 no registry, -5 refused.
int goNative(Tab& t)
{
    if (t.native) return 0;
    auto* reg = registry();
    if (!reg) { CU_LOGE("zone registry unavailable"); return -4; }
    auto it = g_tabs.find(t.id);
    if (it == g_tabs.end()) return -5;
    bool chan = t.activeZone == CU_ZONE_CHANNEL;
    if (chan && !channel::g_ready) { CU_LOGE("[%s] %s: channel column unavailable", t.owner.c_str(), t.path.c_str()); return -5; }
    if (chan) channel::g_ids.insert(t.id);       // before registerProvider: its path check runs inside
    auto* p = new Provider(it->second);
    if (!p->registerWith(reg)) {
        CU_LOGE("[%s] registerProvider(%s) failed", t.owner.c_str(), t.path.c_str());
        if (chan) channel::g_ids.erase(t.id);
        p->release();
        return -5;
    }
    t.native = p;                              // our reference; the registry keeps a raw pointer only
    CU_LOGI("[%s] %s tab %s registered", t.owner.c_str(), zoneLabel(t.activeZone), t.path.c_str());
    return 0;
}

// unregisterProvider frees the creator Cubase made for the path before the zone drops the views, and nothing takes the
// creator's IViewListener off the views it listens to: the zone then calls the freed block (zone-tab.md). Take it off every
// view the creator lists that the provider vouches for (page hosts, attached canvases; cubase.h zoneDetachCreator). Without
// the verified layout nothing is detached, and a freed listener can still be called.
void detachCreator(Tab& t, Provider& p)
{
    cb::ZoneDetach d = cb::zoneDetachCreator(t.path.c_str(), [&p](void* view, void* out) { return p.vouches(view, out); });
    if (!d.layout)
        CU_LOGW("[%s] tab %s: the creator's view listener was not found: nothing detached", t.owner.c_str(), t.path.c_str());
    else if (d.skipped || d.failed)
        CU_LOGW("[%s] tab %s: creator view listener detached from %d of %d view(s): %d not proven alive (left alone), %d failed",
                t.owner.c_str(), t.path.c_str(), d.detached, d.observed, d.skipped, d.failed);
    else if (d.observed)
        CU_LOGI("[%s] tab %s: creator view listener detached from %d view(s)", t.owner.c_str(), t.path.c_str(), d.detached);
}

void leaveNative(Tab& t)
{
    if (!t.native) return;
    Provider* p = t.native;
    t.native = nullptr;
    auto* reg = registry();
    // The creator Cubase made for this path goes with the registration, still listening to the views it made: take its
    // listener off them, and let go of our hold on the page hosts so none outlives the call (pagehost.h dropAll).
    if (reg) {
        detachCreator(t, *p);
        if (t.factory) pagehost::dropAll(pagehost::kZone);
    }
    if (!reg || reg->unregisterProvider(t.path.c_str()) != kResultOk) {
        // Still in the registry (which keeps a raw pointer): retiring it would leave Cubase a dangling provider for the
        // next zone build. Leak it, and keep a Channel id valid for the path check.
        CU_LOGE("[%s] unregisterProvider(%s) failed: the provider stays (leaked)", t.owner.c_str(), t.path.c_str());
        return;
    }
    if (t.activeZone == CU_ZONE_CHANNEL) channel::g_ids.erase(t.id);   // after: unregisterProvider checks the path too
    p->retire();
    CU_LOGI("[%s] %s tab %s unregistered", t.owner.c_str(), zoneLabel(t.activeZone), t.path.c_str());
}

// Moves a tab from its current activeZone to targetZone (must be in supportedZones).
// Does not call tabhost::changed; caller batches notifications.
bool moveTabZone(Tab& t, uint32_t targetZone)
{
    if (t.forceNative || targetZone == t.activeZone || !(t.supportedZones & targetZone)) return false;
    uint32_t oldZone = t.activeZone;
    if (t.native) leaveNative(t);
    else tabhost::dropTab(oldZone, t.id);

    bool wasBound = t.bound;
    if (wasBound) t.unbind();               // keep dying old-zone canvases pointed at placeholder on their old binding
    t.activeZone = targetZone;
    t.path = zonePath(targetZone, t.id);
    t.binding = std::make_shared<CanvasBinding>();
    t.binding->owner = t.owner;
    t.binding->zone = targetZone;

    auto dit = t.zoneDescs.find(targetZone);
    if (dit != t.zoneDescs.end() && wasBound) {
        t.applyDesc(dit->second, /*rebindLive=*/false);
    } else {
        t.binding->cls = placeholderFor(t.binding.get());
        t.binding->placeholder = true;
        t.binding->title = utf8(t.title);
    }

    bool wantNative = !t.embeddable() || tabhost::wantsNative(targetZone, t.id);
    if (wantNative) {
        int rc = goNative(t);
        if (rc != 0 && t.embeddable()) {
            CU_LOGW("[%s] tab %s could not pop out in %s (%d), shown in Cubays tab",
                    t.owner.c_str(), t.id.c_str(), zoneLabel(targetZone), rc);
        }
    }
    CU_LOGI("[%s] tab %s moved %s -> %s", t.owner.c_str(), t.id.c_str(), zoneLabel(oldZone), zoneLabel(targetZone));
    return true;
}

// Rebinds an already-registered tab in its current activeZone (after reload or zone desc update).
int rebindInPlace(Tab& t, const std::string& owner)
{
    bool wasEmbeddable = t.embeddable();
    std::u16string oldTitle = t.title;
    int32 oldPriority = t.priority;
    t.applyDesc(t.zoneDescs[t.activeZone], /*rebindLive=*/true);   // mod reload: keep the tab, swap the code
    CU_LOGI("[%s] tab %s re-bound", owner.c_str(), t.path.c_str());
    if (wasEmbeddable && !t.embeddable() && !t.native) {
        // became a template tab: it can only live in Cubase's bar now
        tabhost::dropTab(t.activeZone, t.id);
        if (int rc = goNative(t); rc != 0) {
            CU_LOGE("[%s] tab %s: template tab could not be registered (%d)", owner.c_str(), t.id.c_str(), rc);
            unregisterTab(t.id);
            return rc;
        }
    } else if (!wasEmbeddable && t.embeddable() && t.native && !tabhost::wantsNative(t.activeZone, t.id)) {
        leaveNative(t);                      // became a canvas tab: back into the strip
    } else if (t.native && (t.title != oldTitle || t.priority != oldPriority)) {
        if (auto* reg = registry()) {
            ZoneComponentDesc rzd = componentDesc(t);
            reg->setDescription(t.path.c_str(), &rzd);
        }
    }
    return 0;
}

int add(uint32_t zones, const CuZoneTabDesc& d, const std::string& owner, bool forceNative, Factory factory = {})
{
    if (!d.id || !*d.id) return -1;
    if (!d.canvas && !d.templateName && !factory) return -2;
    int zrc = 0;
    uint32_t asked = zones;
    zones = resolveZones(zones, available(), zrc);
    if (zrc != 0) {
        CU_LOGE("[%s] tab %s: zones 0x%x not available on this Cubase build (no channel column)", owner.c_str(), d.id, asked);
        return zrc;
    }
    if (forceNative) zones = firstZone(zones);   // host tabs live in exactly one zone

    ZoneDesc zd = ZoneDesc::from(d);
    bool deferLoad = !forceNative && g_loadingOwners.count(owner) > 0;
    auto it = g_tabs.find(d.id);
    if (it != g_tabs.end()) {
        Tab& t = *it->second;
        if (t.owner != owner) {
            CU_LOGE("[%s] tab id '%s' already registered by %s", owner.c_str(), d.id, t.owner.c_str());
            return -3;
        }
        if (factory) t.factory = factory;
        if (t.detachedSinceLoad) {
            t.detachedSinceLoad = false;
            t.supportedZones = zones;
            t.zoneDescs.clear();
            setDescs(t, zones, zd);
            if (deferLoad) {
                t.pendingLoadReconcile = true;
                return 0;
            }
        } else if (t.pendingLoadReconcile && deferLoad) {
            t.supportedZones |= zones;
            setDescs(t, zones, zd);
            return 0;
        } else {
            t.supportedZones |= zones;
            setDescs(t, zones, zd);
        }

        uint32_t desired = forceNative ? zones : pickZoneFor(t.supportedZones, owner, t.activeZone);
        if (desired != t.activeZone) {
            uint32_t oldZone = t.activeZone;
            moveTabZone(t, desired);
            if (!t.bound) t.applyDesc(t.zoneDescs[t.activeZone], /*rebindLive=*/true);
            if (!forceNative) notifyZones(oldZone | t.activeZone, t.activeZone);
            notifyOwnerZones(owner);
            return 0;
        }

        // Adding support/descriptor for the inactive zone must not unbind/rebind the live active canvas.
        if (t.bound && !(zones & t.activeZone)) {
            notifyOwnerZones(owner);
            return 0;
        }

        if (int rc = rebindInPlace(t, owner); rc != 0) return rc;
        if (!forceNative) tabhost::changed(t.activeZone);
        notifyOwnerZones(owner);
        return 0;
    }

    if (inspector::sectionIdTaken(d.id)) {        // project:leftzone:<id> is the section's (inspector.h)
        CU_LOGE("[%s] tab id '%s' is a track Inspector section's id", owner.c_str(), d.id);
        return -7;
    }
    auto t = std::make_shared<Tab>();
    t->id = d.id;
    t->owner = owner;
    t->supportedZones = zones;
    setDescs(*t, zones, zd);
    t->title = zd.hasTitle ? zd.title : std::u16string(t->id.begin(), t->id.end());
    t->forceNative = forceNative;
    t->factory = factory;
    t->binding->owner = owner;

    // Defer initial publication of canvas tabs during CubaysModMain so per-zone
    // registration calls reconcile into the user's preferred zone in one step.
    if (deferLoad && zd.tmpl.empty()) {
        t->pendingLoadReconcile = true;
        t->pendingNewTab = true;
        g_tabs[t->id] = t;
        return 0;
    }

    t->activeZone = forceNative ? zones : pickZoneFor(zones, owner);
    t->path = zonePath(t->activeZone, t->id);
    t->binding->zone = t->activeZone;
    t->applyDesc(t->zoneDescs[t->activeZone], /*rebindLive=*/false);
    g_tabs[t->id] = t;

    bool native = !t->embeddable() || tabhost::wantsNative(t->activeZone, t->id);
    if (native) {
        int rc = goNative(*t);
        if (rc != 0 && !t->embeddable()) { g_tabs.erase(d.id); return rc; }
        if (rc != 0) {                           // popped out last time, refused now: keep it in the strip
            CU_LOGW("[%s] tab %s could not pop out (%d), shown in the Cubays tab", owner.c_str(), t->id.c_str(), rc);
            native = false;
        }
    }
    if (!native) CU_LOGI("[%s] tab %s added to %s Cubays tab", owner.c_str(), t->id.c_str(), zoneLabel(t->activeZone));
    if (!forceNative) tabhost::changed(t->activeZone);   // the strip, right-zone on-demand host, or open setup list
    notifyOwnerZones(owner);
    return 0;
}

} // namespace

CuCanvasClass placeholderClass(CanvasBinding* b) { return placeholderFor(b); }

void setModHooks(PreferredZoneFn prefFn, OwnerZonesChangedFn changedFn)
{
    g_prefZoneFn = prefFn;
    g_ownerZonesChangedFn = changedFn;
}

bool tabIdTaken(const std::string& id) { return g_tabs.count(id) > 0; }

int registerTab(const CuZoneTabDesc& d, const std::string& owner) { return add(CU_ZONE_LOWER, d, owner, false); }
int registerTabIn(uint32_t zones, const CuZoneTabDesc& d, const std::string& owner) { return add(zones, d, owner, false); }
int registerNative(const CuZoneTabDesc& d, const std::string& owner) { return add(CU_ZONE_LOWER, d, owner, true); }
int registerNativeIn(uint32_t zone, const CuZoneTabDesc& d, const std::string& owner) { return add(zone, d, owner, true); }
int registerFactoryIn(uint32_t zone, const CuZoneTabDesc& d, Factory factory, const std::string& owner)
{
    if (!factory) return -2;
    return add(zone, d, owner, true, std::move(factory));
}

void detachOwner(const std::string& owner)
{
    uint32_t touched = 0;
    std::vector<std::shared_ptr<Tab>> owned;
    for (auto& [id, t] : g_tabs)
        if (t->owner == owner) owned.push_back(t);
    for (auto& t : owned) {
        t->detachedSinceLoad = true;
        t->unbind();
        if (!t->native && !t->forceNative) touched |= t->activeZone;
    }
    ctrl::killOwner(owner);
    notifyZones(touched);
}

void removeOwner(const std::string& owner)
{
    std::vector<std::string> ids;
    for (auto& [id, t] : g_tabs)
        if (t->owner == owner) ids.push_back(id);
    for (auto& id : ids) {
        CU_LOGI("[%s] tab %s removed", owner.c_str(), id.c_str());
        unregisterTab(id);
    }
}

void beginOwnerLoad(const std::string& owner)
{
    if (!owner.empty()) g_loadingOwners.insert(owner);
}

void endOwnerLoad(const std::string& owner, bool succeeded)
{
    g_loadingOwners.erase(owner);
    std::vector<std::shared_ptr<Tab>> pending;
    for (auto& [id, t] : g_tabs)
        if (!t->forceNative && t->owner == owner && t->pendingLoadReconcile) pending.push_back(t);

    if (!succeeded) {
        for (auto& t : pending) {
            t->pendingLoadReconcile = false;
            t->light = 0;
            if (t->pendingNewTab) g_tabs.erase(t->id);
        }
        return;
    }

    uint32_t touched = 0;
    for (auto& t : pending) {
        t->pendingLoadReconcile = false;
        if (t->pendingNewTab) {
            t->pendingNewTab = false;
            t->activeZone = pickZoneFor(t->supportedZones, owner);
            t->path = zonePath(t->activeZone, t->id);
            t->binding->zone = t->activeZone;
            t->applyDesc(t->zoneDescs[t->activeZone], /*rebindLive=*/false);
            bool native = !t->embeddable() || tabhost::wantsNative(t->activeZone, t->id);
            if (native) {
                int rc = goNative(*t);
                if (rc != 0 && !t->embeddable()) { g_tabs.erase(t->id); continue; }
                if (rc != 0) {
                    CU_LOGW("[%s] tab %s could not pop out (%d), shown in the Cubays tab",
                            owner.c_str(), t->id.c_str(), rc);
                    native = false;
                }
            }
            if (!native) CU_LOGI("[%s] tab %s added to %s Cubays tab",
                                 owner.c_str(), t->id.c_str(), zoneLabel(t->activeZone));
            touched |= t->activeZone;
        } else {
            uint32_t desired = pickZoneFor(t->supportedZones, owner, t->activeZone);
            if (desired != t->activeZone) {
                uint32_t oldZone = t->activeZone;
                moveTabZone(*t, desired);
                if (!t->bound) t->applyDesc(t->zoneDescs[t->activeZone], /*rebindLive=*/true);
                touched |= (oldZone | t->activeZone);
            } else {
                if (rebindInPlace(*t, owner) == 0) touched |= t->activeZone;
            }
        }
    }
    // Drop any tab from the previous load that the reloaded mod did not re-register.
    std::vector<std::shared_ptr<Tab>> dropped;
    for (auto& [id, t] : g_tabs)
        if (!t->forceNative && t->owner == owner && t->detachedSinceLoad) dropped.push_back(t);
    for (auto& t : dropped) {
        uint32_t z = t->activeZone;
        g_tabs.erase(t->id);
        if (t->native) leaveNative(*t);
        else tabhost::dropTab(z, t->id);
        touched |= z;
        CU_LOGI("[%s] tab %s dropped after reload", owner.c_str(), t->id.c_str());
    }

    notifyZones(touched);
    notifyOwnerZones(owner);
}

void unregisterTab(const std::string& id)
{
    unregisterTabIn(id, kAllZones);
}

void unregisterTabIn(const std::string& id, uint32_t zones)
{
    zones &= kAllZones;
    if (!zones) return;
    auto it = g_tabs.find(id);
    if (it == g_tabs.end()) return;
    auto t = it->second;
    uint32_t oldZone = t->activeZone;
    t->supportedZones &= ~zones;
    for (uint32_t z : kZoneOrder)
        if (zones & z) t->zoneDescs.erase(z);

    if (t->pendingNewTab) {
        if (t->supportedZones == 0) g_tabs.erase(it);
        return;
    }

    if (t->supportedZones == 0) {
        g_tabs.erase(it);
        t->unbind();
        if (t->native) leaveNative(*t);
        else tabhost::dropTab(oldZone, id);
        if (!t->forceNative) tabhost::changed(oldZone);
        notifyOwnerZones(t->owner);
        return;
    }
    if (!(t->supportedZones & t->activeZone)) {
        uint32_t fallback = pickZoneFor(t->supportedZones, t->owner);
        moveTabZone(*t, fallback);
        if (!t->forceNative) notifyZones(oldZone | fallback, fallback);
    }
    notifyOwnerZones(t->owner);
}

void unregisterAll()
{
    // Process shutdown: unbind every live tab (including popped-out native tabs) while mods are still
    // alive so no canvas callback can run after CubaysModExit, then unregister and deliberately leak
    // the providers - project windows may still release views after our terminate().
    tabhost::shutdown();
    std::vector<std::shared_ptr<Tab>> all;
    all.reserve(g_tabs.size());
    for (auto& [id, t] : g_tabs) all.push_back(t);
    for (auto& t : all) {
        bool wasBound = t->bound;
        bool wasNative = t->native != nullptr;
        t->unbind();
        if (wasBound && wasNative)
            CU_LOGI("[%s] shutdown: unbound native tab %s (%s)", t->owner.c_str(), t->id.c_str(), t->path.c_str());
    }
    if (auto* reg = registry()) {
        for (auto& t : all) {
            if (!t->native) continue;
            detachCreator(*t, *t->native);     // the hosts stay leaked: nothing may call the freed creator
            reg->unregisterProvider(t->path.c_str());
            if (t->activeZone == CU_ZONE_CHANNEL) channel::g_ids.erase(t->id);
        }
    }
    g_tabs.clear();
}

// The zones of the owner's first tab that has a choice (more than one zone), else the zone its first tab is in.
uint32_t ownerSupportedZones(const std::string& owner)
{
    uint32_t single = 0;
    for (auto& [id, t] : g_tabs) {
        if (t->forceNative || t->owner != owner || t->pendingNewTab) continue;
        if (zoneCount(t->supportedZones) > 1) return t->supportedZones & kAllZones;
        if (!single) single = t->activeZone;
    }
    return single;
}

uint32_t ownerActiveZone(const std::string& owner)
{
    uint32_t fallback = 0;
    for (auto& [id, t] : g_tabs) {
        if (t->forceNative || t->owner != owner || t->pendingNewTab) continue;
        if (zoneCount(t->supportedZones) > 1) return t->activeZone;
        if (!fallback) fallback = t->activeZone;
    }
    return fallback;
}

void setOwnerZone(const std::string& owner, uint32_t targetZone)
{
    if (!singleZone(targetZone) || !(targetZone & available())) return;
    uint32_t touched = 0;
    std::vector<std::shared_ptr<Tab>> list;
    for (auto& [id, t] : g_tabs)
        if (!t->forceNative && t->owner == owner) list.push_back(t);
    for (auto& t : list) {
        uint32_t oldZone = t->activeZone;
        if (moveTabZone(*t, targetZone)) touched |= (oldZone | targetZone);
    }
    // The zones losing tabs first, so an emptied on-demand host tab unregisters cleanly.
    notifyZones(touched, targetZone);
}

uint32_t availableZones() { return available(); }

void startZones()
{
    uintptr_t a = sym::get("ProviderRegistry::validatePath");
    if (!a) {
        CU_LOGW("channel column: ProviderRegistry::validatePath is not in the map for this Cubase build - "
                "CU_ZONE_CHANNEL unavailable");
        return;
    }
    // Enabled at once, not with the other core hooks at the end of lateStart: the mods start before that and may
    // place their tabs in the channel column.
    size_t mark = hooks::coreHookMark();
    if (!hooks::install(a, (void*)&channel::hkValidate, (void**)&channel::g_orig, "ProviderRegistry::validatePath")) {
        CU_LOGE("channel column: path check hook failed - CU_ZONE_CHANNEL unavailable");
        return;
    }
    if (!hooks::enableNow(a)) {
        hooks::holdCoreHooksFrom(mark);          // never enabled later by enableAll either
        CU_LOGE("channel column: path check hook not enabled - CU_ZONE_CHANNEL unavailable");
        return;
    }
    channel::g_ready = true;
    CU_LOGI("channel column available (CU_ZONE_CHANNEL)");
}

bool setLight(const std::string& owner, const std::string& id, int32_t light)
{
    const auto it = g_tabs.find(id);
    if (it == g_tabs.end() || it->second->owner != owner) return false;
    Tab& t = *it->second;
    // Registration from CubaysModMain is published by endOwnerLoad. Keep the initial light with that tab.
    if (!t.bound && !t.pendingLoadReconcile) return false;
    if (t.light != light) {
        t.light = light;
        if (!t.pendingLoadReconcile && !t.native) tabhost::lightChanged(t.activeZone, id, light);
    }
    return true;
}

std::vector<TabInfo> tabs(uint32_t zone)
{
    std::vector<TabInfo> v;
    for (auto& [id, t] : g_tabs) {
        if (t->forceNative || t->pendingNewTab || t->activeZone != zone) continue;
        v.push_back({ t->id, t->owner, utf8(t->title), t->priority, t->activeZone, t->supportedZones,
                      t->embeddable(), t->native != nullptr, t->light, t->bound });
    }
    return v;
}

std::shared_ptr<CanvasBinding> bindingOf(const std::string& id, uint32_t zone)
{
    auto it = g_tabs.find(id);
    if (it == g_tabs.end()) return nullptr;
    if (zone != 0 && it->second->activeZone != zone) return nullptr;
    return it->second->binding;
}

bool setNative(const std::string& id, bool native)
{
    auto it = g_tabs.find(id);
    if (it == g_tabs.end()) return false;
    Tab& t = *it->second;
    if (!t.embeddable()) return native;          // template tabs only live in Cubase's bar
    if (native == (t.native != nullptr)) return true;
    if (native) {
        tabhost::dropTab(t.activeZone, id);      // its strip canvases go first
        if (goNative(t) != 0) { tabhost::changed(t.activeZone); return false; }
        CU_LOGI("[%s] tab %s popped out (%s)", t.owner.c_str(), id.c_str(), zoneLabel(t.activeZone));
    } else {
        leaveNative(t);
        CU_LOGI("[%s] tab %s back in the %s Cubays tab", t.owner.c_str(), id.c_str(), zoneLabel(t.activeZone));
    }
    tabhost::changed(t.activeZone);
    return true;
}

} // namespace cucu::zone
