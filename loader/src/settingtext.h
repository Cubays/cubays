#pragma once
// Pure parts of the mod.json "text" setting type (api.cpp): the declaration, the stored text as mods read it and
// as the page / settingSet store it. No Cubase, no Windows calls: the core selftest (loader/selftest) runs them offline.
#include <cstddef>
#include <string>
#include "json.h"

namespace cucu::settingtext {

inline constexpr int kDefaultMaxLength = 256;    // bytes of UTF-8, when mod.json gives no "maxLength"
inline constexpr int kMaxMaxLength = 1024;       // largest "maxLength" a declaration may ask for

struct Decl {
    std::string def;                 // the declared default, already clean (may be "")
    int maxLength = kDefaultMaxLength;
};

// Reads "default" and "maxLength" of a text entry. Never fails: what is unusable is replaced and described in
// `warns` (one line each, for the loader's once-per-message log): a "maxLength" that is not a number in
// 1..kMaxMaxLength, a "default" that is not text or not clean (control characters, too long, bad UTF-8).
Decl parseDecl(const json::Value& entry, std::string& warns);

// Text as stored: control characters (below 0x20, 0x7F, U+0080..U+009F) and the line / paragraph separators
// U+2028 / U+2029 removed, broken UTF-8 removed, surrounding blanks trimmed,
// cut to `maxLength` bytes on a character boundary. "" means "use the default".
std::string normalize(const std::string& in, size_t maxLength);

// The value a mod reads. `stored` NULL = nothing stored. Surrounding blanks are trimmed; missing or empty text gives
// the default silently. Bad text (control characters, broken UTF-8, longer than maxLength) gives the default and
// `why` says what was wrong.
std::string effective(const std::string* stored, const Decl& d, std::string* why = nullptr);

} // namespace cucu::settingtext
