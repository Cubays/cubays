#pragma once
// Pure logic of statePrint of core service "cubays.exp.plugins" (service_plugins.cpp): one number for a plug-in's state, and
// the name of the preset two instruments keep in it. No Cubase or Windows calls; exercised by
// loader/selftest/service_plugins_selftest.cpp.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>

namespace cucu::service::plugins::logic {

// The same bytes give the same number, here and in the next start of Cubase. Eight bytes a step: a state can have megabytes.
inline uint64_t printBytes(const uint8_t* p, size_t size, uint64_t h)
{
    constexpr uint64_t kMul = 0x9E3779B97F4A7C15ull;
    auto mix = [&h](uint64_t v) { h = (h ^ v) * kMul; h ^= h >> 32; };
    mix(size);
    for (; size >= 8; p += 8, size -= 8) { uint64_t v; std::memcpy(&v, p, 8); mix(v); }
    uint64_t rest = 0;
    if (size) std::memcpy(&rest, p, size);
    mix(rest);
    return h;
}
inline uint64_t statePrintOf(const uint8_t* comp, size_t compSize, const uint8_t* ctrl, size_t ctrlSize)
{
    const uint64_t h = printBytes(ctrl, ctrlSize, printBytes(comp, compSize, 14695981039346656037ull));
    return h ? h : 1;                                      // 0 says "none"
}

// The number each plug-in gave last. A number that is not the last one is worth a second look: `again` reads the state once more
// (0: it could not). True: the two differ with nothing done in between, the number says nothing about this plug-in; `print` is the
// later one then. It stays true until the plug-in gives the same number again.
class LastPrints {
public:
    template <class Again> bool unstable(uint64_t id, uint64_t& print, Again again)
    {
        const auto last = m_last.find(id);
        if (last != m_last.end() && last->second.print == print) return last->second.unstable = false;
        const uint64_t second = again();
        if (!second) return false;
        const bool differs = second != print || (last != m_last.end() && last->second.unstable);
        print = second;
        if (m_last.size() >= kMost) m_last.clear();        // ids of plug-ins that are gone stay in it
        m_last[id] = { print, differs };
        return differs;
    }
private:
    static constexpr size_t kMost = 4096;
    struct Last { uint64_t print; bool unstable; };
    std::unordered_map<uint64_t, Last> m_last;
};

// ------------------------------------------------------------------ a string of a JSON object
namespace json_scan {
inline void skipSpace(std::string_view s, size_t& at)
{
    while (at < s.size() && (s[at] == ' ' || s[at] == '\t' || s[at] == '\n' || s[at] == '\r')) ++at;
}
inline void putUtf8(std::string& out, uint32_t c)
{
    if (c < 0x80) out += static_cast<char>(c);
    else if (c < 0x800) { out += static_cast<char>(0xC0 | c >> 6); out += static_cast<char>(0x80 | (c & 63)); }
    else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | c >> 12); out += static_cast<char>(0x80 | (c >> 6 & 63)); out += static_cast<char>(0x80 | (c & 63));
    } else {
        out += static_cast<char>(0xF0 | c >> 18); out += static_cast<char>(0x80 | (c >> 12 & 63));
        out += static_cast<char>(0x80 | (c >> 6 & 63)); out += static_cast<char>(0x80 | (c & 63));
    }
}
inline bool hex4(std::string_view s, size_t at, uint32_t& v)
{
    if (at + 4 > s.size()) return false;
    v = 0;
    for (size_t i = at; i < at + 4; ++i) {
        const char c = s[i];
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return false;
        v = v * 16 + static_cast<uint32_t>(d);
    }
    return true;
}
// The string that begins at `at` (its opening quote); `out` may be null.
inline bool readString(std::string_view s, size_t& at, std::string* out)
{
    if (at >= s.size() || s[at] != '"') return false;
    for (++at; at < s.size(); ++at) {
        char c = s[at];
        if (c == '"') { ++at; return true; }
        if (c != '\\') { if (out) *out += c; continue; }
        if (++at >= s.size()) return false;
        c = s[at];
        if (c == 'u') {
            uint32_t v = 0, low = 0;
            if (!hex4(s, at + 1, v)) return false;
            at += 4;
            if (v >= 0xD800 && v < 0xDC00) {
                if (at + 2 < s.size() && s[at + 1] == '\\' && s[at + 2] == 'u' && hex4(s, at + 3, low) && low >= 0xDC00 && low < 0xE000) {
                    v = 0x10000 + ((v - 0xD800) << 10) + (low - 0xDC00);
                    at += 6;
                } else {
                    v = 0xFFFD;
                }
            } else if (v >= 0xDC00 && v < 0xE000) {
                v = 0xFFFD;
            }
            if (out) putUtf8(*out, v);
        } else if (out) {
            *out += c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == 'b' ? '\b' : c == 'f' ? '\f' : c;
        }
    }
    return false;
}
// The value at `at`, whatever it is; what is in it is not looked at beyond strings and brackets.
inline bool skipValue(std::string_view s, size_t& at)
{
    if (at < s.size() && s[at] == '"') return readString(s, at, nullptr);
    int depth = 0;
    while (at < s.size()) {
        const char c = s[at];
        if (c == '"') { if (!readString(s, at, nullptr)) return false; continue; }
        if (c == '{' || c == '[') ++depth;
        else if (c == '}' || c == ']') { if (depth == 0) return true; if (--depth == 0) { ++at; return true; } }
        else if (c == ',' && depth == 0) return true;
        ++at;
    }
    return false;
}
} // namespace json_scan

// The string `key` of the outermost object of `text`; the text is read only up to it. False: there is none, or the text is
// damaged before it.
inline bool jsonString(std::string_view text, std::string_view key, std::string& out)
{
    size_t at = 0;
    json_scan::skipSpace(text, at);
    if (at >= text.size() || text[at] != '{') return false;
    ++at;
    for (;;) {
        json_scan::skipSpace(text, at);
        std::string name;
        if (!json_scan::readString(text, at, &name)) return false;   // also the end of the object
        json_scan::skipSpace(text, at);
        if (at >= text.size() || text[at] != ':') return false;
        ++at;
        json_scan::skipSpace(text, at);
        if (name == key) {
            out.clear();
            return at < text.size() && text[at] == '"' && json_scan::readString(text, at, &out);
        }
        if (!json_scan::skipValue(text, at)) return false;
        json_scan::skipSpace(text, at);
        if (at >= text.size() || text[at] != ',') return false;
        ++at;
    }
}

// ------------------------------------------------------------------ the preset in a state
inline uint32_t be32At(std::string_view s, size_t at)
{
    uint32_t v = 0;
    for (size_t i = at; i < at + 4; ++i) v = v << 8 | static_cast<uint8_t>(s[i]);
    return v;
}

// Serum 2, controller state: "XferJson" and a NUL, the size of the text (8 bytes, the low one first), a JSON object.
inline bool serum2Preset(std::string_view ctrl, std::string& name)
{
    constexpr std::string_view kMagic("XferJson\0", 9);
    if (ctrl.size() < kMagic.size() + 8 || ctrl.substr(0, kMagic.size()) != kMagic) return false;
    uint64_t size = 0;
    for (size_t i = 8; i-- > 0;) size = size << 8 | static_cast<uint8_t>(ctrl[kMagic.size() + i]);
    const std::string_view rest = ctrl.substr(kMagic.size() + 8);
    if (size > rest.size()) return false;
    const std::string_view text = rest.substr(0, static_cast<size_t>(size));
    std::string product;
    return jsonString(text, "product", product) && product == "Serum2" && jsonString(text, "presetName", name);
}

// Vital, component state: a VST2 bank in a VST3 state ("VstW", the size of its header; "CcnK" ... "FBCh"), in it a JSON object.
inline bool vitalPreset(std::string_view comp, std::string& name)
{
    constexpr size_t kId = 16, kChunkSize = 156, kChunk = 160;
    if (comp.size() < 8 || comp.substr(0, 4) != "VstW") return false;
    const uint64_t start = 8ull + be32At(comp, 4);
    if (start + kChunk > comp.size()) return false;
    const std::string_view bank = comp.substr(static_cast<size_t>(start));
    if (bank.substr(0, 4) != "CcnK" || bank.substr(8, 4) != "FBCh" || bank.substr(kId, 4) != "Vita") return false;
    const uint32_t size = be32At(bank, kChunkSize);
    if (size > bank.size() - kChunk) return false;
    return jsonString(bank.substr(kChunk, size), "preset_name", name);
}

// The name of the preset the plug-in itself keeps in its state. False: it is none of the two, or keeps no name.
inline bool presetInState(std::string_view comp, std::string_view ctrl, std::string& name)
{
    return (serum2Preset(ctrl, name) || vitalPreset(comp, name)) && !name.empty();
}

} // namespace cucu::service::plugins::logic
