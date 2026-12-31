// The Cubase side of cubays.exp.backdrop. Every view paints in this order: background and grid (vslot 160), events, what
// moves over them; so a picture painted right after the grid lies behind the events. The scroll view moves the finished
// pixels and has only the new strip painted, hence the hook on it. Measured on 16.0.10.208.
#include <windows.h>
#include <cmath>
#include <cstring>
#include "cubase.h"
#include "hooks.h"
#include "log.h"
#include "runtime.h"
#include "service_backdrop_host.h"
#include "service_checks.h"
#include "symbols.h"

namespace cucu::service::backdrop {

namespace {

struct Offsets {
    int32_t grid, dtor, midiGrid, midiDtor, scroll, width, height;                        // checked against the function behind them
    int32_t overview, parent, node, children, owner, idevice, bitmapSize;
    int32_t create, release, lock, accRelease, accFormat, accRow;
} O;

#define ARRANGE ".?AVPTrackViewList@Steinberg@@"
#define KEYS    ".?AVPKeyEditViewer@Steinberg@@"
constexpr SlotNeed<Offsets> kNeeds[] = {
    { &Offsets::grid,     "PTrackViewList.vslot.drawGrid", ARRANGE, 0, "PTrackViewList::drawGrid" },
    { &Offsets::dtor,     "PTrackViewList.vslot.dtor",     ARRANGE, 0, "PTrackViewList::dtor" },
    { &Offsets::midiGrid, "PMidiViewer.vslot.drawGrid",    KEYS,    0, "PMidiViewer::drawGrid" },
    { &Offsets::midiDtor, "PMidiViewer.vslot.dtor",        KEYS,    0, "PKeyEditViewer::dtor" },
    { &Offsets::scroll,   "UScrollView.vslot.update",      ".?AVUScrollView@Steinberg@@", 0, "UScrollView::update" },
};
constexpr struct { const char* name; int32_t Offsets::*to; } kFields[] = {
    { "PTrackViewList.isOverview", &Offsets::overview }, { "UView.parent", &Offsets::parent }, { "UView.node", &Offsets::node },
    { "UINode.children", &Offsets::children }, { "UINode.owner", &Offsets::owner }, { "PortDevice.idevice", &Offsets::idevice },
    { "GTK::Bitmap.size", &Offsets::bitmapSize }, { "GTK::Bitmap.vslot.width", &Offsets::width },
    { "GTK::Bitmap.vslot.height", &Offsets::height }, { "IBitmapFactory.vslot.create", &Offsets::create },
    { "IBitmap.vslot.release", &Offsets::release }, { "IBitmap.vslot.lock", &Offsets::lock },
    { "IBitmapAccess.vslot.release", &Offsets::accRelease }, { "IBitmapAccess.vslot.format", &Offsets::accFormat },
    { "IBitmapAccess.vslot.row", &Offsets::accRow },
};

struct Functions {
    void* (*findScrollView)(void* view, uint32_t levels);
    bool (*getVisibleRect)(void* view, Rect* out);
    double* (*toWindow)(void* view, double* point);
    void (*invalidRect)(void* view, const Rect* r);
    double (*getScale)(void* device);
    void (*alphaBlend)(void* device, void* bitmap, const Rect* src, const Rect* dst, uint8_t alpha);
    void* (*factory)();
    void* (*wrap)(void* memory, void* ibitmap, double scale);
    void (*unwrap)(void* bitmap);
    void* (*findWindow)(void* desktop, void* filter);
} F;

void* g_arrange = nullptr;             // the vtables: exactly these classes, four editors share the grid function
void* g_keys = nullptr;
Handlers g_on{};
bool g_broken = false;

// `f` with a guard; no object with a destructor in its frame.
template <class T> bool guarded(T f)
{
    if (g_broken) return false;
    if (runGuarded([](void* p) { (*static_cast<T*>(p))(); }, &f)) return true;
    g_broken = true;
    CU_LOGE("cubays.exp.backdrop: a call into Cubase faulted; no pictures behind the events for the rest of this session");
    return false;
}

uint32_t kindOf(void* view)
{
    void* vt = *static_cast<void**>(view);
    return vt == g_arrange ? CU_BACKDROP_ARRANGE : vt == g_keys ? CU_BACKDROP_KEY_EDITOR : 0;
}

// --- hooks --------------------------------------------------------------------------------------------------------------

uint64_t (*g_arrangeGrid)(void*, void*, const Rect*) = nullptr;
uint64_t (*g_midiGrid)(void*, void*, const Rect*) = nullptr;
void (*g_scroll)(void*, void*, int32_t) = nullptr;
void* (*g_arrangeDtor)(void*, uint64_t) = nullptr;
void* (*g_keysDtor)(void*, uint64_t) = nullptr;

uint64_t hkArrangeGrid(void* view, void* port, const Rect* dirty)
{
    const uint64_t r = g_arrangeGrid(view, port, dirty);
    if (const uint32_t kind = kindOf(view)) g_on.gridPainted({ view, kind }, port, *dirty);
    return r;
}
uint64_t hkMidiGrid(void* view, void* port, const Rect* dirty)
{
    const uint64_t r = g_midiGrid(view, port, dirty);
    if (const uint32_t kind = kindOf(view)) g_on.gridPainted({ view, kind }, port, *dirty);
    return r;
}
void hkScroll(void* scrollView, void* sender, int32_t msg)
{
    g_scroll(scrollView, sender, msg);
    if (msg == 1) g_on.scrolled(scrollView);
}
void* hkArrangeDtor(void* view, uint64_t flags) { g_on.viewGone(view); return g_arrangeDtor(view, flags); }
void* hkKeysDtor(void* view, uint64_t flags) { g_on.viewGone(view); return g_keysDtor(view, flags); }

// --- views --------------------------------------------------------------------------------------------------------------

template <class T> bool peek(void* p, int32_t off, T& out)
{
    return p && hooks::safeCopy(static_cast<const char*>(p) + off, &out, sizeof out);
}

void collect(void* node, int depth, std::vector<View>& out)
{
    void* owner = nullptr;
    void* vt = nullptr;
    void* data = nullptr;
    size_t bytes = 0;
    if (!node || depth > 100) return;
    if (peek(node, O.owner, owner) && peek(owner, 0, vt) && (vt == g_arrange || vt == g_keys)) {
        out.push_back({ owner, kindOf(owner) });
        return;
    }
    if (!peek(node, O.children, data) || !peek(node, O.children + 8, bytes) || !data || bytes > (64u << 10)) return;
    std::vector<void*> kids(bytes / sizeof(void*));
    if (kids.empty() || !hooks::safeCopy(data, kids.data(), kids.size() * sizeof(void*))) return;
    for (void* kid : kids) collect(kid, depth + 1, out);
}

} // namespace

bool resolveHost(std::string& why)
{
    if (!resolveSlots(O, kNeeds, why)) return false;
    for (const auto& f : kFields) if (!requireOff(f.name, O.*f.to, why)) return false;
    const struct { const char* name; void* to; } needs[] = {
        { "UView::findScrollView", &F.findScrollView }, { "UView::getVisibleRect", &F.getVisibleRect }, { "UView::toWindow", &F.toWindow },
        { "UView::invalidRect", &F.invalidRect }, { "PortDevice::getScale", &F.getScale }, { "PortDevice::alphaBlend", &F.alphaBlend },
        { "GTK::bitmapFactory", &F.factory }, { "GTK::Bitmap::ctor", &F.wrap }, { "GTK::Bitmap::dtor", &F.unwrap },
        { "UDesktop::findWindow", &F.findWindow },
    };
    for (const auto& n : needs) {
        const uintptr_t at = sym::get(n.name);
        if (!at) { why = std::string("missing symbol ") + n.name; return false; }
        std::memcpy(n.to, &at, sizeof at);
    }
    if (!sym::get("gDesktop")) { why = "missing symbol gDesktop"; return false; }
    const std::vector<uintptr_t> vts = hooks::vtablesOf({ std::string(ARRANGE), std::string(KEYS) });
    g_arrange = reinterpret_cast<void*>(vts[0]);
    g_keys = reinterpret_cast<void*>(vts[1]);
    return true;
}
#undef ARRANGE
#undef KEYS

bool installHooks(const Handlers& h)
{
    g_on = h;
    const hooks::HookSpec specs[] = {
        { sym::get("PTrackViewList::drawGrid"), reinterpret_cast<void*>(&hkArrangeGrid), reinterpret_cast<void**>(&g_arrangeGrid), "PTrackViewList::drawGrid" },
        { sym::get("PMidiViewer::drawGrid"), reinterpret_cast<void*>(&hkMidiGrid), reinterpret_cast<void**>(&g_midiGrid), "PMidiViewer::drawGrid" },
        { sym::get("UScrollView::update"), reinterpret_cast<void*>(&hkScroll), reinterpret_cast<void**>(&g_scroll), "UScrollView::update" },
        { sym::get("PTrackViewList::dtor"), reinterpret_cast<void*>(&hkArrangeDtor), reinterpret_cast<void**>(&g_arrangeDtor), "PTrackViewList::dtor" },
        { sym::get("PKeyEditViewer::dtor"), reinterpret_cast<void*>(&hkKeysDtor), reinterpret_cast<void**>(&g_keysDtor), "PKeyEditViewer::dtor" },
    };
    if (hooks::installCoreBatch(specs, std::size(specs), CU_SVC_BACKDROP_NAME, /*keepOnExit=*/false)) return true;
    g_broken = true;
    CU_LOGE("cubays.exp.backdrop: the hooks could not be installed; no pictures behind the events in this session");
    return false;
}

bool broken() { return g_broken; }

std::vector<View> openViews()
{
    // UDesktop::findWindow's filter: it is asked for each window and never deleted (as in popupOpen, service_checks.h).
    struct Filter {
        virtual void* deleting(unsigned) { return this; }
        virtual bool accepts(void* window) { if (n < std::size(windows)) windows[n++] = window; return false; }
        void* windows[256];
        size_t n = 0;
    } filter;
    void** desktop = reinterpret_cast<void**>(sym::get("gDesktop"));
    void* desk = desktop ? *desktop : nullptr;
    std::vector<View> views;
    if (!desk || !guarded([desk, f = &filter] { F.findWindow(desk, f); })) return views;
    for (size_t i = 0; i < filter.n; ++i) {
        void* node = nullptr;
        if (cb::isTypeOfCached(filter.windows[i], "UView") && peek(filter.windows[i], O.node, node)) collect(node, 0, views);
    }
    return views;
}

bool shows(View view)
{
    if (view.kind == CU_BACKDROP_ARRANGE) {
        uint8_t overview = 1;
        return peek(view.p, O.overview, overview) && !overview;
    }
    void* p = nullptr;
    void* vt = nullptr;
    if (!peek(view.p, O.parent, p)) return false;
    for (int i = 0; p && i < 100; ++i) {
        if (!peek(p, 0, vt) || vt == g_arrange) return false;      // the In-Place Editor
        if (!peek(p, O.parent, p)) return false;
    }
    return true;
}

void* scrollViewOf(void* view)
{
    constexpr uint32_t kLevels = 3;    // as Cubase asks for it
    void* found = nullptr;
    guarded([&] { found = F.findScrollView(view, kLevels); });
    return found;
}

bool visibleRect(void* view, Rect& out)
{
    bool any = false;
    return guarded([&] { any = F.getVisibleRect(view, &out); }) && any && !out.empty();
}

bool windowOrigin(void* view, double& x, double& y)
{
    double p[2] = {};
    if (!guarded([&] { F.toWindow(view, p); }) || !std::isfinite(p[0]) || !std::isfinite(p[1])) return false;
    x = p[0];
    y = p[1];
    return true;
}

void invalidate(void* view, const Rect& r)
{
    if (!r.empty()) guarded([&] { F.invalidRect(view, &r); });
}

// --- pictures -----------------------------------------------------------------------------------------------------------

double portScale(void* port)
{
    double s = 0;
    guarded([&] { s = F.getScale(static_cast<char*>(port) + O.idevice); });
    return s >= 0.5 && s <= 8 ? s : 0;
}

struct Bitmap {
    std::unique_ptr<std::max_align_t[]> object;      // GTK::Bitmap, made in place
    void* ibitmap = nullptr;                         // our reference
    Rect whole;                                      // logical, as Cubase counts it: rounded up, at 115 % it can be one more
    Rect made;                                       // than the layout has
};

BitmapPtr makeBitmap(const uint32_t* px, const Layout& l, double scale)
{
    const int32_t w = l.bw, h = l.bh, left = l.bw - l.right - l.iw, top = l.bh - l.bottom - l.ih;
    constexpr int32_t kToWrite = 3, kPremultipliedBgra = 3;
    BitmapPtr b(new Bitmap);
    b->object = std::make_unique<std::max_align_t[]>((size_t)O.bitmapSize / sizeof(std::max_align_t) + 1);
    void* object = b->object.get();
    void* made = nullptr;
    const char* failed = nullptr;
    Rect whole;
    const bool ran = guarded([&] {
        void* factory = F.factory();
        const double size[2] = { (double)w, (double)h };
        if (factory) made = cb::vcall<void*>(factory, O.create, &size[0]);
        void* bits = made ? cb::vcall<void*>(made, O.lock, kToWrite) : nullptr;
        if (!bits) { failed = !factory ? "no bitmap factory" : !made ? "no bitmap" : "no access to the bitmap"; return; }
        if (cb::vcall<int32_t>(bits, O.accFormat) != kPremultipliedBgra) failed = "another pixel format";
        const char* before = nullptr;
        for (int32_t y = 0; !failed && y < h; ++y) {
            char* row = cb::vcall<char*>(bits, O.accRow, (uint32_t)y);
            if (!row || (before && std::abs(row - before) < (ptrdiff_t)w * 4)) { failed = "no rows"; break; }
            before = row;
            std::memset(row, 0, (size_t)w * 4);
            if (y >= top && y < top + l.ih) std::memcpy(row + (size_t)left * 4, px + (size_t)(y - top) * l.iw, (size_t)l.iw * 4);
        }
        cb::vcall<void>(bits, O.accRelease);
        if (failed) return;
        F.wrap(object, made, scale);
        whole = { 0, 0, cb::vcall<int32_t>(object, O.width), cb::vcall<int32_t>(object, O.height) };
    });
    if (!ran) return nullptr;                        // whatever it left behind stays: Cubase's own state is not known
    if (failed) {
        CU_LOGW("cubays.exp.backdrop: %d x %d pixels: %s", w, h, failed);
        if (made) guarded([&] { cb::vcall<void>(made, O.release); });
        return nullptr;
    }
    b->ibitmap = made;
    b->whole = whole;
    b->made = { 0, 0, l.rect.w(), l.rect.h() };
    return b;
}

void FreeBitmap::operator()(Bitmap* b) const
{
    if (b->ibitmap && !guarded([&] {
            F.unwrap(b->object.get());
            cb::vcall<void>(b->ibitmap, O.release);
        })) b->object.release();
    delete b;
}

void draw(void* port, const Bitmap& b, const Rect& dst, float opacity)
{
    const uint8_t alpha = (uint8_t)std::lround(opacity * 255);
    // Source and target of one size: every pixel as it is. Otherwise Cubase stretches, and only the whole bitmap.
    const Rect* src = dst.w() == b.made.w() && dst.h() == b.made.h() ? &b.made : &b.whole;
    if (alpha) guarded([&] { F.alphaBlend(static_cast<char*>(port) + O.idevice, b.object.get(), src, &dst, alpha); });
}

} // namespace cucu::service::backdrop
