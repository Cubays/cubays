#pragma once
// The pure part of the text-width memo (textmemo.cpp): which text is memoized, the key of one measurement and the bounded table.
// No Cubase and no Windows here: the selftest runs it offline.
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>

namespace cucu::textmemo {

// What decides a width: the font (name, size, style bits: Cubase makes one native text format per triple) and the text. The
// format itself is not part of the key: every font setter drops the font's format when a field changes, so the format a font holds
// always belongs to its current name, size and style bits.
constexpr size_t kMaxFontName = 63;
struct FontId {
    float size = 0;
    uint16_t flags = 0;
    size_t nameLen = 0;
    char16_t name[kMaxFontName + 1] = {};
};

constexpr size_t kMaxTextLen = 2048;     // longer text is measured every time (a line of a page is a few hundred characters)
constexpr size_t kMaxEntries = 16384;
constexpr size_t kMaxChars = 4u << 20;   // key characters kept (about 8 MB)

// True when `text` (UTF-16, NUL-terminated) is worth a memo entry: it has a character outside ASCII (such text takes
// DirectWrite's font fallback path, ten times dearer than Latin text) and is at most kMaxTextLen long. `len` = its length.
bool memoizable(const char16_t* text, size_t& len);

// True when `font` can be a key: a finite size in a sane range and a name that is there.
bool plausible(const FontId& font);

std::u16string makeKey(const FontId& font, const char16_t* text, size_t len);

// A bounded table of widths by key. Not thread-safe: the caller locks. A full table is emptied whole (the next page build
// refills it): no entry order to keep, nothing to go stale.
class Table {
public:
    bool find(const std::u16string& key, int& width) const;
    // False for a width <= 0 (not a measurement): nothing is stored. A key that is in the table keeps its first width.
    bool put(std::u16string key, int width);
    void clear();
    size_t size() const { return map_.size(); }
    size_t chars() const { return chars_; }
    uint64_t clears() const { return clears_; }

private:
    std::unordered_map<std::u16string, int> map_;
    size_t chars_ = 0;
    uint64_t clears_ = 0;
};

} // namespace cucu::textmemo
