#pragma once
// A mod's settings file, settings\<id>.json: flat, key -> text (api.cpp). The reading and writing of that file, and the
// restore of the declared keys (Settings > Mods > Restore defaults). No Cubase, no logging: the core selftest runs it offline.
#include <map>
#include <set>
#include <string>
#include <vector>

namespace cucu::settingsfile {

enum class Load {
    Ok,           // read (an empty or blank file reads as no values)
    Missing,      // no file yet: no values
    Unopenable,   // the file exists but cannot be opened
    NotObject,    // the file is not a JSON object
};
inline bool usable(Load l) { return l == Load::Ok || l == Load::Missing; }

// Strings, booleans and numbers come back as the text a mod reads; an array or object value is not a setting and is left out.
Load load(const std::wstring& path, std::map<std::string, std::string>& out);

// Writes the whole file next to itself and swaps it in (a crash mid-write never leaves half a file). A swap refused for a moment
// is tried again (replacefile.h). False: the file is unchanged.
bool save(const std::wstring& path, const std::map<std::string, std::string>& values);

enum class Restore {
    Nothing,      // none of the keys is stored: nothing written
    Restored,     // the stored ones were removed; the file was written
    Unreadable,   // the file cannot be read as an object: left untouched, never overwritten
    WriteFailed,  // the file could not be replaced: unchanged
};

// Removes `keys` from the file, so each reads as its declared default again (and follows a later change of the default); every
// other key is written back as it was. `removed` (optional) gets the keys that were stored.
Restore removeKeys(const std::wstring& path, const std::set<std::string>& keys, std::vector<std::string>* removed = nullptr);

} // namespace cucu::settingsfile
