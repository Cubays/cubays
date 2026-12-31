#pragma once
#include <string>
#include <vector>
#include <cubays/cubays.h>
#include "json.h"
#include "settinglist.h"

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

// A button of the mod was clicked: its subscribers hear of `key` like of a changed setting. One at a time per mod: while such a
// callback runs (it may hold a file dialog open) every further click is dropped. False: nothing was started. UI thread.
bool press(const std::string& modId, const std::string& key);

// The options of a live choice (mod.json "liveOptions", cubays.exp.settings). They outlive the load that supplied them, so the
// page of a mod that is switched off or reloaded keeps its list. UI thread.
bool takesOptions(const std::string& modId, const std::string& key);       // api.cpp: declared so in its mod.json
void setOptions(const std::string& modId, const std::string& key, std::vector<settinglist::Option> list);
const std::vector<settinglist::Option>& options(const std::string& modId, const std::string& key);

} // namespace cucu::modsettings
