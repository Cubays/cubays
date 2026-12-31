// Offline selftest of the core service cubays.exp.backdrop as a whole (service_backdrop.cpp) on a view that is not Cubase's:
// what is on the screen after a scroll, an update and a removal. No Cubase. Exit code 0 = all passed.
#include <windows.h>
#include <cstdio>
#include <functional>
#include <set>
#include "log.h"
#include "runtime.h"
#include "service_abi_logic.h"
#include "service_backdrop_host.h"
#include "service_image_internal.h"
#include "service_logic.h"

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// --- the core around the service ----------------------------------------------------------------------------------------
namespace {
std::vector<std::function<void()>> g_posted;
std::function<void()> g_tick;
cucu::image::Item g_item;
void run()
{
    for (auto posted = std::exchange(g_posted, {}); !posted.empty(); posted = std::exchange(g_posted, {}))
        for (auto& f : posted) f();
}
} // namespace

namespace cucu {
bool liveHostId(const CuHost*, std::string& id) { id = "mod"; return true; }
bool onUiThread() { return true; }
void postToUi(std::function<void()> fn, HMODULE) { g_posted.push_back(std::move(fn)); }
int addTicker(std::function<void()> fn, const char*) { g_tick = std::move(fn); return 1; }
void removeTicker(int) { g_tick = nullptr; }
void logWrite(Level, const char*, const char*, ...) {}
namespace service {
const image::Item* imageOf(const std::string& owner, uint64_t id) { return owner == "mod" && id == 1 ? &g_item : nullptr; }
extern const Desc kBackdropService;
} // namespace service
} // namespace cucu

// --- the view -----------------------------------------------------------------------------------------------------------
// A scroll view as Cubase has it, down to the pixels: a scroll moves the content by whole device pixels and keeps what is left
// over (0x3619ae0), moves the pixels with it, and only what was asked for is painted anew. The visible area is counted in whole
// logical pixels, cut off (0x35d6040), so it can end up to one before the real edge.
namespace cucu::service::backdrop {
struct Bitmap { Layout l; };
namespace {
constexpr int kX = 0, kY = 1;
constexpr int32_t kView[2] = { 220, 150 }, kContent = 100000;
constexpr uint32_t kUnknown = 0xFFFFFFFF;                      // scrolled into sight and not painted
Handlers g_on{};
int g_view = 0, g_port = 0;
double g_scale = 1.25;
int32_t g_at[2] = { 300, 90 };                                 // the area's corner in the window, logical
double g_pos[2] = {}, g_rest[2] = {};                          // the content's place in the area; what a scroll left over
int32_t g_w = 0, g_h = 0;                                      // the area in device pixels
std::vector<uint32_t> g_screen;                                // 0 = no picture, else 0x80000000 | y << 12 | x of the picture's pixel
std::vector<Rect> g_dirty;                                     // device pixels of the area; asked for and not painted yet
Rect g_clip;
int g_made = 0, g_alive = 0;
bool g_sharp = true;

int32_t edge(int a) { return (int32_t)std::ceil(g_at[a] * g_scale - 1e-9); }
Rect all() { return { 0, 0, g_w, g_h }; }

void open(double scale, int32_t x, int32_t y)
{
    g_scale = scale;
    g_at[kX] = x;
    g_at[kY] = y;
    for (int a : { kX, kY }) {
        g_pos[a] = std::ceil((g_at[a] - 5000) * g_scale - 1e-13) / g_scale - g_at[a];      // away from the very start
        g_rest[a] = 0;
    }
    g_w = (int32_t)std::floor((x + kView[kX]) * g_scale + 1e-9) - edge(kX);
    g_h = (int32_t)std::floor((y + kView[kY]) * g_scale + 1e-9) - edge(kY);
    g_screen.assign((size_t)g_w * g_h, 0);
    g_dirty.clear();
}

void paint()
{
    for (const Rect& d : std::exchange(g_dirty, {})) {
        if (d.empty()) continue;
        g_clip = d;
        for (int32_t y = d.t; y < d.b; ++y) std::fill_n(g_screen.begin() + (size_t)y * g_w + d.l, d.w(), 0u);
        const auto logical = [](int a, int32_t v) { return (v + edge(a)) / g_scale - g_at[a] - g_pos[a]; };
        g_on.gridPainted({ &g_view, CU_BACKDROP_ARRANGE }, &g_port,
                         { (int32_t)std::floor(logical(kX, d.l) + 1e-9), (int32_t)std::floor(logical(kY, d.t) + 1e-9),
                           (int32_t)std::ceil(logical(kX, d.r) - 1e-9), (int32_t)std::ceil(logical(kY, d.b) - 1e-9) });
    }
}
void tick() { run(); if (g_tick) g_tick(); paint(); run(); paint(); }
void settle()
{
    static double scale = 0;
    tick();
    if (scale == g_scale) return;
    scale = g_scale;                   // it was learned in this paint; now the size has to stand still for a while
    Sleep(Settle::kMs + 20);
    tick();
}

void scroll(int32_t dx, int32_t dy)
{
    const int32_t by[2] = { dx, dy };
    int32_t moved[2];
    for (int a : { kX, kY }) {
        const double wanted = g_rest[a] - by[a], device = wanted * g_scale;
        moved[a] = (int32_t)std::floor(std::abs(device) + 1e-13) * (device < 0 ? -1 : 1);
        g_pos[a] += moved[a] / g_scale;
        g_rest[a] = wanted - moved[a] / g_scale;
    }
    const int32_t mx = moved[kX], my = moved[kY];
    std::vector<uint32_t> now(g_screen.size(), kUnknown);
    for (int32_t y = std::max(0, my); y < std::min(g_h, g_h + my); ++y)
        for (int32_t x = std::max(0, mx); x < std::min(g_w, g_w + mx); ++x) now[(size_t)y * g_w + x] = g_screen[(size_t)(y - my) * g_w + x - mx];
    g_screen.swap(now);
    if (mx) g_dirty.push_back(meet(mx < 0 ? Rect{ g_w + mx, 0, g_w, g_h } : Rect{ 0, 0, mx, g_h }, all()));
    if (my) g_dirty.push_back(meet(my < 0 ? Rect{ 0, g_h + my, g_w, g_h } : Rect{ 0, 0, g_w, my }, all()));
    g_on.scrolled(&g_view);
    paint();
}

// What is on the screen: true when it is one whole picture and nothing else; x, y = the place of its first pixel.
struct Seen {
    int32_t x = 0, y = 0;
    size_t pixels = 0;
    bool whole = false;
    bool operator==(const Seen&) const = default;
};
Seen look()
{
    Seen s;
    bool same = true;
    for (int32_t y = 0; y < g_h; ++y) for (int32_t x = 0; x < g_w; ++x) {
        const uint32_t v = g_screen[(size_t)y * g_w + x];
        if (!v) continue;
        const int32_t px = x - (int32_t)(v & 0xFFF), py = y - (int32_t)(v >> 12 & 0xFFF);
        if (!s.pixels++) { s.x = px; s.y = py; }
        same &= v != kUnknown && px == s.x && py == s.y;
    }
    s.whole = same && s.pixels;
    return s;
}
} // namespace

bool resolveHost(std::string&) { return true; }
bool installHooks(const Handlers& h) { g_on = h; return true; }
bool broken() { return false; }
std::vector<View> openViews() { return { { &g_view, CU_BACKDROP_ARRANGE } }; }
bool shows(View) { return true; }
void* scrollViewOf(void* view) { return view; }
bool windowOrigin(void*, double& x, double& y) { x = g_at[kX] + g_pos[kX]; y = g_at[kY] + g_pos[kY]; return true; }
bool visibleRect(void*, Rect& r)
{
    const int32_t x = (int32_t)g_pos[kX], y = (int32_t)g_pos[kY];
    r = { std::max(0, x) - x, std::max(0, y) - y, std::min(kView[kX], x + kContent) - x, std::min(kView[kY], y + kContent) - y };
    return !r.empty();
}
void invalidate(void*, const Rect& r)
{
    const auto device = [](int a, int32_t v) { return (g_at[a] + g_pos[a] + v) * g_scale; };
    const Rect d = meet({ (int32_t)std::floor(device(kX, r.l) + 1e-9) - edge(kX), (int32_t)std::floor(device(kY, r.t) + 1e-9) - edge(kY),
                          (int32_t)std::ceil(device(kX, r.r) - 1e-9) - edge(kX), (int32_t)std::ceil(device(kY, r.b) - 1e-9) - edge(kY) }, all());
    if (!d.empty()) g_dirty.push_back(d);
}
double portScale(void*) { return g_scale; }
void FreeBitmap::operator()(Bitmap* b) const { --g_alive; delete b; }
BitmapPtr makeBitmap(const uint32_t* px, const Layout& l, double)
{
    CHECK(px && l.right + l.iw <= l.bw && l.bottom + l.ih <= l.bh);
    ++g_made;
    ++g_alive;
    return BitmapPtr(new Bitmap{ l });
}
void draw(void*, const Bitmap& b, const Rect& dst, float)
{
    const Layout& l = b.l;
    const double x = (g_at[kX] + g_pos[kX] + dst.r) * g_scale - edge(kX), y = (g_at[kY] + g_pos[kY] + dst.b) * g_scale - edge(kY);
    const int32_t right = (int32_t)std::lround(x), bottom = (int32_t)std::lround(y);
    g_sharp = l.rect.w() == dst.w() && l.rect.h() == dst.h() && std::abs(x - right) < 1e-6 && std::abs(y - bottom) < 1e-6;
    const int32_t left = right - l.right - l.iw, top = bottom - l.bottom - l.ih;
    const Rect in = meet({ left, top, left + l.iw, top + l.ih }, g_clip);
    for (int32_t py = in.t; py < in.b; ++py) for (int32_t px = in.l; px < in.r; ++px)
        g_screen[(size_t)py * g_w + px] = 0x80000000u | (uint32_t)(py - top) << 12 | (uint32_t)(px - left);
}
} // namespace cucu::service::backdrop

using namespace cucu::service;
using namespace cucu::service::backdrop;

static void makePicture()
{
    using namespace cucu::image;
    Picture& p = g_item.pic;
    p.w = p.pw = 60;
    p.h = p.ph = 100;
    p.kept = p.visible = { 0, 0, 60, 100 };
    Frame f;
    f.px = std::make_unique<uint32_t[]>((size_t)frameBytes(60, 100) / 4);
    for (int i = 0; i < 6000; ++i) f.px[i] = 0xFF804020u;
    p.frames.push_back(std::move(f));
    g_item.state = CU_IMAGE_STATE_READY;
}

static CuBackdropDesc desc(uint32_t views, float gap = 0) { return { sizeof(CuBackdropDesc), views, 1, 0.5f, gap, gap, 0.5f }; }

// The figure stands still: after every step the same whole picture in the same place, and no pixel of the one before.
static void testScroll(const CuBackdropApi& api)
{
    const CuHost* host = nullptr;
    for (double scale : { 1.0, 1.25, 1.5, 1.75, 2.0 }) for (float gap : { 0.f, 0.03f }) for (int32_t at : { 300, 301 }) {
        open(scale, at, at - 210);
        CuBackdrop id = 0;
        const CuBackdropDesc d = desc(CU_BACKDROP_ARRANGE, gap);
        CHECK(api.show(host, &d, &id) == CU_BACKDROP_OK && id);
        settle();
        const Seen first = look();
        CHECK(first.whole && g_sharp);
        bool still = true, few = true;
        for (int step : { 1, 3, 7, 40 }) for (int axis = 0; axis < 3; ++axis) for (int i = 0; i < 48 && still; ++i) {
            const int s = i < 24 ? step : -step;
            scroll(axis != 1 ? s : 0, axis != 0 ? s : 0);
            still = look() == first && g_sharp;
            few &= g_alive <= 8;
            if (!still) {
                const Seen now = look();
                std::printf("  scale %.2f gap %.2f step %d axis %d at %d: %d, %d with %zu pixels, was %d, %d with %zu%s\n", scale, gap, step, axis, i,
                            now.x, now.y, now.pixels, first.x, first.y, first.pixels, now.whole ? "" : ", not one picture");
            }
        }
        CHECK(still);
        CHECK(few);
        // Along one axis the bitmaps are made once.
        for (int i = 0; i < 40; ++i) scroll(1, 0);
        const int made = g_made;
        for (int i = 0; i < 100; ++i) scroll(1, 0);
        CHECK(g_made == made);
        CHECK(api.remove(host, id) == CU_BACKDROP_OK);
        settle();
        CHECK(!look().pixels && g_alive == 0);
    }
}

// views 0 is "shown nowhere": it leaves the screen, and comes back whole.
static void testNowhere(const CuBackdropApi& api)
{
    open(1.25, 300, 90);
    CuBackdrop id = 0;
    CuBackdropDesc d = desc(CU_BACKDROP_ARRANGE);
    CHECK(api.show(nullptr, &d, &id) == CU_BACKDROP_OK);
    settle();
    CHECK(look().whole);
    d.views = 0;
    CHECK(api.update(nullptr, id, &d) == CU_BACKDROP_OK);
    CHECK(!g_dirty.empty());
    settle();
    CHECK(!look().pixels && !g_tick);
    d.views = CU_BACKDROP_ARRANGE;
    CHECK(api.update(nullptr, id, &d) == CU_BACKDROP_OK);
    settle();
    CHECK(look().whole);
    CHECK(api.remove(nullptr, id) == CU_BACKDROP_OK);
    settle();
    CHECK(!look().pixels);
}

int main()
{
    makePicture();
    std::string why;
    const auto* api = static_cast<const CuBackdropApi*>(kBackdropService.init(why));
    CHECK(api);
    if (api) {
        testScroll(*api);
        testNowhere(*api);
    }
    kBackdropService.onShutdown ? kBackdropService.onShutdown() : (void)0;
    std::printf("cubays-service-backdrop-view-selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
