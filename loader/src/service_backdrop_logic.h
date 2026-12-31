#pragma once
// Where a backdrop of "cubays.exp.backdrop" stands, how many pixels it gets, and what a scroll has to repaint. No Cubase;
// loader/selftest/service_backdrop_selftest.cpp.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cubays/service_backdrop.h>
#include "service_image_logic.h"

namespace cucu::service::backdrop {

// Logical pixels, in the coordinates of a view's content unless said otherwise. The layout Cubase's own functions take.
struct Rect {
    int32_t l = 0, t = 0, r = 0, b = 0;
    bool empty() const { return r <= l || b <= t; }
    int32_t w() const { return r - l; }
    int32_t h() const { return b - t; }
    int64_t area() const { return empty() ? 0 : (int64_t)w() * h(); }
    friend bool operator==(const Rect& a, const Rect& b) { return a.l == b.l && a.t == b.t && a.r == b.r && a.b == b.b; }
};
inline Rect meet(const Rect& a, const Rect& b)
{
    return { std::max(a.l, b.l), std::max(a.t, b.t), std::min(a.r, b.r), std::min(a.b, b.b) };
}
// One more on every side: the visible area is counted in whole logical pixels, and what is on the screen can reach beyond it by
// a part of one.
inline Rect wider(const Rect& r) { return { r.l - 1, r.t - 1, r.r + 1, r.b + 1 }; }
inline Rect join(const Rect& a, const Rect& b)
{
    if (a.empty()) return b;
    if (b.empty()) return a;
    return { std::min(a.l, b.l), std::min(a.t, b.t), std::max(a.r, b.r), std::max(a.b, b.b) };
}

// What of a picture is drawn, in its own pixels: the visible part (CuImageInfo::visible...) says how large it is and where
// it stands, the faint pixels around it come along.
struct Shape {
    double w = 0, h = 0;                               // the visible part
    double left = 0, top = 0, right = 0, bottom = 0;   // what is around it
    bool empty() const { return w <= 0 || h <= 0; }
};

// `ink`: image::inkBox of `p`.
inline Shape shapeOf(const image::Picture& p, const image::Box& ink)
{
    if (p.visible.empty() || ink.empty()) return {};
    const double fx = (double)p.kept.w() / p.pw, fy = (double)p.kept.h() / p.ph;     // the frames may hold fewer pixels than the file
    Shape s;
    s.w = p.visible.w();
    s.h = p.visible.h();
    s.left = std::max(0.0, p.visible.x0 - (p.kept.x0 + ink.x0 * fx));
    s.top = std::max(0.0, p.visible.y0 - (p.kept.y0 + ink.y0 * fy));
    s.right = std::max(0.0, p.kept.x0 + ink.x1 * fx - p.visible.x1);
    s.bottom = std::max(0.0, p.kept.y0 + ink.y1 * fy - p.visible.y1);
    return s;
}

// `rect` = where the bitmap goes. It has bw x bh device pixels, and the picture is iw x ih of them, with `right` / `bottom`
// empty ones beyond it; the rest is empty and there only because Cubase takes whole logical pixels.
struct Layout {
    Rect rect;
    int32_t bw = 0, bh = 0, iw = 0, ih = 0;
    int32_t right = 0, bottom = 0;
    bool sameSize(const Layout& o) const { return bw == o.bw && bh == o.bh && iw == o.iw && ih == o.ih; }
    bool samePads(const Layout& o) const { return right == o.right && bottom == o.bottom; }
};

// The lower right corner of a picture, in device pixels of the window: the content moves under it.
struct Corner {
    bool held = false;
    int32_t x = 0, y = 0;
    int32_t w = 0, h = 0;                              // of the visible area it was chosen for
    double scale = 0, gapX = 0, gapY = 0;              // and how far it is from the area's corner, in device pixels
};

inline constexpr int32_t kMinArea = 100;               // a visible area less high or wide than this shows no picture
inline constexpr int32_t kMinSide = 8;                 // device pixels

// The smallest number of logical pixels that are whole device pixels: 1 at 100 %, 4 at 125 %, 2 at 150 %. 1 when there is none.
inline int32_t wholeStep(double scale)
{
    for (int32_t n = 1; n <= 20; ++n) {
        const double v = n * scale;
        if (std::abs(v - std::round(v)) < 1e-6) return n;
    }
    return 1;
}

// The first content coordinate from `corner` (device pixels of the window) on that is a whole device pixel there;
// `origin` = the content's 0 in the window.
inline int32_t snapOn(double origin, int32_t corner, double scale, int32_t step)
{
    const int32_t from = (int32_t)std::ceil(corner / scale - origin - 1e-6);
    int32_t best = from;
    double bestOff = 1;
    for (int32_t at = from; at < from + step; ++at) {
        const double v = (origin + at) * scale;
        const double off = std::abs(v - std::round(v));
        if (off < bestOff - 1e-6) { bestOff = off; best = at; }
    }
    return best;
}

// Where the corner belongs, from `x`, `y` = the same not rounded. Cubase puts scrolled content on whole device pixels but
// counts the visible area in whole logical ones, so at a fractional scale x and y waver by up to one logical pixel during a
// scroll. The corner stays where it is through that.
inline void hold(Corner& c, double x, double y, const Rect& visible, double scale, double gapX, double gapY)
{
    const double slack = scale == std::round(scale) ? 0.5 : scale + 0.5;
    if (c.held && c.w == visible.w() && c.h == visible.h() && c.scale == scale && c.gapX == gapX && c.gapY == gapY &&
        std::abs(x - c.x) <= slack && std::abs(y - c.y) <= slack) return;
    c = { true, (int32_t)std::lround(x), (int32_t)std::lround(y), visible.w(), visible.h(), scale, gapX, gapY };
}

// False: the picture is not shown there. `corner`: the one of the picture in this view, kept from call to call.
// The bitmap's edges are whole device pixels, which at 125 % only every 4th content coordinate is. So it reaches beyond the
// picture as far as the next of them, and a scroll changes only how far.
inline bool place(const Rect& visible, double originX, double originY, double scale, const Shape& shape, const CuBackdropDesc& d,
                  Corner& corner, Layout& out)
{
    if (visible.w() < kMinArea || visible.h() < kMinArea || shape.empty() || !(scale > 0)) return false;
    double h = visible.h() * (double)d.height;
    double w = h * shape.w / shape.h;
    if (w > visible.w()) { h *= visible.w() / w; w = visible.w(); }
    const double f = h * scale / shape.h;              // device pixels per pixel of the picture
    Layout l;
    l.iw = (int32_t)std::lround((shape.left + shape.w + shape.right) * f);
    l.ih = (int32_t)std::lround((shape.top + shape.h + shape.bottom) * f);
    if (l.iw < kMinSide || l.ih < kMinSide) return false;
    const double gapX = (visible.w() - w) * d.right * scale - shape.right * f, gapY = (visible.h() - h) * d.bottom * scale - shape.bottom * f;
    hold(corner, (originX + visible.r) * scale - gapX, (originY + visible.b) * scale - gapY, visible, scale, gapX, gapY);
    const int32_t step = wholeStep(scale);
    const int32_t most = (int32_t)std::ceil(step * scale - 1e-6) - 1;                 // empty pixels at the right and at the bottom
    const auto grown = [&](int32_t device) { return (int32_t)std::ceil(device / scale / step - 1e-9) * step; };
    const int32_t lw = grown(l.iw + most), lh = grown(l.ih + most);
    l.bw = (int32_t)std::lround(lw * scale);
    l.bh = (int32_t)std::lround(lh * scale);
    l.rect.r = snapOn(originX, corner.x, scale, step);
    l.rect.b = snapOn(originY, corner.y, scale, step);
    l.rect.l = l.rect.r - lw;
    l.rect.t = l.rect.b - lh;
    l.right = std::clamp((int32_t)std::lround((originX + l.rect.r) * scale) - corner.x, 0, most);
    l.bottom = std::clamp((int32_t)std::lround((originY + l.rect.b) * scale) - corner.y, 0, most);
    out = l;
    return true;
}

// How many bitmaps of a picture are kept, one for each pair of `right` and `bottom`; those not used for longest go. At least
// what a scroll along one axis goes through (5 at 125 %, 3 at 150 %, 7 at 175 %): making one takes longer than a scroll step
// may. Not at a scale like 115 %, where that would be 23.
inline size_t bitmapsKept(const Layout& l, double scale)
{
    constexpr int64_t kMost = 8, kMostOfAxis = 9, kBytes = 32ll << 20;
    const int64_t axis = std::lround(wholeStep(scale) * scale);
    return (size_t)std::max(std::clamp(kBytes / std::max<int64_t>(1, (int64_t)l.bw * l.bh * 4), (int64_t)2, kMost), axis <= kMostOfAxis ? axis : 0);
}

// Cubase scrolls by moving the pixels that stay visible, the picture with them, and repaints the strip that comes into
// sight. `was` and `now`: where the picture stood and where it belongs, both in content coordinates after the scroll;
// `visible` likewise, `dx` / `dy` how far it went. Fills up to two rectangles to repaint, returns how many.
// Each rectangle is a paint call of the whole view, and Cubase drops one that lies inside a later one: a single one that
// takes in the strip as well saves a call, as long as it is not much larger than what has to be painted anyway.
inline int repaintAfterScroll(const Rect& was, const Rect& now, const Rect& visible, int32_t dx, int32_t dy, Rect (&out)[2])
{
    const Rect a = meet(was, visible), b = meet(now, visible);
    const int64_t apart = a.area() + b.area();
    Rect strip;
    if (dx && !dy) strip = { dx > 0 ? visible.r - dx : visible.l, visible.t, dx > 0 ? visible.r : visible.l - dx, visible.b };
    if (dy && !dx) strip = { visible.l, dy > 0 ? visible.b - dy : visible.t, visible.r, dy > 0 ? visible.b : visible.t - dy };
    strip = meet(strip, visible);
    const Rect both = join(a.empty() ? Rect{} : a, b.empty() ? Rect{} : b);
    if (!strip.empty() && !both.empty()) {
        const Rect one = join(both, strip);
        if (one.area() <= 2 * (std::min(both.area(), apart) + strip.area())) { out[0] = one; return 1; }
    }
    int n = 0;
    if (!a.empty()) out[n++] = a;
    if (!b.empty() && !(a == b)) out[n++] = b;
    return n;
}

inline bool share(float v) { return std::isfinite(v) && v >= 0 && v <= 1; }
inline bool descOk(const CuBackdropDesc& d)
{
    return share(d.height) && d.height > 0 && share(d.right) && share(d.bottom) && share(d.opacity) &&
           !(d.views & ~(CU_BACKDROP_ARRANGE | CU_BACKDROP_KEY_EDITOR));
}

// The bitmap of a picture is made again only when its size has stood still for a while; until then the old one is drawn
// stretched. `now` in milliseconds.
class Settle {
public:
    static constexpr uint64_t kMs = 150;
    // The size wanted now; true: make it. `have`: there is one to draw meanwhile.
    bool due(int32_t w, int32_t h, bool have, uint64_t now)
    {
        if (w != w_ || h != h_) { w_ = w; h_ = h; since_ = now; }
        return !have || now - since_ >= kMs;
    }
private:
    int32_t w_ = 0, h_ = 0;
    uint64_t since_ = 0;
};

} // namespace cucu::service::backdrop
