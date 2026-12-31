// Offline selftest of the core service cubays.exp.popup (service_popup_logic.h): who gets a key and until when, and where a
// popup stands. Exit code 0 = all passed.
#include <cstdio>
#include <cubays/service_popup.h>
#include "service_popup_logic.h"

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

using namespace cucu::service::popup;

namespace {

constexpr uint32_t kReturn = 0x0D, kEscape = 0x1B, kSpace = 0x20, kLeft = 0x25, kUp = 0x26, kOne = 0x31, kNumpad1 = 0x61;

void testKeypad()
{
    CHECK(!ofKeypad(kReturn, false) && ofKeypad(kReturn, true));
    CHECK(ofKeypad(kUp, false) && !ofKeypad(kUp, true));             // the keypad's arrow without Num Lock
    CHECK(ofKeypad(kNumpad1, false) && !ofKeypad(kOne, false) && !ofKeypad(kEscape, false) && !ofKeypad(kSpace, false));
}

void testKeys()
{
    Keys k;
    std::vector<Choice> open{ { 1, { kReturn, kEscape, kUp } } };
    int asked = 0;
    const auto may = [&] { ++asked; return open; };
    const auto took = [&](const Press& p, uint64_t by) { const Keys::Answer a = k.down(p, may); return a.taken && a.popup == by; };
    const auto left = [&](const Press& p) { return !k.down(p, may).taken; };

    CHECK(left({ kSpace }) && left({ kLeft, true }) && !k.any() && !k.up(kSpace));
    CHECK(took({ kUp, true }, 1) && k.any() && took({ kUp, true, true }, 1) && k.up(kUp) && !k.any() && !k.up(kUp));
    CHECK(left({ kUp, false }) && left({ kReturn, true }));         // keypad
    asked = 0;
    CHECK(left({ kReturn, false, false, true }) && asked == 0);     // Ctrl+Enter

    CHECK(left({ kUp, true, true }));                               // held down since before the popup opened: still Cubase's
    CHECK(!k.up(kUp));

    // Enter closes it: what is left of the press is nobody's, the next one is Cubase's.
    CHECK(took({ kReturn }, 1));
    open.clear();
    k.closed(1);
    CHECK(took({ kReturn, false, true }, 0) && k.up(kReturn) && left({ kReturn }) && !k.any());

    // A menu over it: the newest that names the key, and the rest of the press goes nowhere else.
    open = { { 1, { kReturn, kEscape, kOne } }, { 2, { kReturn, kEscape } } };
    CHECK(took({ kReturn }, 2));
    open.pop_back();
    k.closed(2);
    CHECK(took({ kReturn, false, true }, 0) && k.up(kReturn) && took({ kReturn }, 1) && k.up(kReturn));
    open.push_back({ 2, { kReturn, kEscape } });
    CHECK(took({ kOne }, 1) && k.up(kOne));

    // Released over another program: a new press asks anew.
    CHECK(took({ kEscape }, 2));
    open.clear();
    CHECK(left({ kEscape }) && !k.any());
}

void testPlaces()
{
    const Px room{ 0, 0, 1000, 800 };
    CHECK((keptIn({ 10, 20, 110, 70 }, room) == Px{ 10, 20, 110, 70 }));
    CHECK((keptIn({ 950, 790, 1050, 840 }, room) == Px{ 900, 750, 1000, 800 }));
    CHECK((keptIn({ -30, -5, 70, 45 }, room) == Px{ 0, 0, 100, 50 }));
    CHECK((keptIn({ -30, 100, 1200, 200 }, room) == Px{ 0, 100, 1230, 200 }));
    CHECK((keptIn({ -1900, 10, -1800, 60 }, { -1920, 0, 0, 1080 }) == Px{ -1900, 10, -1800, 60 }));
    CHECK((placed(100.4, 50.6, 200, 40, 1.25) == Px{ 100, 51, 350, 101 }));
    CHECK(!placed(NAN, 0, 1, 1, 1) && !placed(0, 1e12, 1, 1, 1));
}

} // namespace

int main()
{
    testKeypad();
    testKeys();
    testPlaces();
    std::printf("service_popup selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail != 0;
}
