#pragma once
// Pure parts of the text-input service (textinput.cpp): why input ends, where the keyboard focus goes then, what a timer
// check ends, the caret and composition rects and the debug key trace's rules. No Cubase, no Windows calls: the core selftest (loader/selftest) runs them.
// 
#include <cstdint>

namespace cucu::textinput {

// Why input ends (one owner, one state: textinput.cpp's State).
enum class End {
    Mod,          // the mod said 0 (Enter / Esc / Tab, its own click elsewhere in the canvas)
    Replaced,     // another canvas began input
    FocusLost,    // the sink lost the keyboard focus (a window that takes it was clicked, app deactivation, a dialog)
    OutsideClick, // a mouse press in Cubase's window outside the canvas (also on views that never take the focus)
    Deactivated,  // another process has the foreground
    Disabled,     // Cubase's window is disabled (a modal dialog)
    Menu,         // the UI thread is in a menu (Cubase's menu bar, a context or system menu)
    Hidden,       // the canvas or an ancestor was hidden (tab / zone / project switch)
    Gone,         // the canvas is detached or destroyed
    Unloading,    // its mod is about to be unloaded or reloaded (CubaysModExit next)
    Unbound,      // its mod's class was taken away (unload, fault, quarantine: a placeholder paints now)
    Faulted,      // its mod faulted
    Shutdown,     // the core stops
};
const char* endName(End e);

enum class FocusTo { Keep, Canvas, Root };

struct EndPlan {
    bool notifyMod = false;   // the class hears focus(c, 0)
    FocusTo focus = FocusTo::Keep;
    bool park = false;        // the sink leaves the canvas (the canvas window is going)
};
// sinkFocused: the sink has the keyboard focus now. rootUsable: Cubase's window is enabled and the thread's active window
// (focus never takes the foreground). canvasUsable: the canvas window exists and is visible.
// Focus: the mod's own end returns it to the canvas, every other end to Cubase's window, both only while that window is
// usable; Keep when the sink does not have it, or it cannot move now (the timer check moves it later: evictTo).
EndPlan planEnd(End why, bool sinkFocused, bool rootUsable, bool canvasUsable);

// Input is off but the sink has the focus (Cubase gave it back on reactivation, a move that could not run at the end):
// Cubase's window takes it when it can, else it waits for the next check.
FocusTo evictTo(bool rootUsable);

// Does a press type text (for the debug key trace: TraceKey::typed)? `produces`: ToUnicodeEx gives a printable character
// (or a dead key). With Ctrl down and no Alt (Ctrl+Space, Ctrl+letter) it is a shortcut, not text; Ctrl+Alt is AltGr.
inline bool typesText(bool produces, bool ctrl, bool alt) { return produces && !(ctrl && !alt); }

// A mouse press the UI thread removed from its queue while input is on: does it end input? Presses on the sink and on
// the field's own canvas are the mod's (it keeps or ends input itself); a press anywhere else under Cubase's window
// ends it; a press in another top-level window does not (one that takes the activation ends it through the focus;
// IME candidate windows and notices never do).
bool clickEnds(bool onSink, bool onCanvas, bool sameRoot);

// What the timer check sees while input is on.
struct Health {
    bool canvasAlive = true;
    bool ownerFaulted = false;
    bool canvasVisible = true;
    bool rootEnabled = true;
    bool inMenu = false;                // GetGUIThreadInfo: menu, popup menu or system menu mode
    bool foregroundOurs = true;
    bool rootActive = true;             // Cubase's window is its thread's active window
    bool sinkFocused = true;
};
// True when input must end, with the reason (first match in this order).
bool tickEnds(const Health& h, End& why);

// A posted end (from the message observer) applies only to the session it was posted for.
inline bool postedEndApplies(uint32_t posted, uint32_t current, bool active) { return active && posted == current; }

// One key message for the debug key trace, which never names a key that types a character: search text could be anything.
struct TraceKey {
    uintptr_t vk = 0;          // the key (for VK_PROCESSKEY the IME's: ImmGetVirtualKey)
    bool ctrl = false;
    bool alt = false;
    bool typed = false;        // its press typed into the field, or this is that press's release or repeat (after Ctrl or
                               // Alt went down too)
    bool extended = false;     // lParam bit 24 (with NumLock off the numpad keys come as navigation keys, not extended)
};
// Hidden: a typed key; a character key (letters, digits, Space, punctuation and OEM keys incl. the ABNT and NEC ones,
// numpad digits and operators) unless exactly one of Ctrl / Alt is held (Ctrl+Alt is AltGr and types); Alt + a numpad
// key (an Alt code types a character when Alt goes up).
bool traceHidesKey(const TraceKey& k);
// TraceKey::typed: the press typed now (`typedNow`), or the key's last press was hidden (`pressHidden`) and this is its
// release or an auto-repeat, even with Ctrl or Alt down since (rollover).
inline bool traceTyped(bool typedNow, bool pressHidden, bool press, bool repeat)
{
    return typedNow || (pressHidden && (!press || repeat));
}

// The caret rect in canvas DIPs -> window pixels (rounded; at least 1 x 1 pixel: the sink's client rect, which the text
// services need non-empty, textinput.cpp place()).
struct PxRect { int x = 0, y = 0, w = 0, h = 0; };
PxRect caretPx(float x, float y, float w, float h, float scale);

// The sink's client width in window pixels (textinput.cpp place()). The text services (CUAS) lay the composition string
// out from the caret to the client rect's right edge and show nothing when not one character fits there, so the caret
// width is not enough: kCompositionDip scaled, but no wider than the room to the monitor's work-area right edge
// (`roomPx`, so a long composition wraps below the caret there), and never under kCompositionMinDip scaled or the caret.
constexpr float kCompositionDip = 360.f, kCompositionMinDip = 120.f;
int compositionPx(int caretW, float scale, int roomPx);

} // namespace cucu::textinput
