#pragma once
#include <string>
#include <cubays/cubays.h>
#include "json.h"

namespace cucu::modsettings {

// Strips NUL and XML 1.0 illegal control bytes (< 0x20 except \t, \n, \r) and
// truncates cleanly on a UTF-8 codepoint boundary to `maxBytes`.
std::string sanitizeText(const std::string& in, size_t maxBytes);

// User-change subscriptions (CuHost::settingSubscribe). The values themselves are stored and
// declared in api.cpp (settings\<modId>.json + the mod.json "settings" array); this is only the
// list of mods that asked to hear about a change made on the Settings > Mods page.
// `module` binds the subscription to the subscribing mod's live HMODULE so a retired generation
// can never execute inside freed memory after reload.
int  subscribe(const std::string& owner, void* module, CuSettingChangedFn fn, void* user);
void unsubscribe(int token);
void unsubscribeOwner(const std::string& owner);

// How many settings mod `modId` declares in its mod.json (re-read when the file changes). Any thread.
int declaredCount(const std::string& modId);

// Tells the mod's subscribers (on Cubase's UI thread, queued) that the user changed `key`.
void notify(const std::string& modId, const std::string& key);

} // namespace cucu::modsettings
