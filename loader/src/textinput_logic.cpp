// Pure parts of the text-input service (textinput_logic.h). No Windows headers: the message and key numbers are
// Windows' own, spelled out.
#include "textinput_logic.h"
#include <algorithm>
#include <cmath>

namespace cucu::textinput {

const char* endName(End e)
{
    switch (e) {
    case End::Mod: return "mod";
    case End::Replaced: return "another canvas began input";
    case End::FocusLost: return "focus left";
    case End::OutsideClick: return "click outside the canvas";
    case End::Deactivated: return "Cubase's window is no longer active";
    case End::Disabled: return "Cubase's window is disabled";
    case End::Menu: return "a menu opened";
    case End::Hidden: return "canvas hidden";
    case End::Gone: return "canvas detached";
    case End::Unloading: return "mod unloading";
    case End::Unbound: return "mod's class taken away";
    case End::Faulted: return "mod faulted";
    case End::Shutdown: return "core shutdown";
    }
    return "?";
}

EndPlan planEnd(End why, bool sinkFocused, bool rootUsable, bool canvasUsable)
{
    EndPlan p;
    // The mod's own end needs no word back; a class taken away or faulted has no code to hear it.
    p.notifyMod = why != End::Mod && why != End::Unbound && why != End::Faulted;
    p.park = why == End::Gone || why == End::Shutdown;
    if (!sinkFocused || why == End::Replaced) return p;   // Replaced: the next sink takes the focus at once
    if (why == End::Mod && canvasUsable && rootUsable) p.focus = FocusTo::Canvas;
    else if (rootUsable) p.focus = FocusTo::Root;
    return p;
}

FocusTo evictTo(bool rootUsable) { return rootUsable ? FocusTo::Root : FocusTo::Keep; }

bool traceHidesKey(const TraceKey& k)
{
    const uintptr_t vk = k.vk;
    if (k.typed) return true;
    // Alt + numpad digit, or with NumLock off the same keys as non-extended navigation keys (Clear, PgUp..Down, Ins, Del).
    bool numpad = (vk >= 0x60 && vk <= 0x69) ||
                  (!k.extended && (vk == 0x0C || (vk >= 0x21 && vk <= 0x28) || vk == 0x2D || vk == 0x2E));
    if (k.alt && !k.ctrl && numpad) return true;
    bool character = vk == 0x20 || (vk >= 0x30 && vk <= 0x39) || (vk >= 0x41 && vk <= 0x5A) || (vk >= 0x60 && vk <= 0x6F) ||
                     vk == 0x92 || (vk >= 0xBA && vk <= 0xC2) || (vk >= 0xDB && vk <= 0xDF) || vk == 0xE2;
    return character && k.ctrl == k.alt;                                // Ctrl alone or Alt alone: a shortcut, not text
}

bool clickEnds(bool onSink, bool onCanvas, bool sameRoot) { return !onSink && !onCanvas && sameRoot; }

bool tickEnds(const Health& h, End& why)
{
    if (!h.canvasAlive) why = End::Gone;
    else if (h.ownerFaulted) why = End::Faulted;
    else if (!h.canvasVisible) why = End::Hidden;
    else if (!h.rootEnabled) why = End::Disabled;
    else if (h.inMenu) why = End::Menu;
    else if (!h.foregroundOurs || !h.rootActive) why = End::Deactivated;
    else if (!h.sinkFocused) why = End::FocusLost;
    else return false;
    return true;
}

PxRect caretPx(float x, float y, float w, float h, float scale)
{
    if (!(scale > 0.1f)) scale = 1.f;
    PxRect r;
    r.x = (int)std::lround(x * scale);
    r.y = (int)std::lround(y * scale);
    r.w = std::max(1, (int)std::lround(w * scale));
    r.h = std::max(1, (int)std::lround(h * scale));
    return r;
}

int compositionPx(int caretW, float scale, int roomPx)
{
    if (!(scale > 0.1f)) scale = 1.f;
    int want = (int)std::lround(kCompositionDip * scale);
    int least = (int)std::lround(kCompositionMinDip * scale);
    return std::max({ caretW, least, std::min(want, roomPx) });
}

} // namespace cucu::textinput
