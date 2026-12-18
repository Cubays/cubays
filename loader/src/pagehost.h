#pragma once

// Live-swappable hosts for the native Mods page (the UI module's skin view). Cubase builds a Settings category page
// once and keeps it until the dialog closes, and a zone tab keeps its view until the zone is rebuilt, so a page handed
// to Cubase directly can never change. Instead Cubase gets a host view of ours with the page inside; when the UI module
// reloads or the mod list changes, the page inside is replaced (UView insertView / removeView) and Cubase never
// notices. Each surface (Settings > Mods, the Mods zone tab) has its own hosts and its own page source. UI thread.
namespace cucu::pagehost {

enum Surface { kSettings = 0, kZone = 1, kSurfaces = 2 };

// Builds a fresh page for `surface` (null: none now).
using SourceFn = void* (*)(int surface);
void setSource(int surface, SourceFn fn);

void prepare();          // symbols and the host template; idempotent (wrap prepares on first use too)
void reinject();         // the skin description was swapped: add the host template again

// The view to hand Cubase for `page`: a host with the page inside, or the page itself when live swap is unavailable.
// Either way the view is resizable in both directions.
void* wrap(int surface, void* page);
// Replaces the page inside every live host of `surface` with a fresh one from its source. Queued: runs as its own UI
// task, never inside the source's callbacks or the old page's event handling. False when no host of `surface` is live.
bool swapAll(int surface, const char* why);
// Hosts Cubase has let go of (Settings closed, a zone tab's view removed): released, which frees their page.
void prune();
// The provider of `surface` is about to unregister (the zone tab): our reference on every host of the surface goes back now,
// so none outlives the registration; Cubase drops the host with its own. Unregistering frees the Cubase creator that listens
// to each view it was given, without detaching it and with viewRemoved never following: zonetab.cpp takes that listener off
// the hosts first (detachCreator), then calls this.
void dropAll(int surface);
bool held(int surface, void* view);  // `view` is a host of `surface` that still has our reference, so it is alive
bool live(int surface);  // a host of `surface` is on screen (prunes first)

} // namespace cucu::pagehost
