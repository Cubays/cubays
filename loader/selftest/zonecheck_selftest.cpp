// Offline selftest of the zone tab view check steps (zonecheck.cpp). No Cubase. Exit code 0 = all passed.
#include <cstdio>
#include "cubase.h"
#include "zonecheck.h"

using namespace cucu;
using namespace cucu::zone;
using cb::ZoneFit;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// Runs `r` with the wrapper at w x h on ticks from..to-1 while it says Again; the step it stopped at (or Again).
static CheckNext runUntil(CheckState& s, ZoneFit r, int from, int to, int w, int h, int* at = nullptr)
{
    for (int t = from; t < to; ++t) {
        CheckNext n = nextCheck(s, r, t, w, h);
        if (n != CheckNext::Again) { if (at) *at = t; return n; }
    }
    return CheckNext::Again;
}

int main()
{
    int at = -1;

    // Reopen: the posted check fits; a fit is no layout, the wrapper keeps its size: settles at kUnchangedSettleTicks.
    {
        CheckState s;
        CHECK(nextCheck(s, ZoneFit::Fitted, 0, 819, 350) == CheckNext::Fitted && s.fits == 1);
        CHECK(runUntil(s, ZoneFit::Settled, 1, 400, 819, 350, &at) == CheckNext::Settled && at == kUnchangedSettleTicks);
        CHECK(!s.moved);
    }
    // G1: a 1 DIP fit on the Lower Zone template's size (281x350) does not settle at kSettleTicks; laid out later, the
    // wrapper's change counts as the layout and it settles on that tick.
    {
        CheckState s;
        CHECK(nextCheck(s, ZoneFit::Fitted, 0, 281, 350) == CheckNext::Fitted);
        CHECK(runUntil(s, ZoneFit::Settled, 1, 60, 281, 350) == CheckNext::Again);
        CHECK(nextCheck(s, ZoneFit::Settled, 60, 819, 350) == CheckNext::Settled && s.moved);
    }
    // Startup / tab switch: the view already fits and nothing changes: settles only at kUnchangedSettleTicks.
    {
        CheckState s;
        CHECK(runUntil(s, ZoneFit::Settled, 0, 400, 834, 353, &at) == CheckNext::Settled && at == kUnchangedSettleTicks);
        CHECK(!s.moved && s.fits == 0);
    }
    // G1: the wrapper at the template's size (positive) is taken for laid out by fitZoneView; laid out later than
    // kSettleTicks the view keeps up (Cubase passed the change on): the change counts as a layout, settles next tick.
    {
        CheckState s;
        CHECK(runUntil(s, ZoneFit::Settled, 0, 40, 281, 350) == CheckNext::Again);
        CHECK(nextCheck(s, ZoneFit::Settled, 40, 819, 350) == CheckNext::Settled && s.moved);
    }
    // G1: laid out later and the change lost (the view keeps the template's size): fitted, then settled.
    {
        CheckState s;
        CHECK(runUntil(s, ZoneFit::Settled, 0, 60, 281, 350) == CheckNext::Again);
        CHECK(nextCheck(s, ZoneFit::Fitted, 60, 1213, 350) == CheckNext::Fitted);
        CHECK(nextCheck(s, ZoneFit::Settled, 61, 1213, 350) == CheckNext::Settled);
    }
    // A layout seen before kSettleTicks still waits for kSettleTicks.
    {
        CheckState s;
        CHECK(nextCheck(s, ZoneFit::Fitted, 0, 385, 608) == CheckNext::Fitted);
        CHECK(nextCheck(s, ZoneFit::Settled, 1, 385, 609) == CheckNext::Again && s.moved);
        CHECK(nextCheck(s, ZoneFit::Settled, kSettleTicks, 385, 609) == CheckNext::Settled);
    }
    // At most kMaxZoneFits fits per attach.
    {
        CheckState s;
        for (int i = 1; i < kMaxZoneFits; ++i) CHECK(nextCheck(s, ZoneFit::Fitted, i, 100 + i, 50) == CheckNext::Fitted);
        CHECK(nextCheck(s, ZoneFit::Fitted, kMaxZoneFits, 200, 50) == CheckNext::Capped && s.fits == kMaxZoneFits);
    }
    // A setFrame fault stops at once.
    {
        CheckState s;
        CHECK(nextCheck(s, ZoneFit::Faulted, 0, 834, 357) == CheckNext::Faulted);
    }
    // Pending waits kMaxPendingTicks, then gives up; its sizes do not count as a layout.
    {
        CheckState s;
        CHECK(runUntil(s, ZoneFit::Pending, 0, 400, 0, 0, &at) == CheckNext::NotLaidOut && at == kMaxPendingTicks);
        CheckState p;
        CHECK(nextCheck(p, ZoneFit::Pending, 0, 0, 0) == CheckNext::Again && !p.sized);
        CHECK(runUntil(p, ZoneFit::Settled, 1, 400, 281, 350, &at) == CheckNext::Settled && at == kUnchangedSettleTicks);
    }
    // G2: NotZone waits kSettleTicks like Settled; a chain that matches meanwhile goes on as a zone view.
    {
        CheckState s;
        CHECK(runUntil(s, ZoneFit::NotZone, 0, 400, 0, 0, &at) == CheckNext::NotZone && at == kSettleTicks);
        CheckState z;
        CHECK(runUntil(z, ZoneFit::NotZone, 0, 3, 0, 0) == CheckNext::Again);
        CHECK(nextCheck(z, ZoneFit::Fitted, 3, 819, 350) == CheckNext::Fitted);
        CHECK(runUntil(z, ZoneFit::Settled, 4, 400, 819, 350, &at) == CheckNext::Settled && at == kUnchangedSettleTicks);
    }

    std::printf("zonecheck selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
