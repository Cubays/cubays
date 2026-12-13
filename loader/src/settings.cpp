// "Mods" category in Cubase's Settings dialog. See settings.h for how the dialog is built.
#include <windows.h>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include "canvas.h"
#include "controller.h"
#include "cubase.h"
#include "hooks.h"
#include "log.h"
#include "manager.h"
#include "product.h"
#include "runtime.h"
#include "settings.h"
#include "skinext.h"
#include "style.h"
#include "symbols.h"
#include "watchdog.h"

namespace cucu::settings {

namespace {

// ---------------------------------------------------------------- node tree
// Preferences::Node (0x78 bytes, MSVC STL, release layout). Children live inline
// in a std::vector<Node>; leaves are 16-byte handles to the preference objects.
struct Leaf { void* a; void* b; };                 // copied raw, never destroyed (see below)
struct PNode {
    int32_t            type;        // 0 root, 1 Category, 2 Area, 3 Section, 4 Group
    std::wstring       name;        // L"Key Commands" - controller names ("Category::...") derive from it
    std::wstring       title;       // localized display / search title
    std::vector<PNode> children;
    std::vector<Leaf>  leaves;
};
static_assert(sizeof(PNode) == 0x78, "Preferences::Node size");
static_assert(offsetof(PNode, name) == 0x08 && offsetof(PNode, title) == 0x28 &&
              offsetof(PNode, children) == 0x48 && offsetof(PNode, leaves) == 0x60, "Preferences::Node layout");

constexpr const char* kCategory = "Mods";
constexpr const wchar_t* kCategoryW = L"Mods";
constexpr const wchar_t* kCategoryTitle = L"Mods";
constexpr const char* kViewName = "CubaysModsSettingsView";

// Trees handed to Cubase. Never freed: the dialog keeps Node pointers for its
// lifetime (SettingsNodeController+0x28), and the leaf handles are shared with
// Cubase's own tree, so destroying a copy must never release them.
std::vector<PNode*> g_trees;

void dumpTree(const PNode& n, int depth)
{
    if (depth > 2) return;
    CU_LOGI("settings: %*s[%d] '%s' \"%s\" children=%zu leaves=%zu", depth * 2, "", n.type, narrow(n.name).c_str(),
            narrow(n.title).c_str(), n.children.size(), n.leaves.size());
    for (auto& c : n.children) dumpTree(c, depth + 1);
}

bool sane(const PNode& root)
{
    // cheap plausibility check before trusting the layout
    if (root.children.size() == 0 || root.children.size() > 64) return false;
    for (auto& c : root.children)
        if (c.type != 1 || c.name.empty() || c.name.size() > 128 || c.children.size() > 256) return false;
    return true;
}

using CtorFn = void* (__fastcall*)(void* self, const PNode* root, const void* path);
CtorFn g_origCtor = nullptr;
bool   g_layoutBad = false;
int    g_dialogsBuilt = 0;      // Settings dialogs constructed this session (openAt: did its call open one?)

bool templatesActive();

void* __fastcall hkDialogCtor(void* self, const PNode* root, const void* path)
{
    const PNode* use = root;
    ++g_dialogsBuilt;
    if (root && !g_layoutBad && templatesActive()) {
        static bool dumped = false;
        if (!dumped) { dumped = true; dumpTree(*root, 0); }
        if (!sane(*root)) {
            g_layoutBad = true;
            CU_LOGE("settings: preference tree does not look like 16.0.5's - Mods category disabled");
        } else {
            bool has = false;
            for (auto& c : root->children) has |= c.name == kCategoryW;
            if (!has) {
                auto* copy = new PNode(*root);
                PNode mods{};
                mods.type = 1;
                mods.name = kCategoryW;
                mods.title = kCategoryTitle;
                copy->children.push_back(std::move(mods));
                g_trees.push_back(copy);
                use = copy;
            }
        }
    }
    return g_origCtor(self, use, path);
}

// ---------------------------------------------------------------- templates (via skinext)
int g_extHandles[3]{};

bool templatesActive()
{
    return g_extHandles[0] > 0 && g_extHandles[1] > 0 && g_extHandles[2] > 0;
}

void unregisterTemplates()
{
    for (int& h : g_extHandles) {
        if (h > 0) { skinext::removeCore(h); h = 0; }
    }
}

// Plain frame (no C++ objects) so __finally rolls back partial registrations if any call faults.
void registerThreeTemplates(const char* inspXml, const char* headXml, const char* bodyXml, bool* okOut)
{
    bool ok = false;
    __try {
        g_extHandles[0] = skinext::extendCore("SettingsPageCategoryInspector",
                                              "<nav-tab-side name=\"Category::Key Commands\"", CU_SKIN_AFTER, inspXml);
        if (g_extHandles[0] > 0)
            g_extHandles[1] = skinext::extendCore("SettingsPageHeader",
                                                  "<exposure name=\"Category::Key Commands\"", CU_SKIN_AFTER, headXml);
        if (g_extHandles[1] > 0)
            g_extHandles[2] = skinext::extendCore("SettingsPageContent",
                                                  "<exposure name=\"Category::Key Commands\"", CU_SKIN_AFTER, bodyXml);
        ok = templatesActive();
    } __finally {
        if (!ok) unregisterTemplates();
    }
    *okOut = ok;
}

bool registerTemplates()
{
    unregisterTemplates();
    const std::string cat = std::string("Category::") + kCategory;
    const std::string search = std::string("Search::") + kCategory;

    const std::string inspXml =
        "\n\t\t\t\t\t\t\t\t<fixed-height-spacer unit-size=\"0.5,0.5\" resizable=\"horizontal\"/>"
        "\n\t\t\t\t\t\t\t\t<nav-tab-side name=\"" + cat + "\" id=\"" + search + "\" title=\"" +
        kCategory + "\" symbol=\"extensionIcon\"/>";
    const std::string headXml =
        "\n\t\t\t\t\t<exposure name=\"" + cat + "\" id=\"" + search + "\">"
        "<controller name=\"" + cat + "\"><view size=\"0,0,0,0\" resizable=\"horizontal\"/></controller>"
        "</exposure>";
    const std::string bodyXml =
        "\n\t\t\t\t<exposure name=\"" + cat + "\" id=\"" + search + "\">"
        "<controller name=\"" + cat + "\">"
        "<view name=\"" + kViewName + "\" size=\"0,0,600,400\" attach=\"all\"/>"
        "</controller></exposure>";

    bool ok = false;
    registerThreeTemplates(inspXml.c_str(), headXml.c_str(), bodyXml.c_str(), &ok);
    if (!ok) {
        CU_LOGE("settings: skin templates not as expected - Mods category disabled");
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- ColorSetPreferenceController refresh
constexpr const char* kColorSetPrefCtrlRtti =
    ".?AVColorSetPreferenceController@ColorSetPreference@Project@Steinberg@@";
uintptr_t g_colorSetCtrlVt = 0;
bool      g_colorSetCtrlVtScanned = false;

uintptr_t colorSetCtrlVt()
{
    if (!g_colorSetCtrlVtScanned) {
        g_colorSetCtrlVtScanned = true;
        g_colorSetCtrlVt = hooks::vtableOf(kColorSetPrefCtrlRtti, 0);
    }
    return g_colorSetCtrlVt;
}

void* findColorSetInNode(const PNode& node, uintptr_t targetVt, int leafOff, int depth, int& visited)
{
    if (depth > 8 || ++visited > 1024) return nullptr;
    if (node.leaves.size() > 256 || node.children.size() > 256) return nullptr;
    for (const Leaf& leaf : node.leaves) {
        if (!leaf.b) continue;
        void* cand = static_cast<char*>(leaf.b) - leafOff;
        uintptr_t vt = 0;
        if (hooks::safeCopy(cand, &vt, sizeof vt) && vt == targetVt)
            return cand;
    }
    for (const PNode& ch : node.children) {
        if (void* hit = findColorSetInNode(ch, targetVt, leafOff, depth + 1, visited))
            return hit;
    }
    return nullptr;
}

void* sehFindColorSetCtrl(void* mgr, int rootOff, int leafOff, uintptr_t targetVt)
{
    __try {
        const auto* root = reinterpret_cast<const PNode*>(static_cast<const char*>(mgr) + rootOff);
        if (!sane(*root)) return nullptr;
        int visited = 0;
        return findColorSetInNode(*root, targetVt, leafOff, 0, visited);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

// ---------------------------------------------------------------- page view
std::shared_ptr<CanvasBinding> g_binding;

// UView / UPlugView fields (16.0.5 defaults, overridable through the map).
struct ViewLayout {
    int flags = 0x28, parent = 0x20, getWindowSlot = 94, holder = 0x50, platformWindow = 0x80;
    int impl = 0x58, implPlug = 0x20, implPlatform = 0x78;
    int node = 0x30, nodeOwner = 0x138, nodeChildren = 0x198;
    uint32_t attachedBit = 0x200000;
};
ViewLayout g_vl;

template <class T> T& at(void* p, int off) { return *reinterpret_cast<T*>(static_cast<char*>(p) + off); }

void* implOf(void* view) { return at<void*>(view, g_vl.impl); }
bool attachedNow(void* view) { return (at<uint32_t>(view, g_vl.flags) & g_vl.attachedBit) != 0; }
bool platformReady(void* view) { void* i = implOf(view); return i && at<void*>(i, g_vl.implPlatform); }

// Diagnostics: the view's window and that window's platform window (null while
// the window is not realized). Plain reads behind SEH, no objects to unwind.
void windowInfo(void* view, void** win, void** platform)
{
    *win = *platform = nullptr;
    __try {
        using GetWindowFn = void* (__fastcall*)(void*);
        void* w = reinterpret_cast<GetWindowFn>((*reinterpret_cast<void***>(view))[g_vl.getWindowSlot])(view);
        *win = w;
        if (w) if (void* h = at<void*>(w, g_vl.holder)) *platform = at<void*>(h, g_vl.platformWindow);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// Page view diagnostics. In the Settings dialog our page never finished an
// attach: these hooks log every attach / remove / destroy of our own page view
// before and after Cubase's code runs (exceptions included), and a ticker logs
// the view's ancestor chain whenever it changes, so one run shows where it stops.
using PlugAttachFn = uintptr_t(__fastcall*)(void* view, void* parent);
using PlugDtorFn = void* (__fastcall*)(void* view, uint32_t flags);
PlugAttachFn g_origPlugAttached = nullptr;
PlugAttachFn g_origPlugRemoved = nullptr;
PlugDtorFn   g_origPlugDtor = nullptr;

struct Tracked { void* view; std::string last; };
std::vector<Tracked> g_tracked;            // page views made by pageFactory, until destroyed
int g_stateTicker = 0;

bool isTracked(void* view)
{
    for (auto& t : g_tracked) if (t.view == view) return true;
    return false;
}

uintptr_t vtRva(void* obj)                 // vtable RVA inside Cubase, 0 otherwise
{
    uintptr_t vt = *reinterpret_cast<uintptr_t*>(obj);
    const auto& img = hooks::host();
    return (vt >= img.base && vt < img.base + img.size) ? vt - img.base : 0;
}

// "view vt=.. f=.. <- parent vt=.. f=.. <- ..." (f: bit 0 visible, 0x200000 attached)
bool chainState(void* view, char* out, size_t cap)
{
    __try {
        size_t n = 0;
        out[0] = 0;
        void* p = view;
        for (int i = 0; p && i < 8 && n + 80 < cap; ++i) {
            n += snprintf(out + n, cap - n, "%s%p vt=%llx f=%08x", i ? " <- " : "", p,
                          (unsigned long long)vtRva(p), at<uint32_t>(p, g_vl.flags));
            p = at<void*>(p, g_vl.parent);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void stateTick()
{
    for (auto& t : g_tracked) {
        char buf[1024];
        if (!chainState(t.view, buf, sizeof buf)) strcpy_s(buf, "(unreadable)");
        if (t.last != buf) { t.last = buf; CU_LOGI("settings: page state %s", buf); }
    }
}

// The UI::View node tree under a view: node, node vtable, owning UView, owner vtable.
// Cubase's view walkers take every node's owner as a live UView without checking,
// so a node whose owner is null or already destroyed crashes them.
struct NodeLine { void* node; uintptr_t nodeVt; void* owner; uintptr_t ownerVt; int depth; int children; };

void collectNodes(void* node, int depth, NodeLine* out, int cap, int* n)
{
    if (!node || *n >= cap || depth > 6) return;
    void** data = at<void**>(node, g_vl.nodeChildren);
    size_t count = at<size_t>(node, g_vl.nodeChildren + 8) / sizeof(void*);
    void* owner = at<void*>(node, g_vl.nodeOwner);
    out[(*n)++] = { node, vtRva(node), owner, owner ? vtRva(owner) : 0, depth, (int)count };
    for (size_t i = 0; i < count && *n < cap; ++i) collectNodes(data[i], depth + 1, out, cap, n);
}

bool collectGuarded(void* view, NodeLine* out, int cap, int* n)
{
    __try { collectNodes(at<void*>(view, g_vl.node), 0, out, cap, n); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void logNodes(void* view, const char* when)
{
    NodeLine lines[48];
    int n = 0;
    bool ok = collectGuarded(view, lines, 48, &n);
    CU_LOGI("settings: nodes under %p (%s)%s: %d", view, when, ok ? "" : " [read fault, partial]", n);
    for (int i = 0; i < n; ++i) {
        const NodeLine& l = lines[i];
        CU_LOGI("settings:   %*snode %p vt=%llx owner %p vt=%llx children %d", l.depth * 2, "", l.node,
                (unsigned long long)l.nodeVt, l.owner, (unsigned long long)l.ownerVt, l.children);
    }
}

// A UView whose node points back at it; false for null, destroyed or foreign objects.
bool viewSane(void* view)
{
    __try {
        void* node = at<void*>(view, g_vl.node);
        return node && at<void*>(node, g_vl.nodeOwner) == view;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// SettingsDialog::walkViews recurses into each child node's owner with no null
// check. Skip such children (as a view with nothing to collect) and log where.
using WalkFn = bool(__fastcall*)(void* view, void* ctx);
WalkFn g_origWalk = nullptr;
void* g_walkStack[64];
int g_walkDepth = 0;
int g_walkSkipLogs = 0;

bool __fastcall hkWalk(void* view, void* ctx)
{
    if (!view || !viewSane(view)) {
        if (g_walkSkipLogs < 4) {
            ++g_walkSkipLogs;
            void* parent = (g_walkDepth > 0 && g_walkDepth <= 64) ? g_walkStack[g_walkDepth - 1] : nullptr;
            char buf[1024];
            if (!parent || !chainState(parent, buf, sizeof buf)) strcpy_s(buf, "(unknown)");
            CU_LOGW("settings: view walk skipped child %p (no live view) under %s", view, buf);
            if (parent) logNodes(parent, "walk");
        }
        return true;
    }
    if (g_walkDepth < 64) g_walkStack[g_walkDepth] = view;
    ++g_walkDepth;
    bool r = g_origWalk(view, ctx);
    --g_walkDepth;
    return r;
}

int logException(EXCEPTION_POINTERS* ep, const char* what)
{
    CU_LOGE("settings: exception %08lx at %s inside %s", ep->ExceptionRecord->ExceptionCode,
            watchdog::describe(ep->ExceptionRecord->ExceptionAddress).c_str(), what);
    return EXCEPTION_CONTINUE_SEARCH;     // only log; Cubase's own handlers decide
}

uintptr_t callLogged(PlugAttachFn fn, void* view, void* parent, const char* what)
{
    __try { return fn(view, parent); }
    __except (logException(GetExceptionInformation(), what)) { return 0; }
}

uintptr_t __fastcall hkPlugAttached(void* view, void* parent)
{
    if (!isTracked(view)) return g_origPlugAttached(view, parent);
    void *w, *p;
    windowInfo(view, &w, &p);
    char buf[1024];
    if (!chainState(view, buf, sizeof buf)) strcpy_s(buf, "(unreadable)");
    CU_LOGI("settings: page attach enter (parent %p, window %p, platform window %p): %s", parent, w, p, buf);
    uintptr_t r = callLogged(g_origPlugAttached, view, parent, "UPlugView::attached");
    CU_LOGI("settings: page attach returned %llu (attached %d, platform view %d)", (unsigned long long)r,
            (int)attachedNow(view), (int)platformReady(view));
    logNodes(view, "after attach");
    return r;
}

uintptr_t __fastcall hkPlugRemoved(void* view, void* parent)
{
    if (!isTracked(view)) return g_origPlugRemoved(view, parent);
    CU_LOGI("settings: page removed enter (parent %p, platform view %d)", parent, (int)platformReady(view));
    uintptr_t r = callLogged(g_origPlugRemoved, view, parent, "UPlugView::removed");
    CU_LOGI("settings: page removed returned");
    logNodes(view, "after removed");
    return r;
}

void* __fastcall hkPlugDtor(void* view, uint32_t flags)
{
    for (size_t i = 0; i < g_tracked.size(); ++i)
        if (g_tracked[i].view == view) {
            CU_LOGI("settings: page view %p destroyed", view);
            g_tracked.erase(g_tracked.begin() + i);
            break;
        }
    return g_origPlugDtor(view, flags);
}

// ---------------------------------------------------------------- page provider
struct Provider {
    std::string owner;
    PageCreateFn create = nullptr;
    PageSyncFn sync = nullptr;
    void* user = nullptr;
    PageFocusFn focus = nullptr;
    void* focusUser = nullptr;
};
Provider g_provider;

void* providerView()
{
    if (!g_provider.create) return nullptr;
    Provider p = g_provider;
    CuView v = nullptr;                    // its module cannot be unloaded while it builds; a fault: no page
    callMod(p.owner, "settings page create", [&] { v = p.create(p.user); });
    return v;
}

void setResizable(void* v)
{
    // Built outside a layout: it has to be told to stretch with its parent, or it keeps
    // the template's natural size (a short strip).
    uint32_t& flags = at<uint32_t>(v, g_vl.flags);
    flags = (flags & 0xFFFFF0FF) | 0xF00;
}

// ---------------------------------------------------------------- page host (live swap)
// The dialog builds each category page once and keeps it until it closes, so a page
// handed to it directly can never change. Instead it gets a host view of ours with the
// provider's page inside; when the UI module reloads or the mod list changes, the page
// inside is replaced (UView insertView / removeView) and the dialog never notices.
// Reference rules (UView is an FObject: addRef vslot 1, release vslot 2, count at +8):
//   created view = 1 reference, ours; insertView adopts it (the parent's destructor
//   releases its children); removeView hands it back, so we release a removed page.
//   The host: the dialog adopts the creation reference, we add one, so a count of 1
//   means the dialog let go (Settings closed) and the host is only ours to release.
struct HostLayout {
    int insertSlot = 70, removeSlot = 71, refCount = 0x08, nodeFrame = 0x200;
};
HostLayout g_hl;
using SetFrameFn = void(__fastcall*)(void*, const int32_t*, bool);
SetFrameFn g_setFrame = nullptr;
std::string g_hostTemplate;                // empty: no live swap, pages go to the dialog directly
std::string g_hostXml;
CuController g_hostCtrl = nullptr;

struct Host { void* view; void* page; };
std::vector<Host> g_hosts;
bool g_swapQueued = false;

template <class R, class... A> R vslot(void* obj, int slot, A... a)
{
    return reinterpret_cast<R(__fastcall*)(void*, A...)>((*reinterpret_cast<void***>(obj))[slot])(obj, a...);
}
int32_t refs(void* o) { return at<int32_t>(o, g_hl.refCount); }
void addRef(void* o) { vslot<uint32_t>(o, 1); }
void release(void* o) { vslot<uint32_t>(o, 2); }

size_t childCount(void* view)
{
    void* node = at<void*>(view, g_vl.node);
    return node ? at<size_t>(node, g_vl.nodeChildren + 8) / sizeof(void*) : 0;
}

// Plain frames behind SEH (no C++ objects): Cubase's own code on our view tree.
bool sehInsert(void* host, void* page)
{
    __try {
        void* node = at<void*>(host, g_vl.node);
        const int32_t* f = reinterpret_cast<const int32_t*>(static_cast<char*>(node) + g_hl.nodeFrame);
        int32_t fill[4] = { 0, 0, f[2] - f[0], f[3] - f[1] };     // the host's whole area
        if (!vslot<bool>(host, g_hl.insertSlot, (int)childCount(host), page)) return false;
        g_setFrame(page, fill, true);
        return true;
    } __except (logException(GetExceptionInformation(), "settings page insert")) { return false; }
}

bool sehRemove(void* host, void* page)
{
    __try { return vslot<bool>(host, g_hl.removeSlot, page); }
    __except (logException(GetExceptionInformation(), "settings page remove")) { return false; }
}

// Hosts the dialog has let go of (Settings closed): release them, which frees their page.
void pruneHosts()
{
    for (size_t i = 0; i < g_hosts.size();) {
        if (refs(g_hosts[i].view) > 1) { ++i; continue; }
        CU_LOGI("settings: page host %p released (Settings closed)", g_hosts[i].view);
        release(g_hosts[i].view);
        g_hosts.erase(g_hosts.begin() + i);
    }
}

// The dialog's view for a provider page: a host with the page inside, or the page itself
// when live swap is unavailable.
void* hostPage(void* page)
{
    setResizable(page);
    if (g_hostTemplate.empty()) return page;
    pruneHosts();
    if (!cb::skinHasTemplate(g_hostTemplate.c_str()) && !cb::skinAddXml(g_hostXml.c_str())) {
        CU_LOGW("settings: page host template missing - the page cannot be swapped while shown");
        return page;
    }
    void* host = cb::skinCreateView(g_hostTemplate.c_str(), cb::controllerIController(ctrl::native(g_hostCtrl)));
    if (!host) {
        CU_LOGW("settings: page host not built - the page cannot be swapped while shown");
        return page;
    }
    setResizable(host);
    int32_t before = refs(page);
    if (!sehInsert(host, page)) {
        CU_LOGE("settings: page host %p refused the page", host);
        release(host);
        return page;
    }
    addRef(host);
    g_hosts.push_back({ host, page });
    CU_LOGI("settings: page host %p holds page %p (refs page %d -> %d, host %d)", host, page, before,
            refs(page), refs(host));
    return host;
}

// Replaces the page inside every live host with a fresh one from the provider. Runs as
// its own UI task: never inside the provider's callbacks or the old page's event handling.
void swapPages(const char* why)
{
    g_swapQueued = false;
    pruneHosts();
    for (auto& h : g_hosts) {
        void* page = providerView();
        if (!page) { CU_LOGW("settings: no new page (%s) - keeping the shown one", why); return; }
        setResizable(page);
        void* old = h.page;
        if (at<void*>(old, g_vl.parent) != h.view || !sehRemove(h.view, old)) {
            CU_LOGE("settings: page host %p no longer holds page %p - not swapped", h.view, old);
            release(page);
            continue;
        }
        if (!sehInsert(h.view, page)) {
            // Put the old one back rather than leave the category empty.
            CU_LOGE("settings: page host %p refused the new page - old page restored", h.view);
            release(page);
            if (!sehInsert(h.view, old)) CU_LOGE("settings: old page not restored either");
            continue;
        }
        h.page = page;
        // Removed: the reference is ours again. Released a tick later, after anything
        // that is still unwinding from the swap.
        postToUi([old] { release(old); });
        CU_LOGI("settings: page swapped (%s): %p -> %p in host %p", why, old, page, h.view);
    }
}

void queueSwap(const char* why)
{
    if (g_hosts.empty() || g_swapQueued) return;
    g_swapQueued = true;
    postToUi([why] { swapPages(why); });
}

void prepareHost()
{
    g_setFrame = reinterpret_cast<SetFrameFn>(sym::get("UView::setFrame"));
    if (!g_setFrame || !sym::get("UView::insertView") || !sym::get("UView::removeView")) {
        CU_LOGW("settings: view insert/remove/setFrame not found - Mods page updates need Settings reopened");
        return;
    }
    g_hl.insertSlot = sym::off("UView.vslot.insertView", g_hl.insertSlot);
    g_hl.removeSlot = sym::off("UView.vslot.removeView", g_hl.removeSlot);
    g_hl.refCount = sym::off("FObject.refCount", g_hl.refCount);
    g_hl.nodeFrame = sym::off("UINode.frame", g_hl.nodeFrame);
    CuControllerClass cls{};
    g_hostCtrl = ctrl::create(cls, product::kId);
    if (!g_hostCtrl) { CU_LOGW("settings: no controller for the page host"); return; }
    g_hostTemplate = std::string(product::kId) + ".SettingsPageHost";
    // The root wraps its first element; a plain view gives the host a natural size equal
    // to the provider page's (600x400), so both stretch alike until the first swap.
    g_hostXml = "<skin>\n<template name=\"" + g_hostTemplate + "\">\n"
                "<view size=\"0,0,600,400\" attach=\"all\"/>\n</template>\n</skin>\n";
    if (!cb::skinAddXml(g_hostXml.c_str())) {
        CU_LOGW("settings: page host template did not merge - Mods page updates need Settings reopened");
        g_hostTemplate.clear();
    }
}

// Named-view factory. First choice: the native page from the UI module. Fallback:
// Cubase's own IPlugView host view (UPlugView::create, what plug-in editors and
// other embedded views use) wrapping the manager canvas.
void* __fastcall pageFactory(void*, void*)
{
    if (style::nativeSettingsPage()) {
        if (void* v = providerView()) return hostPage(v);
        CU_LOGW("settings: native Mods page unavailable (%s) - showing the canvas page",
                g_provider.create ? "provider returned no view" : "UI module not loaded");
    }
    using CreateFn = void* (__fastcall*)(Steinberg::IPlugView*, double scale);
    auto create = sym::fn<CreateFn>("UPlugView::create");
    if (!create || !g_binding) return nullptr;
    auto* canvas = new Canvas(g_binding);
    // On success the view adopts the caller's reference: its constructor wraps the
    // pointer in a non-add-ref IPtr, add-refs it for UPlugView::Impl, then releases
    // the wrapper. Releasing ours as well freed the canvas while Cubase still used it
    // (black page, then crashes wherever the reused memory was touched).
    void* v = create(canvas, 1.0);
    if (!v) {
        CU_LOGE("settings: UPlugView::create failed (platform HWND: %d)", (int)canvas->isPlatformTypeSupported("HWND"));
        canvas->release();                  // not adopted on failure
        return nullptr;
    }
    canvas->setTrace(150);
    uint32_t& flags = at<uint32_t>(v, g_vl.flags);
    flags = (flags & 0xFFFFF0FF) | 0xF00;  // resizable in both directions (UView::setSizeFlags)
    g_tracked.push_back({ v, {} });
    if (!g_stateTicker) g_stateTicker = addTicker(&stateTick);
    CU_LOGI("settings: Mods page view %p created (canvas %p)", v, (void*)canvas);
    return v;
}

} // namespace

void prepare() {}

void start()
{
    uintptr_t ctor = sym::get("SettingsDialogController::ctor");
    uintptr_t plugAttached = sym::get("UPlugView::attached");
    uintptr_t plugRemoved = sym::get("UPlugView::removed");
    uintptr_t plugDtor = sym::get("UPlugView::dtor");
    if (!ctor || !skinext::available() || !sym::get("UPlugView::create") || !plugAttached || !plugRemoved || !plugDtor) {
        CU_LOGW("settings: symbols missing - Mods category disabled");
        return;
    }
    g_vl.flags = sym::off("UView.flags", g_vl.flags);
    g_vl.attachedBit = (uint32_t)sym::off("UView.flag.attached", (int32_t)g_vl.attachedBit);
    g_vl.parent = sym::off("UView.parent", g_vl.parent);
    g_vl.getWindowSlot = sym::off("UView.vslot.getWindow", g_vl.getWindowSlot);
    g_vl.holder = sym::off("UWindow.platformHolder", g_vl.holder);
    g_vl.platformWindow = sym::off("UWindow.platformWindow", g_vl.platformWindow);
    g_vl.impl = sym::off("UPlugView.impl", g_vl.impl);
    g_vl.implPlug = sym::off("UPlugView.Impl.plugView", g_vl.implPlug);
    g_vl.implPlatform = sym::off("UPlugView.Impl.platformView", g_vl.implPlatform);
    g_vl.node = sym::off("UView.node", g_vl.node);
    g_vl.nodeOwner = sym::off("UINode.owner", g_vl.nodeOwner);
    g_vl.nodeChildren = sym::off("UINode.children", g_vl.nodeChildren);

    g_binding = std::make_shared<CanvasBinding>();
    g_binding->owner = "cubays";
    g_binding->title = "Mods";
    g_binding->cls = *manager::canvasClass();
    if (!cb::registerNamedView(kViewName, &pageFactory)) {
        CU_LOGE("settings: registerNamedView failed - Mods category disabled");
        return;
    }
    prepareHost();
    // The page needs the attach fix-up, so those hooks go in before the dialog hook.
    bool h3 = hooks::install(plugAttached, (void*)&hkPlugAttached, (void**)&g_origPlugAttached, "UPlugView::attached");
    bool h4 = h3 && hooks::install(plugRemoved, (void*)&hkPlugRemoved, (void**)&g_origPlugRemoved, "UPlugView::removed");
    bool h5 = h4 && hooks::install(plugDtor, (void*)&hkPlugDtor, (void**)&g_origPlugDtor, "UPlugView::dtor");
    if (h5) {
        if (uintptr_t walk = sym::get("SettingsDialog::walkViews"))
            hooks::install(walk, (void*)&hkWalk, (void**)&g_origWalk, "SettingsDialog::walkViews");
        else
            CU_LOGW("settings: SettingsDialog::walkViews not found - the dialog may crash on the Mods page");
    }
    bool h2 = h5 && hooks::install(ctor, (void*)&hkDialogCtor, (void**)&g_origCtor, "SettingsDialogController::ctor");
    if (!h2) { CU_LOGE("settings: hooks failed - Mods category disabled"); return; }
    // Register the three template redirects last so a fault earlier in start() never leaves half-built redirects.
    if (!registerTemplates()) return;
    CU_LOGI("settings: Mods category installed");
}

void setPageProvider(const std::string& owner, PageCreateFn create, PageSyncFn sync, void* user)
{
    if (!create) { dropPageProvider(owner); return; }
    g_provider = { owner, create, sync, user, nullptr, nullptr };
    CU_LOGI("settings: Mods page provided by %s", owner.c_str());
    queueSwap("UI module loaded");     // an open page shows the new build right away
}

bool refreshPage()
{
    if (g_hosts.empty()) return false;
    queueSwap("mod list changed");
    return true;
}

void dropPageProvider(const std::string& owner)
{
    if (g_provider.owner != owner || !g_provider.create) return;
    g_provider = {};
    CU_LOGI("settings: Mods page provider %s withdrawn", owner.c_str());
}

void setPageFocus(const std::string& owner, PageFocusFn focus, void* user)
{
    if (g_provider.owner != owner) return;
    g_provider.focus = focus;
    g_provider.focusUser = user;
}

bool openAt(const std::string& modId)
{
    // Preferences::Manager::openEditor(Path{ Category: "Mods" }, mode 1): Cubase opens Settings there, or selects the
    // Mods page in the open dialog and brings it up (never a second window). Mode 0 would close a dialog already there.
    using PathFn = void* (__fastcall*)(void* path);
    using SetFn = void* (__fastcall*)(void* path, const wchar_t* const* name);
    using OpenFn = void (__fastcall*)(void* mgr, const void* path, int mode);
    auto mgrPtr = reinterpret_cast<void**>(sym::get("Preferences::gManager"));
    auto ctor = reinterpret_cast<PathFn>(sym::get("Preferences::Path::ctor"));
    auto setCat = reinterpret_cast<SetFn>(sym::get("Preferences::Path::setCategory"));
    auto dtor = reinterpret_cast<PathFn>(sym::get("Preferences::Path::dtor"));
    auto open = reinterpret_cast<OpenFn>(sym::get("Preferences::Manager::openEditor"));
    if (!mgrPtr || !ctor || !setCat || !dtor || !open || g_layoutBad || !g_origCtor || !templatesActive()) {
        CU_LOGW("settings: cannot open Settings at Mods (a symbol is missing or the Mods category is off)");
        return false;
    }
    void* mgr = *mgrPtr;
    if (!mgr) { CU_LOGW("settings: cannot open Settings at Mods (no preference manager yet)"); return false; }
    // openEditor does nothing while no editor is registered (its std::function at Manager+0x118, impl pointer at +0x150).
    if (!*reinterpret_cast<void**>(static_cast<char*>(mgr) + 0x150)) {
        CU_LOGW("settings: cannot open Settings at Mods (Cubase has no Settings editor registered yet)");
        return false;
    }
    static const wchar_t* const kName = kCategoryW;      // the path keeps the pointer: static
    alignas(16) unsigned char path[0x60] = {};          // 0x40 map + 16 bytes the callers zero (+ slack)
    int built = g_dialogsBuilt;
    bool wasOpen = !g_hosts.empty();       // a Mods page in an open dialog
    ctor(path);
    setCat(path, &kName);
    open(mgr, path, 1);
    dtor(path);
    if (g_dialogsBuilt == built && !wasOpen && g_hosts.empty()) {
        // Nothing opened (Cubase refused, or its desktop is not up): no focus is left pending for a later manual open.
        CU_LOGW("settings: Settings did not open at Mods for %s", modId.c_str());
        return false;
    }
    CU_LOGI("settings: %s at Mods for %s", g_dialogsBuilt != built ? "opened" : "brought up", modId.c_str());
    if (g_provider.focus && !modId.empty()) {
        Provider p = g_provider;
        callMod(p.owner, "settings page focus", [&] { p.focus(p.focusUser, modId.c_str()); });
    }
    return true;
}

void syncPage()
{
    if (!g_provider.sync) return;
    Provider p = g_provider;
    callMod(p.owner, "settings page sync", [&] { p.sync(p.user); });
}

void reinject()
{
    if (templatesActive()) {
        bool allLive = true;
        for (int h : g_extHandles)
            if (!skinext::isCoreActive(h)) { allLive = false; break; }
        if (!allLive) {
            CU_LOGE("settings: one or more Mods skin templates failed to re-merge - Mods category disabled");
            unregisterTemplates();
        }
    }
    if (!g_hostXml.empty() && !cb::skinHasTemplate(g_hostTemplate.c_str()) && !cb::skinAddXml(g_hostXml.c_str()))
        CU_LOGW("settings: page host template did not merge again");
}

bool colorSetPageRefreshAvailable()
{
    return sym::trusted() &&
           sym::get("Preferences::gManager") != 0 &&
           sym::get("ColorSetPreferenceController::refresh") != 0 &&
           colorSetCtrlVt() != 0;
}

bool refreshColorSetPage()
{
    if (!onUiThread() || !colorSetPageRefreshAvailable()) return false;
    auto mgrPtr = reinterpret_cast<void**>(sym::get("Preferences::gManager"));
    auto refresh = sym::fn<void(__fastcall*)(void*)>("ColorSetPreferenceController::refresh");
    if (!mgrPtr || !refresh) return false;
    void* mgr = nullptr;
    if (!hooks::safeCopy(mgrPtr, &mgr, sizeof mgr) || !mgr) return false;
    int rootOff = sym::off("Preferences.Manager.root", 0x20);
    int leafOff = sym::off("ColorSetPreferenceController.leafSubobj", 0x28);
    void* ctrl = sehFindColorSetCtrl(mgr, rootOff, leafOff, colorSetCtrlVt());
    if (!ctrl) {
        CU_LOGW("settings: ColorSetPreferenceController not found in preference tree");
        return false;
    }
    return callCore("colorSetPageRefresh", [&] { refresh(ctrl); });
}

} // namespace cucu::settings
