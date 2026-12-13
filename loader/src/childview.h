#pragma once
#include <string>
#include <cubays/cubays.h>

namespace cucu::childview {

void start();
void shutdown();
void beginOwnerUnload(const std::string& owner);
void endOwnerUnload(const std::string& owner);
void cleanupOwner(const std::string& owner);
// A faulted mod: the windows of its child views and floating windows whose procedure lies in its image get their
// class's procedure (or the default one) back, so no core operation on them runs its code (UI thread; idempotent).
void quarantineOwner(const std::string& owner);
// A mod about to be freed (after cleanupOwner, before FreeLibrary): the windows left with a procedure in its image (on a
// frame that waits for a plug-in's dialog, W2b) get their class's or the default procedure, as quarantineOwner does.
void disarmOwnerImage(const std::string& owner, void* image);

CuChildView create(const std::string& owner, CuCanvas canvas, const CuChildViewDesc* desc);
void        destroy(CuChildView v);
void        setBounds(CuChildView v, CuRect dipRect);
void        setVisible(CuChildView v, int visible);
void        focus(CuChildView v);
void        attachCanvas(CuChildView v, CuCanvas canvas);
void        attachFloat(CuChildView v, CuFloatWindow w);

CuFloatWindow floatCreate(const std::string& owner, CuCanvas ownerCanvas, const CuFloatWindowDesc* desc);
void          floatDestroy(CuFloatWindow w);
void          floatShow(CuFloatWindow w, int show);
void          floatSetTitle(CuFloatWindow w, const char* utf8Title);
int           floatSetAlwaysOnTop(CuFloatWindow w, int on);
void*         floatHwnd(CuFloatWindow w);
CuCanvas      floatCanvas(CuFloatWindow w);          // the window's canvas, or null
CuFloatWindow canvasWindow(CuCanvas c);              // the window a window canvas belongs to, or null
int           canvasInActiveProject(CuCanvas c);     // 1 in the active project's project window, 0 in another's, -1 unknown

// The embed service (not part of the preview build): closes the embeds in a window canvas with the given CuEmbedEvent.
using EmbedCloseFn = void (*)(void* canvasHwnd, int reason);
void setEmbedCloser(EmbedCloseFn fn);
// ... and, right before a float window is destroyed, deals with the parked views (E3) whose root was that window.
using ParkedReapFn = void (*)(void* rootHwnd);
void setParkedReaper(ParkedReapFn fn);

// Editor windows (CU_FLOATWIN_EDITOR): the core closes them, and tells the mod (onDestroyed, canvas destroyed).
void onProjectChanged();     // the active project switched or closed
void closeEditorWindows();   // Cubase is shutting down
bool windowCloseDeferred(void* hwnd);   // the window the HWND is in waits for a dialog it owns before a core close (W2f: embed.cpp leaves its embeds to it)

} // namespace cucu::childview
