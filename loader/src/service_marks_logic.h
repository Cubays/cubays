#pragma once
// The marks of all mods, and the lines of a frame, of "cubays.exp.marks" (service_marks.cpp). No Cubase;
// loader/selftest/service_marks_selftest.cpp.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>
#include <cubays/service_marks.h>

namespace cucu::service::marks {

// ---- which ones ----
struct Mark {
    const void* event = nullptr;       // MEvent*, only compared, never read
    uint64_t id = 0;                   // of cubays.exp.arrange: whether the event at that address is still the one that was marked
};
inline bool operator==(const Mark& a, const Mark& b) { return a.event == b.event && a.id == b.id; }

// The marks of one kind. What a paint asks (find) is one sorted list over all mods.
class Marks {
public:
    struct Shown { Mark mark; CuColor color; };

    // Which events look different from now on, each once.
    std::vector<const void*> change(const std::string& mod, const std::vector<Mark>& marks, int how, CuColor color)
    {
        Of& of = own(mod, color);
        if (how == CU_MARKS_REPLACE) of.marks.clear();
        std::unordered_set<const void*> at;
        std::vector<Mark> fresh;
        for (const Mark& m : marks) if (at.insert(m.event).second) fresh.push_back(m);
        std::erase_if(of.marks, [&](const Mark& m) { return at.contains(m.event); });   // also one at an address that was used again
        if (how != CU_MARKS_REMOVE) of.marks.insert(of.marks.end(), fresh.begin(), fresh.end());
        return rebuild();
    }
    std::vector<const void*> recolor(const std::string& mod, CuColor color)
    {
        own(mod, color).color = color;
        return rebuild();
    }
    std::vector<const void*> drop(const std::string& mod)
    {
        std::erase_if(mods_, [&](const Of& o) { return o.mod == mod; });
        return rebuild();
    }
    std::vector<const void*> clear()
    {
        mods_.clear();
        return rebuild();
    }
    // Drops the marks whose id has ended: `ended(id)`.
    template <class Ended> std::vector<const void*> forget(Ended ended)
    {
        for (Of& o : mods_) std::erase_if(o.marks, [&](const Mark& m) { return ended(m.id); });
        return rebuild();
    }

    bool any() const { return !shown_.empty(); }
    size_t size() const { return shown_.size(); }
    const Shown* find(const void* event) const               // in a paint, for every event that is drawn
    {
        const auto it = std::lower_bound(shown_.begin(), shown_.end(), event, before);
        return it != shown_.end() && it->mark.event == event ? &*it : nullptr;
    }

private:
    struct Of { std::string mod; CuColor color; std::vector<Mark> marks; };
    static bool before(const Shown& s, const void* event) { return reinterpret_cast<uintptr_t>(s.mark.event) < reinterpret_cast<uintptr_t>(event); }

    Of& own(const std::string& mod, CuColor color)
    {
        for (Of& o : mods_) if (o.mod == mod) return o;
        mods_.push_back({ mod, color, {} });
        return mods_.back();
    }
    // Of two mods with the same event the one that came first draws it: one frame, not two colours over each other.
    std::vector<const void*> rebuild()
    {
        std::vector<Shown> next;
        for (const Of& o : mods_)
            if (o.color >> 24) for (const Mark& m : o.marks) next.push_back({ m, o.color });
        const auto at = [](const Shown& s) { return reinterpret_cast<uintptr_t>(s.mark.event); };
        std::stable_sort(next.begin(), next.end(), [&](const Shown& a, const Shown& b) { return at(a) < at(b); });
        next.erase(std::unique(next.begin(), next.end(), [&](const Shown& a, const Shown& b) { return at(a) == at(b); }), next.end());

        std::vector<const void*> other;
        auto a = shown_.begin(), b = next.begin();
        while (a != shown_.end() || b != next.end()) {
            if (b == next.end() || (a != shown_.end() && at(*a) < at(*b))) other.push_back((a++)->mark.event);
            else if (a == shown_.end() || at(*b) < at(*a)) other.push_back((b++)->mark.event);
            else {
                if (!(a->mark == b->mark) || a->color != b->color) other.push_back(a->mark.event);
                ++a, ++b;
            }
        }
        shown_ = std::move(next);
        return other;
    }

    std::vector<Of> mods_;                                   // in the order they came
    std::vector<Shown> shown_;                               // by address, each once
};

// ---- the frame ----
// The colour for a light row, which has dark ones around it: one that differs from both. Most of its grey goes, so that the hue
// carries it, and it covers nearly twice as much: of the default (236, 200, 72) a full dark gold (163, 131, 16).
inline CuColor onLight(CuColor c)
{
    const uint32_t rgb[] = { c >> 16 & 0xFF, c >> 8 & 0xFF, c & 0xFF }, grey = std::min({ rgb[0], rgb[1], rgb[2] }) * 3 / 4;
    const auto of = [&](uint32_t v) { return (v - grey) * 9 / 10; };
    return std::min((c >> 24) * 9 / 5, 255u) << 24 | of(rgb[0]) << 16 | of(rgb[1]) << 8 | of(rgb[2]);
}

struct Box { int32_t l = 0, t = 0, r = 0, b = 0; };          // logical pixels, as Cubase counts them
struct Line { double x0, y0, x1, y1, width; };               // logical pixels too, but not whole ones

// 2 device pixels at 150 %.
inline int thickness(double scale) { return std::max(1, (int)std::lround(scale * 4 / 3)); }

// The device pixel an edge lies at. Rows and events often end just between two (46 at 125 %), and after a scroll the offset is
// not exact: both sides of the half go the same way, or a frame painted in two parts would not meet.
inline int64_t devicePixel(double v, double o, double scale) { return (int64_t)std::floor((v + o) * scale + 0.5 + 1.0 / 256); }

// The lines along the inner edge of `box`, on whole device pixels, that meet but never cover each other (the colour lets
// through what is behind). `ox`, `oy`: where the 0 of the coordinates is in the window. Answers how many, up to 4.
inline int frameOf(const Box& box, double scale, double ox, double oy, Line (&out)[4])
{
    const auto px = [scale](double v, double o) { return devicePixel(v, o, scale); };
    const int64_t l = px(box.l, ox), t = px(box.t, oy), r = px(box.r, ox), b = px(box.b, oy);
    if (r <= l || b <= t) return 0;
    const auto x = [&](double v) { return v / scale - ox; };
    const auto y = [&](double v) { return v / scale - oy; };
    // What is too small for a frame with something in it gets a thinner one, and the smallest is covered as a whole.
    const int64_t room = std::min(r - l, b - t);
    int64_t w = thickness(scale);
    if (room < 3 * w) w = 1;
    if (room < 3) {
        if (r - l < b - t) out[0] = { x((l + r) / 2.0), y((double)t), x((l + r) / 2.0), y((double)b), (r - l) / scale };
        else out[0] = { x((double)l), y((t + b) / 2.0), x((double)r), y((t + b) / 2.0), (b - t) / scale };
        return 1;
    }
    const double half = w / 2.0, width = w / scale;
    out[0] = { x((double)l), y(t + half), x((double)r), y(t + half), width };
    out[1] = { x((double)l), y(b - half), x((double)r), y(b - half), width };
    out[2] = { x(l + half), y((double)(t + w)), x(l + half), y((double)(b - w)), width };
    out[3] = { x(r - half), y((double)(t + w)), x(r - half), y((double)(b - w)), width };
    return 4;
}

} // namespace cucu::service::marks
