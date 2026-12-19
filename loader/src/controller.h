#pragma once
#include <string>
#include <cubays/cubays.h>

namespace cucu::ctrl {

CuController create(const CuControllerClass& cls, const std::string& owner);
// Mod unloaded: its controllers stay alive inside Cubase views but stop calling it.
void   killOwner(const std::string& owner);
void   release(CuController c);
void*  native(CuController c);          // UValueContainer*
void*  user(CuController c);
int    addValue(CuController c, int tag, const char* name);
int    addString(CuController c, int tag, const char* name);   // text value (text-search / text-entry)
int    addInt(CuController c, int tag, const char* name, int min, int max);   // ranged integer (value-box, radio-group)
int    addInt(CuController c, int tag, const char* name, int32_t minVal, int32_t maxVal, int32_t defVal);
int    addScroll(CuController c, int tag, const char* name);   // a scroll view's position (scroll-view vertical-value)
std::string getString(CuController c, int tag);                // UTF-8
void   setString(CuController c, int tag, const std::string& utf8);
int    getInt(CuController c, int tag);
void   setInt(CuController c, int tag, int v);

// --- Step 2 skin service helper (custom-step2) ---
// Validates `c` against live controllers (g_all) and returns the raw Binding::Value* for `tag` (any value subclass),
// or nullptr if `c` is stale/dead or `tag` is unknown. UI thread.
void*  liveValue(CuController c, int tag);

} // namespace cucu::ctrl
