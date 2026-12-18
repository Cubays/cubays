#include "textmemo_logic.h"
#include <cmath>
#include <cstring>

namespace cucu::textmemo {

bool memoizable(const char16_t* text, size_t& len)
{
    len = 0;
    if (!text) return false;
    bool wide = false;
    size_t n = 0;
    for (; text[n]; ++n) {
        if (n >= kMaxTextLen) return false;
        wide |= text[n] >= 0x80;
    }
    len = n;
    return wide;
}

bool plausible(const FontId& font)
{
    if (!std::isfinite(font.size) || font.size < 1.f || font.size > 512.f) return false;
    if (font.nameLen == 0 || font.nameLen > kMaxFontName) return false;
    for (size_t i = 0; i < font.nameLen; ++i)
        if (font.name[i] < 0x20) return false;
    return true;
}

std::u16string makeKey(const FontId& font, const char16_t* text, size_t len)
{
    // [size bits (2 units)][flags][name length][name][text]: the fixed head keeps a name's end from running into the text.
    std::u16string k;
    k.reserve(4 + font.nameLen + len);
    uint32_t bits = 0;
    std::memcpy(&bits, &font.size, sizeof bits);
    k.push_back(static_cast<char16_t>(bits & 0xFFFF));
    k.push_back(static_cast<char16_t>(bits >> 16));
    k.push_back(static_cast<char16_t>(font.flags));
    k.push_back(static_cast<char16_t>(font.nameLen));
    k.append(font.name, font.nameLen);
    k.append(text, len);
    return k;
}

bool Table::find(const std::u16string& key, int& width) const
{
    auto it = map_.find(key);
    if (it == map_.end()) return false;
    width = it->second;
    return true;
}

bool Table::put(std::u16string key, int width)
{
    if (width <= 0) return false;
    if (map_.size() >= kMaxEntries || chars_ + key.size() > kMaxChars) {
        clear();
        ++clears_;
    }
    const size_t n = key.size();
    if (map_.emplace(std::move(key), width).second) chars_ += n;
    return true;
}

void Table::clear()
{
    map_.clear();
    chars_ = 0;
}

} // namespace cucu::textmemo
