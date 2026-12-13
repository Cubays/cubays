#pragma once
// Skin extension for mods (CuHost.skinTemplateExtend / skinTemplateRemove / skinViewRegister / skinViewUnregister /
// valueSetText / colorSetPageRefresh, generation 4) and core template redirects (Settings > Mods). UI thread.
#include <string>
#include <cubays/cubays.h>

namespace cucu::skinext {

// Core lifecycle (UI thread).
void start();                                       // lateStart: install findTemplate + createViewFromNode hooks
void stop();                                        // runtimeStop (before stopMods): deactivate all view factories & redirects
void reinject();                                    // UIWizard::setDescription: re-merge active copies & empty view
void ownerUnloading(const std::string& owner);      // mods.cpp disconnect & unloadMod: drop owner's extensions & views
bool available();                                   // findTemplate hook installed
bool colorSetPageRefreshAvailable();                // Settings colour-set refresh symbols & vtable ready

// Core-internal registration (used by settings.cpp for Settings > Mods; owner = product::kId, composed first).
int  extendCore(const char* templateName, const char* anchor, int32_t where, const char* xml);
void removeCore(int handle);
bool isCoreActive(int handle);                      // true iff `handle` is still live on a redirected template

// CuHost generation-4 entry points (UI thread).
int  extend(const CuHost* self, const CuSkinExtension* ext);
void remove(const CuHost* self, int handle);
int  viewRegister(const CuHost* self, const char* name, CuSkinViewFactory fn, void* user);
void viewUnregister(const CuHost* self, int handle);
void valueSetText(CuController c, int tag, const char* utf8);
void colorSetPageRefresh(const CuHost* self);

} // namespace cucu::skinext
