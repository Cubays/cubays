#pragma once
// Text input for fields a mod draws on a docked canvas (CuHost.canvasTextInput; contract and invariants I1-I8:
// text-input-focus-contract.md in the design notes). Cubase's main loop hands every key for a window under a Cubays canvas to
// its key commands before the canvas sees it, except when the focused window's class is "Edit"
// While a field shows its caret the core moves the keyboard focus to its own hidden
// sink window, registered locally under that class name (core-owned procedure, no system Edit, no buffer). The sink
// hands keys and text to the canvas class's key callback as the canvas would; no key goes on to Cubase while the field has
// input, as in Cubase's own text fields (2026-12-15). The core ends input on every exit path (focus moved, a click outside the canvas,
// deactivation, a modal dialog, the canvas hidden / detached / destroyed, the mod unloading / faulted, shutdown), tells
// the class focus(c, 0) and gives the focus back (canvas or Cubase's window, never taking the foreground).
// One state, UI thread only. Clicks are seen through keycmd's WH_GETMESSAGE hook (observe); no hook, window procedure
// or exception handler of a mod is involved.
#include <windows.h>
#include <string>
#include <cubays/cubays.h>

namespace cucu {
class Canvas;
}

namespace cucu::textinput {

void stop();                                 // keycmd::stop (runtimeStop): input ends (the class is told), the sink goes
void observe(const MSG& m);                  // keycmd's message hook: every message the UI thread removes from its queue
void ownerUnloading(const std::string& modId);   // before CubaysModExit (keycmd::ownerUnloading): its input ends, told

// CuHost.canvasTextInput: on = 1 begins input for `c` or moves its caret (caretDip in canvas DIPs, NULL keeps the last
// one), on = 0 ends it. 1 while input is on for `c`, 0 otherwise.
int api(CuCanvas c, int on, const CuRect* caretDip);

// ---- Canvas side (canvas.cpp)
bool holdsFocus(const Canvas* c);            // c's input is on and the sink has the focus: c counts as focused
bool isSinkOf(const Canvas* c, HWND h);      // h is the sink, working for c: c's WM_KILLFOCUS to it is no focus loss
bool returning(const Canvas* c);             // the core gives the focus from the sink back to c: its WM_SETFOCUS is no news
void canvasHidden(Canvas* c, bool going);    // c or an ancestor hidden; going: its window is about to be destroyed
void canvasUnbound(Canvas* c);               // c's class was taken away (Canvas::unbind)
void canvasUnfocused(Canvas* c);             // Cubase took its zone focus off c (IPlugView::onFocus(0)) while c's input is on
void canvasGone(Canvas* c);                  // ~Canvas
void canvasDpiChanged(Canvas* c);            // c's DPI changed (WM_DPICHANGED_AFTERPARENT): the sink is placed again

} // namespace cucu::textinput
