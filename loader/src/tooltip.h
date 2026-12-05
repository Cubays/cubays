#pragma once
#include <d2d1_1.h>
#include <dwrite_3.h>
#include <cubays/cubays.h>

namespace cucu {

class Canvas;

namespace tooltip {

// Sets or updates the hover tooltip for `canvas` (UTF-8; null or empty clears/hides).
// `anchorDip` is optional: when non-null, positions relative to that rect in canvas DIPs;
// when null, positions near the current cursor.
void set(Canvas* canvas, const char* utf8, const CuRect* anchorDip);

// Hides the tooltip if owned by `canvas` and suppresses re-pop on the same target
// until the target changes or the pointer leaves (called on click / wheel / key).
void dismiss(Canvas* canvas);

// Immediately clears and hides any tooltip owned by `canvas` (called on leave / hide /
// unbind / removed / dtor).
void clearForCanvas(Canvas* canvas);

// Periodic tick (~30 Hz, driven by Canvas's WM_TIMER) so delay timers advance cleanly
// even in scripted/offscreen mode and stale tooltips auto-hide when the cursor leaves.
void tick(Canvas* canvas);

// Destroys the shared tooltip window and releases D2D/DWrite resources (runtimeStop / exit).
void shutdown();

// Enables virtual overlay mode for scripted headless cubays-preview shots (no OS window;
// paintVirtualOverlay draws the active tooltip directly onto the canvas render target).
void setVirtualMode(bool on);
void paintVirtualOverlay(Canvas* canvas, ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush,
                         IDWriteFactory5* dw);

// Shared D2D/DWrite factory registration (called once by Canvas::initFactories).
void setFactories(ID2D1Factory* d2d, IDWriteFactory5* dw);

} // namespace tooltip

} // namespace cucu
