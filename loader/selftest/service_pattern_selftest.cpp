// Offline selftest for core service "cubays.exp.pattern" v1 pure logic (service_pattern_logic.h): which steps start a note, the
// units of a step, where the name of a lane comes from. No Cubase.
#include <cmath>
#include <cstdio>
#include "service_pattern_logic.h"

using namespace cucu::service::pattern::logic;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

namespace {

bool near(double a, double b) { return std::fabs(a - b) <= 1e-12; }

void testSteps()
{
    CHECK(startsNote(true, { 1, 0 }) && startsNote(true, { 0, 0 }) && !startsNote(false, { 1, 0 }));
    CHECK(startsNote(true, { 3, 0 }) && !startsNote(true, { 3, 1 }) && !startsNote(true, { 3, 2 }) && !startsNote(false, { 3, 0 }));
    CHECK(startsNote(true, { 1, 1 }));            // no tie: its place in one says nothing
    CHECK(stepsOf({ 0, 0 }) == 1 && stepsOf({ 1, 0 }) == 1 && stepsOf({ 2, 0 }) == 2 && stepsOf({ 127, 0 }) == 127);
}

void testUnits()
{
    CHECK(near(offsetPpq(1, 0.25), 0.0625) && near(offsetPpq(-1, 0.25), -0.0625) && near(offsetPpq(0, 0.25), 0) && near(offsetPpq(0.5, 1.0 / 6), 1.0 / 48));
    CHECK(near(variance(0.5), 0) && near(variance(0), -1) && near(variance(1), 1) && near(variance(0.6), 0.2));
    CHECK(repeats(0) == 1 && repeats(1) == 1 && repeats(4) == 4);
}

void testLanes()
{
    CHECK(nameFrom(0, false) == NameFrom::Pitch && nameFrom(0, true) == NameFrom::DrumMap);
    CHECK(nameFrom(1, false) == NameFrom::DrumMap && nameFrom(2, true) == NameFrom::Pitch && nameFrom(3, true) == NameFrom::Pad && nameFrom(4, true) == NameFrom::User);
    CHECK(nameFrom(5, true) == NameFrom::Pitch && nameFrom(-1, true) == NameFrom::Pitch);
    CHECK(laneFlags(false, false, false, false) == 0 && laneFlags(true, false, true, false) == (CU_PAT_LANE_MUTED | CU_PAT_LANE_SILENT));
    CHECK(laneFlags(false, true, false, true) == (CU_PAT_LANE_SOLO | CU_PAT_LANE_FITS));
    CHECK(within(0, 1) && !within(1, 1) && !within(-1, 1) && !within(0, 0));
}

} // namespace

int main()
{
    testSteps();
    testUnits();
    testLanes();
    std::printf("service_pattern selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
