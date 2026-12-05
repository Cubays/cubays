#pragma once
// Core service for embedding VST3 plug-in GUIs (VST2 gated off by default) inside
// a mod's Lower Zone canvas, and managing Lower Zone height requests.
// All calls run on Cubase's UI thread.
#include <string>
#include <cubays/cubays.h>

namespace cucu::embed {

void start();                                 // install hooks, register child classes & canvas hooks
bool available();                             // true when embedding symbols & safety hooks are active
bool zoneHeightAvailable();                   // true when Lower Zone height symbols & hooks are active
void shutdown();                              // Cubase exit: notify mods (CU_EMBED_CLOSED_SHUTDOWN) & restore heights
void cleanupOwner(const std::string& owner);  // mod unload / fault: silent teardown (a busy plug-in's view is parked) & release all height requests of `owner`
void cleanupAll();                            // final silent safety net after stopMods()
void onProjectChanged();                      // active project switched/closed: notify & tear down embeds
void closeUnderWindow(void* hwnd, CuEmbedEvent reason);   // the core closes a window canvas: its embeds (and those of canvases inside it) get `reason`, not CANVAS_HIDDEN (a busy plug-in's view is parked)
void tick();                                  // ~30 Hz safety net for live embeds & height requests

CuEmbed open(const std::string& owner, CuCanvas canvas, CuInsert insert,
             const CuEmbedDesc* desc, CuEmbedInfo* outInfo);
void    close(CuEmbed e, int reopenCubaseWindow);
void    setBounds(CuEmbed e, CuRect viewport, float scrollX, float scrollY);
void    setVisible(CuEmbed e, int visible);
int     getInfo(CuEmbed e, CuEmbedInfo* out);
int     checkSize(CuEmbed e, float* w, float* h);
int     resize(CuEmbed e, float w, float h, float* actualW, float* actualH);

int     zoneHeightRequest(const std::string& owner, CuCanvas canvas, float minCanvasHeight);
int     zoneHeightUpdate(int token, float minCanvasHeight);
int     zoneHeightRequestFlex(const std::string& owner, CuCanvas canvas, float need, float floor);
int     zoneHeightUpdateFlex(int token, float need, float floor);
int     insertEmbedded(CuInsert insert);        // 1 while any embed is open for `insert`
void    zoneHeightRelease(int token);
int     zoneHeightInfo(CuCanvas canvas, CuZoneHeightInfo* out);

} // namespace cucu::embed
