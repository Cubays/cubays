// Offline selftest of the text-input end paths, caret and composition placement and the debug key trace
// (textinput_logic.cpp). No Cubase.
// Exit code 0 = all passed.
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include "textinput_logic.h"

using namespace cucu::textinput;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

int main()
{
    // ---- planEnd: who hears it, where the focus goes, when the sink leaves the canvas.
    const End all[] = { End::Mod, End::Replaced, End::FocusLost, End::OutsideClick, End::Deactivated, End::Disabled, End::Menu,
                        End::Hidden, End::Gone, End::Unloading, End::Unbound, End::Faulted, End::Shutdown };
    for (End e : all) {
        EndPlan p = planEnd(e, /*sinkFocused=*/true, /*rootUsable=*/true, /*canvasUsable=*/true);
        // The mod's own end needs no focus(0); a class taken away or faulted has no code to call; every other end is told.
        CHECK(p.notifyMod == (e != End::Mod && e != End::Unbound && e != End::Faulted));
        // The sink leaves the canvas only when the canvas window goes (or the core stops).
        CHECK(p.park == (e == End::Gone || e == End::Shutdown));
        // Focus: back to the canvas for the mod's own end, Cubase's window for the rest, untouched when another canvas
        // takes it at once.
        FocusTo want = e == End::Mod ? FocusTo::Canvas : e == End::Replaced ? FocusTo::Keep : FocusTo::Root;
        CHECK(p.focus == want);
        CHECK(endName(e)[0] != '?');
        // The sink does not have the focus: it is never moved (a click elsewhere, deactivation, a dialog moved it already).
        CHECK(planEnd(e, false, true, true).focus == FocusTo::Keep);
        // Cubase's window disabled or not active (another Cubase window has the activation): the focus is never taken
        // there, not even to the canvas (SetFocus on it would activate Cubase's window over the active one).
        CHECK(planEnd(e, true, false, true).focus == FocusTo::Keep);
    }
    // The mod ends input on a canvas that is no longer visible: Cubase's window, not the hidden canvas.
    CHECK(planEnd(End::Mod, true, true, false).focus == FocusTo::Root);
    CHECK(planEnd(End::Mod, true, false, false).focus == FocusTo::Keep);
    // Input off, the sink got the focus back (reactivation): Cubase's window when usable, else wait.
    CHECK(evictTo(true) == FocusTo::Root);
    CHECK(evictTo(false) == FocusTo::Keep);

    // ---- typesText (the debug key trace's `typed`): Ctrl without Alt makes a shortcut; Ctrl+Alt is AltGr and types.
    CHECK(typesText(true, false, false));
    CHECK(typesText(true, false, true));
    CHECK(!typesText(true, true, false));
    CHECK(typesText(true, true, true));
    CHECK(!typesText(false, false, false));

    // ---- clickEnds: presses on the sink and the field's canvas are the mod's; elsewhere under Cubase's window end it;
    // other top-level windows (IME candidates, notices) do not.
    CHECK(!clickEnds(true, false, true));
    CHECK(!clickEnds(false, true, true));
    CHECK(clickEnds(false, false, true));
    CHECK(!clickEnds(false, false, false));

    // ---- tickEnds: the timer check's order and reasons.
    {
        End why = End::Mod;
        Health ok;
        CHECK(!tickEnds(ok, why));
        Health h = ok; h.sinkFocused = false;
        CHECK(tickEnds(h, why) && why == End::FocusLost);
        h = ok; h.foregroundOurs = false; h.sinkFocused = false;
        CHECK(tickEnds(h, why) && why == End::Deactivated);
        h = ok; h.rootActive = false;
        CHECK(tickEnds(h, why) && why == End::Deactivated);
        h = ok; h.inMenu = true;
        CHECK(tickEnds(h, why) && why == End::Menu);
        h = ok; h.inMenu = true; h.rootActive = false; h.sinkFocused = false;
        CHECK(tickEnds(h, why) && why == End::Menu);
        h = ok; h.rootEnabled = false; h.inMenu = true;
        CHECK(tickEnds(h, why) && why == End::Disabled);
        h = ok; h.rootEnabled = false; h.sinkFocused = false;
        CHECK(tickEnds(h, why) && why == End::Disabled);
        h = ok; h.canvasVisible = false; h.rootEnabled = false;
        CHECK(tickEnds(h, why) && why == End::Hidden);
        h = ok; h.ownerFaulted = true; h.canvasVisible = false;
        CHECK(tickEnds(h, why) && why == End::Faulted);
        h = ok; h.canvasAlive = false; h.ownerFaulted = true;
        CHECK(tickEnds(h, why) && why == End::Gone);
    }

    // ---- posted ends apply to their own session only.
    CHECK(postedEndApplies(7, 7, true));
    CHECK(!postedEndApplies(6, 7, true));
    CHECK(!postedEndApplies(7, 7, false));

    // ---- caret placement in window pixels.
    {
        PxRect r = caretPx(100.4f, 20.f, 1.f, 16.f, 1.25f);
        CHECK(r.x == 126 && r.y == 25 && r.w == 1 && r.h == 20);
        PxRect z = caretPx(10.f, 10.f, 0.f, 0.f, 0.f);           // a bad scale counts as 1; never 0 pixels wide or high
        CHECK(z.x == 10 && z.y == 10 && z.w == 1 && z.h == 1);
        PxRect n = caretPx(-3.f, 4.f, -2.f, 8.f, 2.f);          // a negative width is 1
        CHECK(n.x == -6 && n.y == 8 && n.w == 1 && n.h == 16);
        // The sink's client rect is {0, 0, w, h}: the composition point (0, 0) must lie in it (PtInRect: right and bottom
        // exclusive), else the text services show their default composition window at the screen origin.
        auto pointIn = [](const PxRect& p) { return 0 < p.w && 0 < p.h; };
        const float carets[][5] = { { 100.4f, 20.f, 1.f, 16.f, 1.25f }, { 0.f, 0.f, 0.f, 0.f, 1.f }, { 5.f, 5.f, 0.2f, 0.2f, 1.f },
                                    { 5.f, 5.f, -4.f, -4.f, 3.f }, { 50.f, 7.f, 1.f, 18.f, 1.5f }, { 1.f, 1.f, 0.4f, 0.4f, 0.f } };
        for (const auto& c : carets) CHECK(pointIn(caretPx(c[0], c[1], c[2], c[3], c[4])));
    }

    // ---- the sink is a composition wide (CUAS fits no character into the 1 px caret and shows nothing).
    {
        CHECK(compositionPx(1, 1.f, 100000) == 360);
        CHECK(compositionPx(1, 1.25f, 100000) == 450);
        CHECK(compositionPx(2, 2.f, 100000) == 720);
        CHECK(compositionPx(1, 0.f, 100000) == 360);              // a bad scale counts as 1
        CHECK(compositionPx(1, 1.f, 200) == 200);                 // near the monitor's right edge: the room there
        CHECK(compositionPx(1, 1.5f, 50) == 180);                 // but never under the minimum
        CHECK(compositionPx(1, 1.f, -40) == 120);                 // caret past the edge
        CHECK(compositionPx(500, 1.f, 100000) == 500);            // never narrower than the caret
        for (float s : { 1.f, 1.25f, 1.5f, 1.75f, 2.f, 3.f })
            for (int room : { -100, 0, 1, 50, 200, 1000, 100000 }) {
                int w = compositionPx(caretPx(0.f, 0.f, 1.f, 16.f, s).w, s, room);
                CHECK(w >= (int)std::lround(kCompositionMinDip * s) && w <= (int)std::lround(kCompositionDip * s));
            }
    }

    // ---- the debug key trace names no key that types a character.
    {
        auto hides = [](uintptr_t vk, bool ctrl, bool alt, bool typed = false, bool extended = false) {
            TraceKey k;
            k.vk = vk;
            k.ctrl = ctrl;
            k.alt = alt;
            k.typed = typed;
            k.extended = extended;
            return traceHidesKey(k);
        };
        const uintptr_t chars[] = { 0x20, 0x30, 0x39, 0x41, 0x53, 0x5A, 0x60, 0x6F, 0x92, 0xBA, 0xC0, 0xC1, 0xC2, 0xDB, 0xDF, 0xE2 };
        const uintptr_t other[] = { 0x08, 0x09, 0x0D, 0x10, 0x11, 0x12, 0x1B, 0x2E, 0x70, 0x72, 0x7B, 0xE5, 0x5B };
        for (uintptr_t vk : chars) {
            CHECK(hides(vk, false, false));                       // plain (and with Shift)
            CHECK(hides(vk, true, true));                         // AltGr (Ctrl+Alt) types, incl. its dead keys
            CHECK(hides(vk, true, false, true));                  // typed: hidden whatever is held
            CHECK(hides(vk, false, true, true));
        }
        for (uintptr_t vk : other) CHECK(!hides(vk, false, false, false, true));
        CHECK(!hides(0x53, true, false));                         // Ctrl+S, Alt+S: shortcuts, shown
        CHECK(!hides(0x5A, true, false));
        CHECK(!hides(0x53, false, true));
        CHECK(!hides(0x72, true, true));                          // Ctrl+Alt+F3: shown
        CHECK(hides(0x60, false, true));                          // Alt + numpad digit: an Alt code
        CHECK(hides(0x69, false, true));
        CHECK(hides(0x24, false, true, false, false));            // Alt + numpad 7 with NumLock off (Home, not extended)
        CHECK(!hides(0x24, false, true, false, true));            // Alt + the Home key: shown
        CHECK(!hides(0x6A, false, true));                         // Alt + numpad *: a shortcut, shown
        CHECK(!hides(0x60, true, false));                         // Ctrl + numpad 0: shown
        // Rollover: 'a' typed (hidden), then Ctrl goes down before 'a' is released: its repeat and release stay hidden.
        bool hid = hides(0x41, false, false, traceTyped(true, false, true, false));
        CHECK(hid);
        CHECK(hides(0x41, true, false, traceTyped(false, hid, true, true)));   // auto-repeat with Ctrl down
        CHECK(hides(0x41, true, false, traceTyped(false, hid, false, false))); // release with Ctrl down
        CHECK(!hides(0x41, true, false, traceTyped(false, false, true, false))); // a fresh Ctrl+A press: shown
        CHECK(!traceTyped(false, true, true, false));             // a fresh press after a hidden one starts anew
    }

    std::printf("textinput selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
