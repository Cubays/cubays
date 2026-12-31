#pragma once
#include <cstdint>
#include <string>
#include <cubays/cubays.h>

// The Cubays host tabs in Cubase's Lower Zone, Right Zone and the Left Zone's Inspector and
// Channel columns: each zone has an independent sub-tab strip with its mod tabs (overflow:
// wheel, step arrows, scrollbar, » menu; drag to reorder; right-click opens 设置标签 / Set up Tabs).
// Lower Zone host tab is always registered; the others appear on demand when at least one
// mod tab is assigned to that zone and disappear when the last one leaves.
// Prefs: %APPDATA%\Cubays\tabs.json (top-level = Lower Zone; "rightZone", "leftZone",
// "channelZone" = the others).
namespace cucu {

class Canvas;

namespace tabhost {

void lightChanged(uint32_t zone, const std::string& id, int32_t light);
void start();                                                  // load tabs.json, register Lower Zone host
void shutdown();                                               // process exit: close popups, drop child canvases
void changed(uint32_t zone = CU_ZONE_LOWER);                   // tab list or state in `zone` changed
void dropTab(uint32_t zone, const std::string& id);            // destroy strip canvases of this tab in `zone`
bool wantsNative(uint32_t zone, const std::string& id);        // popped out in `zone` (tabs.json)

// The header of Cubase's palette popup (PopupPaletteFrame, reference 2.11 b): title tab, double rule and the
// close cross, drawn by the caller's paint over a body filled with BACKGROUND (corner radius kPaletteRad;
// the caller strokes the frame with POPUP_BORDER). `closeR` is the cross's rect, `closeHot` its hover state.
constexpr float kPaletteRad = 6, kPaletteHead = 36;
void paintPaletteHeader(Canvas* k, const char* title, CuRect closeR, bool closeHot);

// A raised text button on the popup body (zone level; Cubase's Show All / Reset All): hover +5 %, pressed = surface
// + 25 %, text 80 %, disabled text dimmed.
void paintPaletteButton(Canvas* k, CuRect r, const char* text, bool enabled, bool hot, bool pressed);

} // namespace tabhost
} // namespace cucu
