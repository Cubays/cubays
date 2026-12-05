#pragma once
// Pure part of the zone tab view size checks (zonetab.cpp fitHostedView): what one check's result means for the
// rest of the checks of this attach. No Cubase, no Windows calls: the core selftest (loader/selftest) runs it offline.

namespace cucu::cb { enum class ZoneFit; }

namespace cucu::zone {

inline constexpr int kMaxZoneFits = 4;            // fits per attach: a size Cubase keeps setting is never fought over
inline constexpr int kSettleTicks = 10;           // ~0.33 s of 33 ms ticks
inline constexpr int kUnchangedSettleTicks = 150; // ~5 s: settle when no layout was seen since attach
inline constexpr int kMaxPendingTicks = 150;      // ~5 s

// One attach's checks (Canvas resets it in attached()).
struct CheckState {
    int fits = 0;
    int w = 0, h = 0;          // the wrapper's size at the first check that read it
    bool sized = false;        // w / h are set
    bool moved = false;        // a later check read the wrapper at another size
};

enum class CheckNext {
    Again,        // check again on the next tick
    Fitted,       // the view was set; checked again on the next tick
    Capped,       // the kMaxZoneFits-th fit: no more checks
    Settled,      // laid out and the view at its size: no more checks
    Faulted,      // UView::setFrame faulted: no more checks
    NotLaidOut,   // still Pending kMaxPendingTicks after attach: no more checks
    NotZone,      // still not a zone tab's view kSettleTicks after attach: no more checks
};

// `r` and the wrapper's size from one check, `ticks` timer ticks after attach. The size counts only for the results
// that read it with a positive size and go on checking (Settled, Fitted). Settled stops at kSettleTicks once a layout
// was seen (the wrapper at another size than at the first check), else only at kUnchangedSettleTicks: a wrapper still
// at the zone template's size (Lower Zone 281x350, already positive) is not taken for a laid out zone, nor is a fit to
// it (a 1 DIP fit there is no layout).
CheckNext nextCheck(CheckState& s, cb::ZoneFit r, int ticks, int wrapperW, int wrapperH);

} // namespace cucu::zone
