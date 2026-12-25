// Core service "cubays.exp.backdrop" v1 (sdk/include/cubays/service_backdrop.h): the function table, which picture stands
// where, and when it is repainted. Where and how large: service_backdrop_logic.h. Everything that touches Cubase:
// service_backdrop_host.cpp. Nothing is hooked before a mod shows something for the first time.
//
// Three places keep a picture right. A paint draws it where it belongs now. A scroll moved it along with the content: its
// old and its new place are repainted at once. Everything else that moves the corner (zoom, resizing, a zone that opens) is
// found by check(), which also scales the picture: never inside a paint, where scaling would hold Cubase up.
// Neither is a bitmap made inside a paint. A scroll at a fractional scale may need another one: service_backdrop_logic.h, place.
#include <windows.h>
#include <algorithm>
#include <list>
#include <string>
#include <vector>
#include <cubays/service_backdrop.h>
#include "log.h"
#include "runtime.h"
#include "service_abi_logic.h"
#include "service_backdrop_host.h"
#include "service_backdrop_logic.h"
#include "service_image_internal.h"
#include "service_logic.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

namespace cucu::service {

namespace backdrop {
namespace {

constexpr size_t kDescV1 = 32;

struct Backdrop {
    uint64_t id = 0;
    std::string owner;
    CuBackdropDesc desc{};
    image::Box ink;                    // of its picture, once that is ready
    Shape shape;                       // empty: nothing to show (yet)
    bool looked = false;               // the picture has been looked at: ready, failed or gone
};

// One backdrop in one view.
struct Drawn {
    struct Made {
        Layout l;
        BitmapPtr bitmap;
    };
    uint64_t id = 0;
    Corner corner;
    Layout size;                       // what `px` was made for (also when that failed)
    double scale = 0;
    std::vector<uint32_t> px;          // the picture in that size; empty: there is none
    std::vector<Made> bitmaps;         // of px, the last used first
    Settle settle;
    bool stands = false;               // it is on the screen, at `at` (content coordinates), with `opacity`
    Layout at;
    Rect visible;                      // what was visible then
    float opacity = 0;
};

struct Open {
    View view;
    bool shows = false;                // a place for pictures at all
    void* scroll = nullptr;
    double scale = 0;                  // of its last paint; 0: not painted since it is known
    bool asked = false;                // a paint was asked for, to learn the scale
    std::vector<Drawn> drawn;
};

std::vector<Backdrop> g_backdrops;     // in the order they were shown: the last one is in front
std::list<Open> g_open;                // a paint may add one at any time
uint64_t g_lastId = 0;
bool g_hooked = false;
bool g_shown = false;                  // some backdrop has a kind of view
bool g_stopped = false;
bool g_posted = false;                 // a check is on its way
int g_ticker = 0;

struct Stand {                         // what the corner of a view depends on
    Rect visible;
    double x = 0, y = 0, scale = 0;
};
bool standOf(const Open& o, Stand& s)
{
    s.scale = o.scale;
    return o.shows && o.scale > 0 && visibleRect(o.view.p, s.visible) && windowOrigin(o.view.p, s.x, s.y);
}
bool layoutOf(const Open& o, const Stand& s, const Backdrop& b, Drawn& d, Layout& l)
{
    return (b.desc.views & o.view.kind) && place(s.visible, s.x, s.y, s.scale, b.shape, b.desc, d.corner, l);
}

Drawn* find(Open& o, uint64_t id)
{
    for (Drawn& d : o.drawn) if (d.id == id) return &d;
    return nullptr;
}

Open& known(View view)
{
    for (Open& o : g_open) if (o.view.p == view.p) return o;
    Open o;
    o.view = view;
    o.shows = shows(view);
    o.scroll = o.shows ? scrollViewOf(view.p) : nullptr;
    g_open.push_back(std::move(o));
    return g_open.back();
}

void clear(Open& o, Drawn& d)
{
    if (d.stands) invalidate(o.view.p, d.at.rect);
    d.stands = false;
}

// The picture of `b` has been decoded, or never will be.
void look(Backdrop& b)
{
    if (b.looked) return;
    const image::Item* item = imageOf(b.owner, b.desc.image);
    const int state = item ? item->state.load(std::memory_order_acquire) : (int)CU_IMAGE_STATE_FAILED;
    if (state == CU_IMAGE_STATE_LOADING) return;
    b.looked = true;
    if (state != CU_IMAGE_STATE_READY) return;
    b.ink = image::inkBox(item->pic, 0);
    b.shape = shapeOf(item->pic, b.ink);
}

void forget(Drawn& d)
{
    d.size = {};
    d.px.clear();
    d.bitmaps.clear();
}

void rescale(const Backdrop& b, const Layout& l, double scale, Drawn& d)
{
    forget(d);
    d.size = l;
    d.scale = scale;
    const image::Item* item = imageOf(b.owner, b.desc.image);
    if (!item) return;
    d.px.resize((size_t)l.iw * l.ih);
    if (!image::scaleBox(item->pic, 0, b.ink, d.px.data(), (uint32_t)l.iw, (uint32_t)l.ih)) d.px.clear();
}

bool fits(const Drawn& d, const Layout& l, double scale) { return d.scale == scale && d.size.sameSize(l); }

// Puts the bitmap of `l` first, makes it when there is none: not inside a paint. False: there is no picture.
bool prepare(Drawn& d, const Layout& l)
{
    if (d.px.empty()) return false;
    auto it = std::find_if(d.bitmaps.begin(), d.bitmaps.end(), [&](const Drawn::Made& m) { return m.l.samePads(l); });
    if (it == d.bitmaps.end()) {
        BitmapPtr made = makeBitmap(d.px.data(), l, d.scale);
        if (!made) {                                 // not tried again in this size
            d.px.clear();
            d.bitmaps.clear();
            return false;
        }
        if (d.bitmaps.size() >= bitmapsKept(l, d.scale)) d.bitmaps.pop_back();
        it = d.bitmaps.insert(d.bitmaps.end(), { l, std::move(made) });
    }
    std::rotate(d.bitmaps.begin(), it, it + 1);
    return true;
}

bool standsAt(const Drawn& d, const Layout& l) { return d.stands && d.at.rect == l.rect && d.at.samePads(l); }

void check()
{
    if (!g_shown || broken()) return;
    for (Backdrop& b : g_backdrops) look(b);
    const uint64_t now = GetTickCount64();
    for (Open& o : g_open) {
        if (!o.shows) continue;
        if (o.scale <= 0 && !o.asked) {
            Rect v;
            if (!visibleRect(o.view.p, v)) continue;
            invalidate(o.view.p, { v.l, v.t, v.l + 1, v.t + 1 });
            o.asked = true;
        }
        Stand s;
        const bool on = standOf(o, s);
        for (const Backdrop& b : g_backdrops) {
            Drawn* d = find(o, b.id);
            if (!on) {
                if (d) clear(o, *d);
                continue;
            }
            if (!d) { o.drawn.emplace_back(); d = &o.drawn.back(); d->id = b.id; }
            Layout l;
            if (!layoutOf(o, s, b, *d, l)) { clear(o, *d); continue; }
            bool fresh = false;
            if (!fits(*d, l, s.scale) && d->settle.due(l.iw, l.ih, !d->bitmaps.empty(), now)) {
                rescale(b, l, s.scale, *d);
                fresh = true;
            }
            if (fits(*d, l, s.scale) ? !prepare(*d, l) : d->bitmaps.empty()) { clear(o, *d); continue; }
            d->visible = s.visible;
            if (!fresh && standsAt(*d, l) && d->opacity == b.desc.opacity) continue;
            if (!(d->at.rect == l.rect)) clear(o, *d);
            invalidate(o.view.p, l.rect);
            d->at = l;
            d->opacity = b.desc.opacity;
            d->stands = true;
        }
    }
}

void checkSoon()
{
    if (g_posted) return;
    g_posted = true;
    postToUi([] { g_posted = false; check(); });
}

// --- from the hooks -----------------------------------------------------------------------------------------------------

void gridPainted(View view, void* port, const Rect& dirty)
{
    if (g_stopped || broken() || !onUiThread()) return;
    Open& o = known(view);
    if (!g_shown || !o.shows) return;
    const double scale = portScale(port);
    if (scale <= 0) return;
    bool moved = scale != o.scale;
    o.scale = scale;
    Stand s;
    if (standOf(o, s))
        for (const Backdrop& b : g_backdrops) {
            Drawn* d = find(o, b.id);
            if (!d) { moved = true; continue; }
            Layout l;
            if (!layoutOf(o, s, b, *d, l)) continue;
            if (!standsAt(*d, l)) moved = true;
            if (d->bitmaps.empty() || meet(l.rect, dirty).empty()) continue;
            auto it = std::find_if(d->bitmaps.begin(), d->bitmaps.end(), [&](const Drawn::Made& m) { return m.l.samePads(l); });
            draw(port, *(it != d->bitmaps.end() ? *it : d->bitmaps.front()).bitmap, l.rect, b.desc.opacity);
        }
    if (moved) checkSoon();
}

void scrolled(void* scrollView)
{
    if (!g_shown || broken() || !onUiThread()) return;
    for (Open& o : g_open) {
        Stand s;
        if (o.scroll != scrollView || !standOf(o, s)) continue;
        for (const Backdrop& b : g_backdrops) {
            Drawn* d = find(o, b.id);
            Layout l;
            if (!d || !d->stands || !layoutOf(o, s, b, *d, l)) continue;
            const Rect was = d->visible;
            d->visible = s.visible;
            if (standsAt(*d, l)) continue;
            if (fits(*d, l, s.scale) && !prepare(*d, l)) { clear(o, *d); continue; }
            Rect out[2];
            const int n = repaintAfterScroll(d->at.rect, l.rect, wider(s.visible), s.visible.l - was.l, s.visible.t - was.t, out);
            for (int i = 0; i < n; ++i) invalidate(o.view.p, out[i]);
            d->at = l;
        }
    }
}

void viewGone(void* view)
{
    std::erase_if(g_open, [view](const Open& o) { return o.view.p == view; });
}

// --- the backdrops ------------------------------------------------------------------------------------------------------

// After every change of g_backdrops. False: nothing can be shown in this session.
bool refresh()
{
    bool shown = false;
    for (const Backdrop& b : g_backdrops) shown |= b.desc.views != 0;
    if (shown && !g_hooked) {
        if (broken() || !installHooks({ gridPainted, scrolled, viewGone })) return false;
        g_hooked = true;
        for (const View& v : openViews()) known(v);      // from here on a view is known by its first paint
        CU_LOGI("cubays.exp.backdrop: in use, %zu view%s open", g_open.size(), g_open.size() == 1 ? "" : "s");
    }
    g_shown = shown;
    if (shown) {
        if (!g_ticker) g_ticker = addTicker(check, "backdrop");
        checkSoon();
    } else {
        for (Open& o : g_open) for (Drawn& d : o.drawn) clear(o, d);
        if (g_ticker) removeTicker(g_ticker);
        g_ticker = 0;
    }
    return !broken();
}

void drop(uint64_t id)
{
    for (Open& o : g_open) {
        if (Drawn* d = find(o, id)) clear(o, *d);
        std::erase_if(o.drawn, [id](const Drawn& d) { return d.id == id; });
    }
    std::erase_if(g_backdrops, [id](const Backdrop& b) { return b.id == id; });
}

void repicture(Backdrop& b)
{
    b.looked = false;
    b.ink = {};
    b.shape = {};
    for (Open& o : g_open)
        if (Drawn* d = find(o, b.id)) forget(*d);
}

// The mod and its desc, checked; CU_BACKDROP_OK with `id` and `d` filled.
int take(const CuHost* self, const CuBackdropDesc* desc, std::string& id, CuBackdropDesc& d)
{
    if (!onUiThread()) return CU_BACKDROP_THREAD;
    if (!abi::copyIn(desc, kDescV1, d) || !descOk(d)) return CU_BACKDROP_BAD_ARG;
    if (!liveHostId(self, id)) return CU_BACKDROP_STALE;
    if (g_stopped || broken()) return CU_BACKDROP_UNAVAILABLE;
    return imageOf(id, d.image) ? CU_BACKDROP_OK : CU_BACKDROP_STALE;
}

Backdrop* findOf(const std::string& owner, uint64_t id)
{
    for (Backdrop& b : g_backdrops) if (b.id == id && b.owner == owner) return &b;
    return nullptr;
}

int svcShow(const CuHost* self, const CuBackdropDesc* desc, CuBackdrop* out)
{
    if (out) *out = 0;
    if (!out) return CU_BACKDROP_BAD_ARG;
    std::string id;
    CuBackdropDesc d{};
    if (const int rc = take(self, desc, id, d)) return rc;
    if (std::count_if(g_backdrops.begin(), g_backdrops.end(), [&](const Backdrop& b) { return b.owner == id; }) >= CU_BACKDROP_MAX)
        return CU_BACKDROP_LIMIT;
    Backdrop b;
    b.id = ++g_lastId;
    b.owner = id;
    b.desc = d;
    g_backdrops.push_back(b);
    if (!refresh()) {
        drop(b.id);
        refresh();
        return CU_BACKDROP_UNAVAILABLE;
    }
    *out = b.id;
    return CU_BACKDROP_OK;
}

int svcUpdate(const CuHost* self, CuBackdrop backdrop, const CuBackdropDesc* desc)
{
    std::string id;
    CuBackdropDesc d{};
    if (const int rc = take(self, desc, id, d)) return rc;
    Backdrop* b = findOf(id, backdrop);
    if (!b) return CU_BACKDROP_STALE;
    const bool other = b->desc.image != d.image;
    b->desc = d;
    if (other) repicture(*b);
    return refresh() ? CU_BACKDROP_OK : CU_BACKDROP_UNAVAILABLE;
}

int svcRemove(const CuHost* self, CuBackdrop backdrop)
{
    if (!onUiThread()) return CU_BACKDROP_THREAD;
    std::string id;
    if (!liveHostId(self, id) || !findOf(id, backdrop)) return CU_BACKDROP_STALE;
    drop(backdrop);
    refresh();
    return CU_BACKDROP_OK;
}

const CuBackdropApi kTable = {
    CU_BACKDROP_API_VERSION, (uint32_t)sizeof(CuBackdropApi), 0, 0,
    svcShow,
    svcUpdate,
    svcRemove,
};

const void* init(std::string& why) { return resolveHost(why) ? &kTable : nullptr; }

void modGone(const std::string& modId, bool)
{
    std::vector<uint64_t> ids;
    for (const Backdrop& b : g_backdrops) if (b.owner == modId) ids.push_back(b.id);
    for (uint64_t id : ids) drop(id);
    if (!ids.empty()) refresh();
}

// Cubase quits: its windows go next, with nothing of ours in them.
void stop()
{
    while (!g_backdrops.empty()) drop(g_backdrops.back().id);
    refresh();
    g_stopped = true;
    g_open.clear();
}

} // namespace
} // namespace backdrop

void imageGone(uint64_t id)
{
    for (backdrop::Backdrop& b : backdrop::g_backdrops)
        if (b.desc.image == id) backdrop::repicture(b);
}

extern const Desc kBackdropService = {
    CU_SVC_BACKDROP_NAME, CU_BACKDROP_API_VERSION, true, backdrop::init, backdrop::modGone, backdrop::stop, nullptr, nullptr,
};

} // namespace cucu::service
