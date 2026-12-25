// Offline selftest of the core service cubays.exp.backdrop (service_backdrop_logic.h): where the picture stands, whole
// device pixels, what a scroll repaints; and the scaling of a picture's visible part (service_image_logic.cpp). No Cubase.
#include <cstdio>
#include <limits>
#include <memory>
#include <vector>
#include "service_backdrop_logic.h"
#include "service_image_logic.h"

using namespace cucu::service::backdrop;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static bool whole(double v) { return std::abs(v - std::round(v)) < 1e-6; }

static CuBackdropDesc desc(float height, float right = 0, float bottom = 0)
{
    CuBackdropDesc d{ sizeof d, CU_BACKDROP_ARRANGE, 1, height, right, bottom, 0.5f };
    return d;
}

static void testStep()
{
    CHECK(wholeStep(1) == 1 && wholeStep(1.25) == 4 && wholeStep(1.5) == 2 && wholeStep(1.75) == 4 && wholeStep(2) == 1);
    CHECK(wholeStep(2.25) == 4 && wholeStep(1.1) == 10 && wholeStep(1.0 / 3 * 3.0001) == 1);
    CHECK(snapOn(0, 10, 1.25, 4) == 8 && snapOn(0, 11, 1.25, 4) == 12 && snapOn(0.8, 11, 1.25, 4) == 8 && snapOn(0, 10, 2, 1) == 5);
    CHECK(snapOn(-3, 12, 1.5, 2) == 11 && snapOn(-3, 13, 1.5, 2) == 13 && snapOn(0, 7, 1, 1) == 7);
}

// Everywhere: the bitmap's edges and size are whole device pixels, it holds the picture, and the visible part stays inside.
static void testPlace()
{
    const Shape shapes[] = { { 400, 900 }, { 300, 700, 5, 9, 11, 3 }, { 2000, 500 }, { 90, 90, 0, 0, 40, 0 } };
    const double scales[] = { 1, 1.25, 1.5, 1.75, 2, 2.25 };
    const Rect views[] = { { 0, 0, 1600, 800 }, { 1234, 77, 2901, 1000 }, { 50, 3001, 353, 3308 } };
    for (const Shape& s : shapes) for (double scale : scales) for (const Rect& v : views)
        for (int origin = -5; origin < 6; ++origin) for (float right : { 0.f, 0.3f, 1.f }) for (float height : { 0.1f, 0.8f, 1.f }) {
            const CuBackdropDesc d = desc(height, right, right);
            Layout l;
            Corner c;
            if (!place(v, origin - v.l, origin * 3 - v.t, scale, s, d, c, l)) { CHECK(false); continue; }
            CHECK(l.bw >= l.iw + l.right && l.bh >= l.ih + l.bottom && l.iw >= kMinSide && l.ih >= kMinSide);
            CHECK(l.right >= 0 && l.bottom >= 0 && l.right < wholeStep(scale) * scale && l.bottom < wholeStep(scale) * scale);
            CHECK(l.rect.w() * scale == l.bw && l.rect.h() * scale == l.bh);
            const double left = (origin - v.l + l.rect.l) * scale, top = (origin * 3 - v.t + l.rect.t) * scale;
            CHECK(whole(left) && whole(top));
            const double f = (double)l.ih / (s.top + s.h + s.bottom) / scale;                 // logical per pixel of the picture
            const double r = l.rect.r - l.right / scale - s.right * f, b = l.rect.b - l.bottom / scale - s.bottom * f;            // the visible part's edges
            CHECK(r <= v.r + 0.6 && b <= v.b + 0.6 && r - s.w * f >= v.l - 5.6 && b - s.h * f >= v.t - 5.6);
            if (right == 0) CHECK(r > v.r - 5.6 && b > v.b - 5.6);
            if (right == 1) CHECK(r - s.w * f < v.l + 1.8 && b - s.h * f < v.t + 1.8);
        }
    Layout l;
    const auto put = [&](const Rect& v, double scale, const Shape& s, const CuBackdropDesc& d) { Corner c; return place(v, 0, 0, scale, s, d, c, l); };
    CHECK(put({ 0, 0, 1000, 1000 }, 1, { 100, 200 }, desc(0.5f)));
    CHECK(l.ih == 500 && l.iw == 250 && l.rect == (Rect{ 750, 500, 1000, 1000 }));
    CHECK(put({ 0, 0, 200, 1000 }, 1, { 100, 200 }, desc(1)) && l.iw == 200 && l.ih == 400);   // no wider than the area
    CHECK(!put({ 0, 0, 1000, kMinArea - 1 }, 1, { 100, 200 }, desc(1)));
    CHECK(!put({ 0, 0, 1000, 1000 }, 0, { 100, 200 }, desc(1)));
    CHECK(!put({ 0, 0, 1000, 1000 }, 1, {}, desc(1)));
    CHECK(!put({ 0, 0, 303, 307 }, 1, { 400, 900 }, desc(0.05f)) && put({ 0, 0, 303, 307 }, 1, { 400, 900 }, desc(0.1f)));
    CHECK(!put({ 0, 0, 1000, 200 }, 1, { 1, 1000 }, desc(1)));                                  // a hair, not a picture
}

// How Cubase scrolls: the content goes to the whole device pixel of the window at or after its place (0x3619ae0), and its
// visible part is counted in whole logical pixels, by one way of rounding or another.
struct Axis {
    double at;                                                 // the area's upper / left edge in the window, logical
    int32_t size, content = 0;                                 // content: scrolled by
    double origin(double scale) const { return std::ceil((at - content) * scale - 1e-9) / scale; }
    int32_t first(double scale, int way) const
    {
        const double v = at - origin(scale);
        return (int32_t)(way == 0 ? std::floor(v) : way == 1 ? std::ceil(v) : std::round(v));
    }
};

// The user's wish: the figure stands still. One place in device pixels over any scroll, whole pixels, one size of bitmap.
static void testStandsStill()
{
    const Shape shape{ 600, 1000, 2, 3, 2, 1 };
    for (double scale : { 1.0, 1.25, 1.5, 1.75, 2.0 }) for (int way = 0; way < 3; ++way) for (double at : { 300.0, 211.4 })
        for (int step : { 1, 3, 7, 40 }) for (float gap : { 0.f, 0.02f }) {
            Axis x{ at, 1501, 100000 }, y{ at / 3, 703, 5000 };
            Corner c, start;
            Layout first;
            bool same = true, whole_ = true, inside = true, one = true;
            for (int i = 0; i < 1600; ++i) {
                (i % 2 ? x : y).content += i < 800 ? step : -step;         // both axes, there and back
                const double ox = x.origin(scale), oy = y.origin(scale);
                const int32_t l0 = x.first(scale, way), t0 = y.first(scale, way);
                Layout l;
                if (!place({ l0, t0, l0 + x.size, t0 + y.size }, ox, oy, scale, shape, desc(0.8f, gap, gap), c, l)) { CHECK(false); break; }
                if (!i) first = l;
                const double r = (ox + l.rect.r) * scale, b = (oy + l.rect.b) * scale;
                whole_ &= whole(r) && whole(b) && whole(l.rect.w() * scale) && whole(l.rect.h() * scale);
                same &= std::lround(r) - l.right == c.x && std::lround(b) - l.bottom == c.y;
                one &= l.sameSize(first);
                inside &= l.right + l.iw <= l.bw && l.bottom + l.ih <= l.bh;
                if (!i) start = c;
                same &= start.x == c.x && start.y == c.y;
            }
            CHECK(same);
            CHECK(whole_);
            CHECK(inside && one);
        }
    // It does not lag behind what really moves it: another size of the area, another place, the area elsewhere.
    Corner c;
    Layout l;
    CHECK(place({ 0, 0, 1000, 800 }, 0, 0, 1.25, shape, desc(0.5f), c, l));
    const Corner was = c;
    CHECK(place({ 0, 0, 1001, 800 }, 0, 0, 1.25, shape, desc(0.5f), c, l) && c.x == std::lround(was.x + 1.25));
    CHECK(place({ 0, 0, 1000, 800 }, 0, 0, 1.25, shape, desc(0.5f, 0.01f), c, l) && c.x < was.x);
    CHECK(place({ 0, 0, 1000, 800 }, 0, 0, 1.25, shape, desc(0.5f), c, l) && place({ 0, 0, 1000, 800 }, 4, 0, 1.25, shape, desc(0.5f), c, l) && c.x == was.x + 5);
}

static void testKept()
{
    Layout l;
    l.bw = 800; l.bh = 1000;                                   // 3 MB
    CHECK(bitmapsKept(l, 1) == 8 && bitmapsKept(l, 1.25) == 8 && bitmapsKept(l, 2.25) == 9);
    l.bw = 2000; l.bh = 2000;                                  // 15 MB
    CHECK(bitmapsKept(l, 1) == 2 && bitmapsKept(l, 1.25) == 5 && bitmapsKept(l, 1.5) == 3 && bitmapsKept(l, 1.75) == 7);
    CHECK(bitmapsKept(l, 1.15) == 2 && bitmapsKept({}, 1) == 8);
}

static bool holds(const Rect* r, int n, int x, int y)
{
    for (int i = 0; i < n; ++i) if (x >= r[i].l && x < r[i].r && y >= r[i].t && y < r[i].b) return true;
    return false;
}

static void testScroll()
{
    const Rect vis{ 1000, 0, 2000, 500 };
    Rect out[2];
    // Playback: the strip appears at the right, next to the picture: one rectangle to the edge.
    int n = repaintAfterScroll({ 1690, 100, 1990, 500 }, { 1700, 100, 2000, 500 }, vis, 10, 0, out);
    CHECK(n == 1 && out[0] == (Rect{ 1690, 0, 2000, 500 }));
    // Back: the strip is at the far left, that one is Cubase's own.
    n = repaintAfterScroll({ 1710, 100, 2010, 500 }, { 1700, 100, 2000, 500 }, vis, -10, 0, out);
    CHECK(n == 2 && out[0] == (Rect{ 1710, 100, 2000, 500 }) && out[1] == (Rect{ 1700, 100, 2000, 500 }));
    // Down: the strip is below.
    n = repaintAfterScroll({ 1700, 90, 2000, 490 }, { 1700, 100, 2000, 500 }, vis, 0, 10, out);
    CHECK(n == 2 || (n == 1 && out[0].b == 500));
    // A page: nothing of the old one is left.
    n = repaintAfterScroll({ 500, 100, 800, 500 }, { 1700, 100, 2000, 500 }, vis, 1200, 0, out);
    CHECK(n == 1 && holds(out, n, 1700, 100) && holds(out, n, 1999, 499));
    CHECK(repaintAfterScroll({ 0, 0, 10, 10 }, { 0, 600, 10, 610 }, vis, 5, 5, out) == 0);
    // Whatever it chooses, both places are repainted as far as they are visible.
    for (int dx = -700; dx <= 700; dx += 70) for (int dy = -300; dy <= 300; dy += 60) {
        const Rect now{ 1500, 50, 1950, 480 }, was{ now.l - dx, now.t - dy, now.r - dx, now.b - dy };
        n = repaintAfterScroll(was, now, vis, dx, dy, out);
        for (const Rect& r : { was, now }) {
            const Rect m = meet(r, vis);
            if (m.empty()) continue;
            CHECK(holds(out, n, m.l, m.t) && holds(out, n, m.r - 1, m.b - 1) && holds(out, n, m.l, m.b - 1));
        }
    }
}

static void testDesc()
{
    CHECK(descOk(desc(0.8f)) && descOk(desc(1, 1, 1)));
    CHECK(!descOk(desc(0)) && !descOk(desc(1.1f)) && !descOk(desc(0.5f, -0.1f)) && !descOk(desc(0.5f, 0, 2)));
    CHECK(!descOk(desc(std::numeric_limits<float>::quiet_NaN())) && !descOk(desc(0.5f, std::numeric_limits<float>::infinity())));
    CuBackdropDesc d = desc(1);
    d.views = 0;
    CHECK(descOk(d));
    d.views = 4;
    CHECK(!descOk(d));
}

static void testSettle()
{
    Settle s;
    CHECK(s.due(100, 200, false, 1000));                        // none yet: at once
    CHECK(s.due(100, 200, true, 1150) && !s.due(110, 220, true, 1160) && !s.due(120, 240, true, 1300));
    CHECK(!s.due(120, 240, true, 1449) && s.due(120, 240, true, 1450));
}

// A picture of 40 x 60: a solid block with a faint row above it and a faint column at its right.
static cucu::image::Picture picture()
{
    using namespace cucu::image;
    Picture p;
    p.w = p.pw = 40;
    p.h = p.ph = 60;
    p.kept = { 0, 0, 40, 60 };
    Frame f;
    f.px = std::make_unique<uint32_t[]>((size_t)frameBytes(40, 60) / 4);
    for (uint32_t y = 20; y < 60; ++y) for (uint32_t x = 10; x < 30; ++x) f.px[y * 40 + x] = 0xFF804020u;
    for (uint32_t x = 10; x < 30; ++x) f.px[19 * 40 + x] = 0x08000000u;
    for (uint32_t y = 20; y < 60; ++y) f.px[y * 40 + 30] = 0x08000000u;
    growBox(p.visible, f.px.get(), 40, 60, kVisibleAlpha);
    p.frames.push_back(std::move(f));
    return p;
}

static void testPicture()
{
    using namespace cucu::image;
    const Picture p = picture();
    const Box ink = inkBox(p, 0);
    CHECK(ink.x0 == 10 && ink.y0 == 19 && ink.x1 == 31 && ink.y1 == 60);
    CHECK(p.visible.x0 == 10 && p.visible.y0 == 20 && p.visible.x1 == 30 && p.visible.y1 == 60);
    const Shape sh = shapeOf(p, ink);
    CHECK(sh.w == 20 && sh.h == 40 && sh.left == 0 && sh.top == 1 && sh.right == 1 && sh.bottom == 0);
    CHECK(shapeOf(p, {}).empty());
    // Its own size: the same pixels.
    std::vector<uint32_t> out(21 * 41);
    CHECK(scaleBox(p, 0, ink, out.data(), 21, 41) && out[0] == 0x08000000u && out[21] == 0xFF804020u && out[20 + 21] == 0x08000000u);
    // Larger: flat stays flat, and nothing appears where nothing was.
    std::vector<uint32_t> big(63 * 123);
    CHECK(scaleBox(p, 0, ink, big.data(), 63, 123) && big[60 * 63 + 30] == 0xFF804020u && big[122 * 63] == 0xFF804020u);
    for (uint32_t v : big) CHECK((v >> 24) >= (v >> 16 & 255) && (v >> 24) >= (v & 255));
    // Smaller.
    std::vector<uint32_t> small(10 * 20);
    CHECK(scaleBox(p, 0, ink, small.data(), 10, 20) && small[10 * 10 + 4] == 0xFF804020u);
}

int main()
{
    testStep();
    testPlace();
    testStandsStill();
    testKept();
    testScroll();
    testDesc();
    testSettle();
    testPicture();
    std::printf("cubays-service-backdrop-selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
