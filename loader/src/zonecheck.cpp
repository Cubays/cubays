#include "zonecheck.h"
#include "cubase.h"

namespace cucu::zone {

namespace {
void noteSize(CheckState& s, int w, int h)
{
    if (!s.sized) { s.w = w; s.h = h; s.sized = true; return; }
    if (w != s.w || h != s.h) s.moved = true;
}
} // namespace

CheckNext nextCheck(CheckState& s, cb::ZoneFit r, int ticks, int wrapperW, int wrapperH)
{
    switch (r) {
    case cb::ZoneFit::Fitted:
        noteSize(s, wrapperW, wrapperH);
        return ++s.fits >= kMaxZoneFits ? CheckNext::Capped : CheckNext::Fitted;
    case cb::ZoneFit::Faulted:
        return CheckNext::Faulted;
    case cb::ZoneFit::Settled:
        noteSize(s, wrapperW, wrapperH);
        if (ticks < kSettleTicks) return CheckNext::Again;
        if (s.moved || ticks >= kUnchangedSettleTicks) return CheckNext::Settled;
        return CheckNext::Again;
    case cb::ZoneFit::Pending:
        return ticks < kMaxPendingTicks ? CheckNext::Again : CheckNext::NotLaidOut;
    case cb::ZoneFit::NotZone:
        return ticks < kSettleTicks ? CheckNext::Again : CheckNext::NotZone;
    }
    return CheckNext::NotZone;
}

} // namespace cucu::zone
