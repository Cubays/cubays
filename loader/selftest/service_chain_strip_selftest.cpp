// Offline selftest for the channel strip and the side-chains (service_chain_strip_logic.h): what a slot number means, and why a
// switch is not set. No Cubase.
#include <cstdio>
#include <initializer_list>
#include "service_chain_strip_logic.h"

using namespace cucu::service::chain::logic;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void testNumbers()
{
    for (int32_t p : { CU_CHAIN_STRIP_GATE, CU_CHAIN_STRIP_COMPRESSOR, CU_CHAIN_STRIP_TOOLS, CU_CHAIN_STRIP_SATURATOR, CU_CHAIN_STRIP_LIMITER })
        CHECK(isStripPlace(p) && isModulePlace(p));
    CHECK(isStripPlace(CU_CHAIN_STRIP_EQ) && !isModulePlace(CU_CHAIN_STRIP_EQ));
    for (int32_t p : { CU_CHAIN_INSTRUMENT_SLOT, 0, 7, 15, CU_CHAIN_STRIP_GATE - 1, CU_CHAIN_STRIP_LIMITER + 1, CU_CHAIN_PRE_SECTION })
        CHECK(!isStripPlace(p) && !isModulePlace(p));
    CHECK(numberOfDirect(0) == -2 && numberOfDirect(7) == -9);   // -1 is the output
    for (int32_t p : { CU_CHAIN_MODULATOR_SLOT, CU_CHAIN_MODULATOR_SLOT + 7 })
        CHECK(isModulatorPlace(p) && !isStripPlace(p) && kindIn(p) == CU_CHAIN_MODULATOR);
    for (int32_t p : { CU_CHAIN_INSTRUMENT_SLOT, 0, 15, CU_CHAIN_STRIP_LIMITER, CU_CHAIN_PRE_SECTION, CU_CHAIN_MODULATOR_SLOT - 1 }) CHECK(!isModulatorPlace(p));
    CHECK(kindIn(CU_CHAIN_INSTRUMENT_SLOT) == CU_CHAIN_INSTRUMENT && kindIn(0) == CU_CHAIN_EFFECT);
}

static void testSwitch()
{
    const SwitchFacts on{ 5, 1, false, false }, none{ 5, -1, false, false }, empty{};
    CHECK(switchRefusal(0, on, 5) == CU_CHAIN_OK);
    CHECK(switchRefusal(0, on, 6) == CU_CHAIN_SLOT_CHANGED && switchRefusal(0, on, 0) == CU_CHAIN_SLOT_CHANGED);
    CHECK(switchRefusal(0, empty, 0) == CU_CHAIN_SLOT_CHANGED);   // nothing to switch
    CHECK(switchRefusal(0, none, 5) == CU_CHAIN_NOT_ALLOWED);
    const SwitchFacts frozen{ 5, 0, true, true }, off{ 5, 0, false, true };
    CHECK(switchRefusal(0, frozen, 5) == CU_CHAIN_FROZEN && switchRefusal(CU_CHAIN_STRIP_GATE, frozen, 5) == CU_CHAIN_FROZEN);
    CHECK(switchRefusal(0, off, 5) == CU_CHAIN_DEACTIVATED);
    CHECK(switchRefusal(CU_CHAIN_STRIP_EQ, frozen, 5) == CU_CHAIN_OK && switchRefusal(CU_CHAIN_PRE_SECTION, frozen, 5) == CU_CHAIN_OK);
}

int main()
{
    testNumbers();
    testSwitch();
    std::printf("cubays.exp.chain strip selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail != 0;
}
