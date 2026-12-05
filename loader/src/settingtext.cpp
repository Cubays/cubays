#include "settingtext.h"

namespace cucu::settingtext {

namespace {

// Length of the UTF-8 sequence starting at s[i] (1..4), or 0 when it is broken (bad lead or continuation byte,
// overlong form, surrogate, beyond U+10FFFF, cut off at the end).
size_t utf8Len(const std::string& s, size_t i)
{
    unsigned char c = (unsigned char)s[i];
    if (c < 0x80) return 1;
    size_t len = c >= 0xF0 && c <= 0xF4 ? 4 : c >= 0xE0 ? (c <= 0xEF ? 3 : 0) : c >= 0xC2 ? 2 : 0;
    if (!len || i + len > s.size()) return 0;
    for (size_t k = 1; k < len; ++k)
        if (((unsigned char)s[i + k] & 0xC0) != 0x80) return 0;
    unsigned char c1 = (unsigned char)s[i + 1];
    if (c == 0xE0 && c1 < 0xA0) return 0;              // overlong
    if (c == 0xED && c1 >= 0xA0) return 0;             // UTF-16 surrogate
    if (c == 0xF0 && c1 < 0x90) return 0;              // overlong
    if (c == 0xF4 && c1 >= 0x90) return 0;             // beyond U+10FFFF
    return len;
}

// The n-byte character at s[i] is a control or line break: C0, DEL, C1 (U+0080..U+009F) or U+2028 / U+2029.
bool isControl(const std::string& s, size_t i, size_t n)
{
    unsigned char c = (unsigned char)s[i];
    if (n == 1) return c < 0x20 || c == 0x7F;
    if (n == 2) return c == 0xC2 && (unsigned char)s[i + 1] <= 0x9F;
    return n == 3 && c == 0xE2 && (unsigned char)s[i + 1] == 0x80 &&
           ((unsigned char)s[i + 2] == 0xA8 || (unsigned char)s[i + 2] == 0xA9);
}

bool isBlank(char c) { return c == ' ' || c == '\t'; }

std::string trim(const std::string& s)
{
    size_t b = 0, e = s.size();
    while (b < e && isBlank(s[b])) ++b;
    while (e > b && isBlank(s[e - 1])) --e;
    return s.substr(b, e - b);
}

// Why `text` (already trimmed) is not usable as it is; "" when it is.
std::string problem(const std::string& text, size_t maxLength)
{
    for (size_t i = 0; i < text.size();) {
        unsigned char c = (unsigned char)text[i];
        if (c < 0x20 || c == 0x7F) return "has control characters";
        size_t n = utf8Len(text, i);
        if (!n) return "is not valid UTF-8";
        if (isControl(text, i, n)) return "has control characters";
        i += n;
    }
    if (text.size() > maxLength) return "is longer than " + std::to_string(maxLength) + " bytes";
    return {};
}

} // namespace

std::string normalize(const std::string& in, size_t maxLength)
{
    std::string clean;
    clean.reserve(in.size());
    for (size_t i = 0; i < in.size();) {
        size_t n = utf8Len(in, i);
        if (!n) { ++i; continue; }                      // broken byte: dropped
        if (isControl(in, i, n)) { i += n; continue; }
        clean.append(in, i, n);
        i += n;
    }
    clean = trim(clean);
    if (clean.size() > maxLength) {
        size_t cut = maxLength;
        while (cut > 0 && ((unsigned char)clean[cut] & 0xC0) == 0x80) --cut;
        clean = trim(clean.substr(0, cut));
    }
    return clean;
}

Decl parseDecl(const json::Value& e, std::string& warns)
{
    Decl d;
    warns.clear();
    auto warn = [&](const std::string& w) { warns += (warns.empty() ? "" : "\n") + w; };
    const json::Value& ml = e["maxLength"];
    if (!ml.isNull()) {
        if (ml.kind == json::Value::Num && ml.n >= 1 && ml.n <= kMaxMaxLength && ml.n == (double)(int)ml.n)
            d.maxLength = (int)ml.n;
        else
            warn("maxLength is not a whole number in 1.." + std::to_string(kMaxMaxLength) + " - using " +
                 std::to_string(kDefaultMaxLength));
    }
    const json::Value& def = e["default"];
    if (def.kind == json::Value::Str) {
        std::string t = trim(def.s);
        std::string why = problem(t, (size_t)d.maxLength);
        d.def = normalize(t, (size_t)d.maxLength);
        if (!why.empty()) warn("default " + why + " - using \"" + d.def + "\"");
    } else if (!def.isNull()) {
        warn("default is not text - using \"\"");
    }
    return d;
}

std::string effective(const std::string* stored, const Decl& d, std::string* why)
{
    if (why) why->clear();
    if (!stored) return d.def;
    std::string t = trim(*stored);
    if (t.empty()) return d.def;
    std::string p = problem(t, (size_t)d.maxLength);
    if (!p.empty()) {
        if (why) *why = p;
        return d.def;
    }
    return t;
}

} // namespace cucu::settingtext
