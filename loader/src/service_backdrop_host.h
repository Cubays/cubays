#pragma once
// What "cubays.exp.backdrop" asks of Cubase (service_backdrop_host.cpp): the views, their hooks and Cubase's own bitmaps.
// UI thread. A call that faults is caught, answers false / null and switches the host off: broken() stays true.
#include <memory>
#include <string>
#include <vector>
#include "service_backdrop_logic.h"

namespace cucu::service::backdrop {

struct View {
    void* p = nullptr;
    uint32_t kind = 0;                 // CU_BACKDROP_ARRANGE or CU_BACKDROP_KEY_EDITOR
};

struct Handlers {
    void (*gridPainted)(View view, void* port, const Rect& dirty);   // the grid is there, the events are not yet
    void (*scrolled)(void* scrollView);
    void (*viewGone)(void* view);                                    // still whole
};

bool resolveHost(std::string& why);    // checks everything below, hooks nothing
bool installHooks(const Handlers& h);  // once; false: none of them is in, the log says why
bool broken();

std::vector<View> openViews();         // of all windows of Cubase
// Is it a place for a picture: not the strip above the notes, not an editor inside the Project window.
bool shows(View view);
void* scrollViewOf(void* view);
bool visibleRect(void* view, Rect& out);                       // false also when nothing of it is on the screen
bool windowOrigin(void* view, double& x, double& y);           // the content's 0 in its window
void invalidate(void* view, const Rect& r);

double portScale(void* port);          // device pixels per logical one; 0: failed
struct Bitmap;
struct FreeBitmap { void operator()(Bitmap* b) const; };
using BitmapPtr = std::unique_ptr<Bitmap, FreeBitmap>;
// The bitmap of `l`: bw x bh device pixels, `px` (iw x ih, premultiplied BGRA) where it says, the rest empty.
BitmapPtr makeBitmap(const uint32_t* px, const Layout& l, double scale);
// Into l.rect of the layout it was made for, or stretched into another size.
void draw(void* port, const Bitmap& b, const Rect& dst, float opacity);

} // namespace cucu::service::backdrop
