// Live-swappable page hosts (see pagehost.h). Moved out of settings.cpp so the Mods zone tab can use them too.
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>
#include "controller.h"
#include "cubase.h"
#include "log.h"
#include "pagehost.h"
#include "product.h"
#include "runtime.h"
#include "symbols.h"
#include "watchdog.h"

namespace cucu::pagehost {

namespace {

// Reference rules (UView is an FObject: addRef vslot 1, release vslot 2, count at +8):
//   created view = 1 reference, ours; insertView adopts it (the parent's destructor
//   releases its children); removeView hands it back, so we release a removed page.
//   The host: Cubase (the Settings dialog, a zone) adopts the creation reference, we add one, so a count of 1
//   means Cubase let go and the host is only ours to release. A zone host never outlives its provider's
//   registration (dropAll); the creator Cubase keeps for it listens to the view until zonetab.cpp detaches it.
struct Layout {
    int flags = 0x28, parent = 0x20, node = 0x30, nodeChildren = 0x198;               // UView / UINode (same on 16.0.5 and 16.0.10.208)
    int insertSlot = 70, removeSlot = 71, refCount = 0x08, nodeFrame = 0x200;
};
Layout g_l;
using SetFrameFn = void(__fastcall*)(void*, const int32_t*, bool);
SetFrameFn g_setFrame = nullptr;
bool g_prepared = false;
std::string g_hostTemplate;                // empty: no live swap, pages go to Cubase directly
std::string g_hostXml;
CuController g_hostCtrl = nullptr;

struct Host { void* view; void* page; };
std::vector<Host> g_hosts[kSurfaces];
bool g_swapQueued[kSurfaces]{};
SourceFn g_source[kSurfaces]{};
const char* const kName[kSurfaces] = { "Settings", "zone tab" };

template <class T> T& at(void* p, int off) { return *reinterpret_cast<T*>(static_cast<char*>(p) + off); }

template <class R, class... A> R vslot(void* obj, int slot, A... a)
{
    return reinterpret_cast<R(__fastcall*)(void*, A...)>((*reinterpret_cast<void***>(obj))[slot])(obj, a...);
}
int32_t refs(void* o) { return at<int32_t>(o, g_l.refCount); }
void addRef(void* o) { vslot<uint32_t>(o, 1); }
void release(void* o) { vslot<uint32_t>(o, 2); }

bool validSurface(int s) { return s >= 0 && s < kSurfaces; }

void setResizable(void* v)
{
    // Built outside a layout: it has to be told to stretch with its parent, or it keeps
    // the template's natural size (a short strip).
    uint32_t& flags = at<uint32_t>(v, g_l.flags);
    flags = (flags & 0xFFFFF0FF) | 0xF00;
}

size_t childCount(void* view)
{
    void* node = at<void*>(view, g_l.node);
    return node ? at<size_t>(node, g_l.nodeChildren + 8) / sizeof(void*) : 0;
}

int logException(EXCEPTION_POINTERS* ep, const char* what)
{
    CU_LOGE("page host: exception %08lx at %s inside %s", ep->ExceptionRecord->ExceptionCode,
            watchdog::describe(ep->ExceptionRecord->ExceptionAddress).c_str(), what);
    return EXCEPTION_CONTINUE_SEARCH;     // only log; Cubase's own handlers decide
}

// Plain frames behind SEH (no C++ objects): Cubase's own code on our view tree.
bool sehInsert(void* host, void* page)
{
    __try {
        void* node = at<void*>(host, g_l.node);
        const int32_t* f = reinterpret_cast<const int32_t*>(static_cast<char*>(node) + g_l.nodeFrame);
        int32_t fill[4] = { 0, 0, f[2] - f[0], f[3] - f[1] };     // the host's whole area
        if (!vslot<bool>(host, g_l.insertSlot, (int)childCount(host), page)) return false;
        g_setFrame(page, fill, true);
        return true;
    } __except (logException(GetExceptionInformation(), "page insert")) { return false; }
}

bool sehRemove(void* host, void* page)
{
    __try { return vslot<bool>(host, g_l.removeSlot, page); }
    __except (logException(GetExceptionInformation(), "page remove")) { return false; }
}

void pruneSurface(int s)
{
    auto& hosts = g_hosts[s];
    for (size_t i = 0; i < hosts.size();) {
        if (refs(hosts[i].view) > 1) { ++i; continue; }
        void* view = hosts[i].view;
        hosts.erase(hosts.begin() + i);        // off the list before the release: one that faults is never retried
        CU_LOGI("page host %p released (%s let it go)", view, kName[s]);
        release(view);
    }
}

void swapSurface(int s, const char* why)
{
    g_swapQueued[s] = false;
    pruneSurface(s);
    for (auto& h : g_hosts[s]) {
        void* page = g_source[s] ? g_source[s](s) : nullptr;
        if (!page) { CU_LOGW("page host: no new %s page (%s) - keeping the shown one", kName[s], why); return; }
        setResizable(page);
        void* old = h.page;
        if (at<void*>(old, g_l.parent) != h.view || !sehRemove(h.view, old)) {
            CU_LOGE("page host %p no longer holds page %p - not swapped", h.view, old);
            release(page);
            continue;
        }
        if (!sehInsert(h.view, page)) {
            // Put the old one back rather than leave the page empty.
            CU_LOGE("page host %p refused the new page - old page restored", h.view);
            release(page);
            if (!sehInsert(h.view, old)) CU_LOGE("page host: old page not restored either");
            continue;
        }
        h.page = page;
        // Removed: the reference is ours again. Released a tick later, after anything
        // that is still unwinding from the swap.
        postToUi([old] { release(old); });
        CU_LOGI("%s page swapped (%s): %p -> %p in host %p", kName[s], why, old, page, h.view);
    }
}

} // namespace

void setSource(int surface, SourceFn fn)
{
    if (validSurface(surface)) g_source[surface] = fn;
}

void prepare()
{
    if (g_prepared) return;
    g_prepared = true;
    g_l.flags = sym::off("UView.flags", g_l.flags);
    g_l.parent = sym::off("UView.parent", g_l.parent);
    g_l.node = sym::off("UView.node", g_l.node);
    g_l.nodeChildren = sym::off("UINode.children", g_l.nodeChildren);
    g_setFrame = reinterpret_cast<SetFrameFn>(sym::get("UView::setFrame"));
    if (!g_setFrame || !sym::get("UView::insertView") || !sym::get("UView::removeView")) {
        CU_LOGW("page host: view insert/remove/setFrame not found - Mods pages update only when reopened");
        return;
    }
    g_l.insertSlot = sym::off("UView.vslot.insertView", g_l.insertSlot);
    g_l.removeSlot = sym::off("UView.vslot.removeView", g_l.removeSlot);
    g_l.refCount = sym::off("FObject.refCount", g_l.refCount);
    g_l.nodeFrame = sym::off("UINode.frame", g_l.nodeFrame);
    CuControllerClass cls{};
    g_hostCtrl = ctrl::create(cls, product::kId);
    if (!g_hostCtrl) { CU_LOGW("page host: no controller"); return; }
    g_hostTemplate = std::string(product::kId) + ".SettingsPageHost";
    // The root wraps its first element; a plain view gives the host a natural size equal
    // to the provider page's (600x400), so both stretch alike until the first swap.
    g_hostXml = "<skin>\n<template name=\"" + g_hostTemplate + "\">\n"
                "<view size=\"0,0,600,400\" attach=\"all\"/>\n</template>\n</skin>\n";
    if (!cb::skinAddXml(g_hostXml.c_str())) {
        CU_LOGW("page host: template did not merge - Mods pages update only when reopened");
        g_hostTemplate.clear();
    }
}

void reinject()
{
    if (!g_hostXml.empty() && !cb::skinHasTemplate(g_hostTemplate.c_str()) && !cb::skinAddXml(g_hostXml.c_str()))
        CU_LOGW("page host: template did not merge again");
}

void* wrap(int surface, void* page)
{
    if (!page) return nullptr;
    prepare();
    setResizable(page);
    if (!validSurface(surface) || g_hostTemplate.empty()) return page;
    pruneSurface(surface);
    if (!cb::skinHasTemplate(g_hostTemplate.c_str()) && !cb::skinAddXml(g_hostXml.c_str())) {
        CU_LOGW("page host: template missing - the %s page cannot be swapped while shown", kName[surface]);
        return page;
    }
    void* host = cb::skinCreateView(g_hostTemplate.c_str(), cb::controllerIController(ctrl::native(g_hostCtrl)));
    if (!host) {
        CU_LOGW("page host: not built - the %s page cannot be swapped while shown", kName[surface]);
        return page;
    }
    setResizable(host);
    int32_t before = refs(page);
    if (!sehInsert(host, page)) {
        CU_LOGE("page host %p refused the page", host);
        release(host);
        return page;
    }
    addRef(host);
    g_hosts[surface].push_back({ host, page });
    CU_LOGI("%s page host %p holds page %p (refs page %d -> %d, host %d)", kName[surface], host, page, before,
            refs(page), refs(host));
    return host;
}

bool swapAll(int surface, const char* why)
{
    if (!validSurface(surface) || g_hosts[surface].empty()) return false;
    if (g_swapQueued[surface]) return true;
    g_swapQueued[surface] = true;
    postToUi([surface, why] { swapSurface(surface, why); });
    return true;
}

void prune()
{
    for (int s = 0; s < kSurfaces; ++s) pruneSurface(s);
}

void dropAll(int surface)
{
    if (!validSurface(surface)) return;
    std::vector<Host> hosts;
    hosts.swap(g_hosts[surface]);              // off the list first: nothing re-entering finds it half emptied
    for (const Host& h : hosts) {
        CU_LOGI("page host %p released (%s provider unregistering)", h.view, kName[surface]);
        release(h.view);
    }
}

bool held(int surface, void* view)
{
    if (!validSurface(surface)) return false;
    for (const Host& h : g_hosts[surface])
        if (h.view == view) return true;
    return false;
}

bool live(int surface)
{
    if (!validSurface(surface)) return false;
    pruneSurface(surface);
    return !g_hosts[surface].empty();
}

} // namespace cucu::pagehost
