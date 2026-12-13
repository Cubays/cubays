#pragma once
#include <string>
#include <cubays/cubays.h>

namespace cucu::settings {

// Adds the loader's own category ("Mods") to Cubase's Settings dialog, right
// below "Key Commands":
//   * the preference node tree handed to the dialog is copied and gets a
//     category node, so Cubase's own selection / history / filter logic works;
//   * the three settings templates are rebuilt from the installed skin with the
//     extra nav tab + page and Cubase's template lookup is redirected to them;
//   * the page is the settings UI module's native page inside a host view of ours,
//     so it can be replaced while the dialog is open (fallback: the manager canvas
//     through Cubase's IPlugView wrapper).
// Every step degrades to "no Mods category" if a symbol or template is missing.
void prepare();        // runtimeStart: read the settings templates from skin.srf
void start();          // lateStart (UI thread, before hooks::enableAll)
void reinject();       // the skin description was swapped: add our templates again

// Who builds the page: the built-in UI module (hot-reloadable) registers here.
// Without a provider, or when it returns no view, the page is the manager canvas.
using PageCreateFn = CuView (*)(void* user);
using PageSyncFn = void (*)(void* user);
void setPageProvider(const std::string& owner, PageCreateFn create, PageSyncFn sync, void* user);
void dropPageProvider(const std::string& owner);   // its module unloads
void syncPage();                                   // the mod list changed
// The provider's page is out of date: rebuild it in place in every open Settings
// dialog (queued, runs as its own UI task). False when no page can be swapped (no
// dialog open, or live swap unavailable): the provider has to say "reopen Settings".
bool refreshPage();
// Shows one mod's section: the provider expands it and narrows the list to it (UI thread).
using PageFocusFn = void (*)(void* user, const char* modId);
void setPageFocus(const std::string& owner, PageFocusFn focus, void* user);
// Opens Cubase's Settings at the Mods page (or brings an open dialog there) and shows `modId`'s section. UI thread.
bool openAt(const std::string& modId);
// Refreshes Cubase's Settings project colour-set page (ColorSetPreferenceController::refresh 0x2E60070) via
// Preferences::Manager's preference tree; safe no-op when unreachable. UI thread.
bool colorSetPageRefreshAvailable();
bool refreshColorSetPage();

} // namespace cucu::settings
