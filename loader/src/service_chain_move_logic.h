#pragma once
// The order of the inserts of a channel (core service "cubays.exp.chain", service_chain_move.cpp): what one move of Cubase
// does to the others, and the moves that lead to a wanted order. No Cubase; loader/selftest/service_chain_move_selftest.cpp.
#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace cucu::service::chain::logic {

using Rack = std::vector<uint64_t>;      // the device in each insert slot, 0: empty

struct SlotMove { int32_t from = 0, to = 0; };

inline bool isSlot(const Rack& r, int32_t i) { return i >= 0 && i < static_cast<int32_t>(r.size()); }

// The rack after Cubase has moved the plug-in in `from` to `to` ("put here", 0x164BE30): an empty target just takes it; else
// what stands from the target on moves down to the next empty slot, or up when there is none below. The slot it came from
// counts as empty.
inline Rack afterMove(Rack r, int32_t from, int32_t to)
{
    if (!isSlot(r, from) || !isSlot(r, to) || from == to || !r[from]) return r;
    const uint64_t moved = std::exchange(r[from], 0);
    int32_t gap = to;
    while (isSlot(r, gap) && r[gap]) ++gap;
    if (!isSlot(r, gap)) for (gap = to; r[gap];) --gap;      // the one it came from is empty
    for (; gap > to; --gap) r[gap] = r[gap - 1];
    for (; gap < to; ++gap) r[gap] = r[gap + 1];
    r[to] = moved;
    return r;
}

// The same plug-ins, each once: an order the moves can lead to.
inline bool sameSet(Rack a, Rack b)
{
    if (a.size() != b.size()) return false;
    std::sort(a.begin(), a.end());
    std::sort(b.begin(), b.end());
    if (a != b) return false;
    for (size_t i = 1; i < a.size(); ++i) if (a[i] && a[i] == a[i - 1]) return false;
    return true;
}

// The moves that lead from `now` to `wanted` (sameSet), in this order. With an empty slot every move goes into an empty one, so
// that no plug-in moves that need not; without one the others shift, which leaves none of them in another order.
inline std::vector<SlotMove> planMoves(Rack now, const Rack& wanted)
{
    std::vector<SlotMove> moves;
    auto move = [&](int32_t from, int32_t to) {
        moves.push_back({ from, to });
        now = afterMove(now, from, to);
    };
    auto placeOf = [&](uint64_t device) { return static_cast<int32_t>(std::find(now.begin(), now.end(), device) - now.begin()); };
    const auto n = static_cast<int32_t>(now.size());
    if (std::find(now.begin(), now.end(), 0) == now.end()) {
        for (int32_t i = 0; i < n; ++i)
            if (now[i] != wanted[i]) move(placeOf(wanted[i]), i);
        return moves;
    }
    for (;;) {
        int32_t to = 0;
        while (to < n && (now[to] || !wanted[to])) ++to;
        if (to < n) { move(placeOf(wanted[to]), to); continue; }
        // Every slot that is to be filled is; what is left are plug-ins that stand in each other's places: one steps aside.
        int32_t wrong = 0;
        while (wrong < n && now[wrong] == wanted[wrong]) ++wrong;
        if (wrong == n) return moves;
        move(wrong, placeOf(0));
    }
}

} // namespace cucu::service::chain::logic
