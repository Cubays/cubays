#include <windows.h>
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>
#include "modtext_logic.h"

namespace cucu::modtext {

namespace {

bool startsWith(const std::string& s, const char* prefix)
{
    size_t n = strlen(prefix);
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

bool endsWith(const std::string& s, const char* suffix)
{
    size_t n = strlen(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

void replaceAll(std::string& s, const char* from, const char* to)
{
    size_t flen = strlen(from);
    size_t tlen = strlen(to);
    if (!flen) return;
    for (size_t p = 0; (p = s.find(from, p)) != std::string::npos; p += tlen)
        s.replace(p, flen, to);
}

std::string truncateUtf8(const std::string& s, size_t maxBytes)
{
    if (s.size() <= maxBytes) return s;
    size_t n = maxBytes;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) --n;
    return s.substr(0, n) + "\xE2\x80\xA6";   // …
}

bool decodeUtf8(const std::string& s, size_t& i, uint32_t& cp)
{
    if (i >= s.size()) return false;
    unsigned char c = (unsigned char)s[i];
    if (c < 0x80) { cp = c; ++i; return true; }
    int len = (c & 0xE0) == 0xC0 ? 2
            : (c & 0xF0) == 0xE0 ? 3
            : (c & 0xF8) == 0xF0 ? 4 : 1;
    if (len == 1 || i + (size_t)len > s.size()) { cp = c; ++i; return true; }
    uint32_t v = len == 2 ? (c & 0x1Fu) : len == 3 ? (c & 0x0Fu) : (c & 0x07u);
    for (int k = 1; k < len; ++k) {
        unsigned char t = (unsigned char)s[i + (size_t)k];
        if ((t & 0xC0) != 0x80) { cp = c; ++i; return true; }
        v = (v << 6) | (t & 0x3Fu);
    }
    cp = v;
    i += (size_t)len;
    return true;
}

void encodeUtf8(uint32_t cp, std::string& out)
{
    if (cp < 0x80) {
        out.push_back((char)cp);
    } else if (cp < 0x800) {
        out.push_back((char)(0xC0 | (cp >> 6)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back((char)(0xE0 | (cp >> 12)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    } else {
        out.push_back((char)(0xF0 | (cp >> 18)));
        out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    }
}

bool isCjkCore(uint32_t cp)
{
    return (cp >= 0x3400 && cp <= 0x4DBF) ||   // CJK Ext A
           (cp >= 0x4E00 && cp <= 0x9FFF) ||   // CJK Unified Ideographs
           (cp >= 0xF900 && cp <= 0xFAFF) ||   // CJK Compatibility Ideographs
           (cp >= 0x3040 && cp <= 0x30FF) ||   // Hiragana / Katakana
           (cp >= 0xAC00 && cp <= 0xD7AF);     // Hangul Syllables
}

bool isAnyCjk(uint32_t cp)
{
    return isCjkCore(cp) ||
           (cp >= 0x3000 && cp <= 0x303F) ||   // CJK Symbols and Punctuation
           (cp >= 0xFF00 && cp <= 0xFFEF);     // Halfwidth and Fullwidth Forms
}

bool isSpaceCp(uint32_t cp)
{
    return cp == ' ' || cp == '\t' || cp == '\r' || cp == '\n' ||
           cp == 0x00A0 || cp == 0x200B || cp == 0x3000;
}

bool isOpenPunct(uint32_t cp)
{
    switch (cp) {
    case '(': case '[': case '{':
    case 0xFF08: /* （ */ case 0x300A: /* 《 */ case 0x201C: /* “ */ case 0x2018: /* ‘ */
    case 0x3010: /* 【 */ case 0x300C: /* 「 */ case 0x300E: /* 『 */ case 0x3008: /* 〈 */
    case 0x3014: /* 〔 */
        return true;
    default:
        return false;
    }
}

bool isClosePunct(uint32_t cp)
{
    switch (cp) {
    case ')': case ']': case '}': case ',': case '.': case ';': case ':': case '!': case '?':
    case 0xFF09: /* ） */ case 0xFF0C: /* ， */ case 0x3002: /* 。 */ case 0x3001: /* 、 */
    case 0xFF1A: /* ： */ case 0xFF1B: /* ； */ case 0xFF01: /* ！ */ case 0xFF1F: /* ？ */
    case 0x300B: /* 》 */ case 0x201D: /* ” */ case 0x2019: /* ’ */ case 0x3011: /* 】 */
    case 0x300D: /* 」 */ case 0x300F: /* 』 */ case 0x3009: /* 〉 */ case 0x3015: /* 〕 */
    case 0x00B7: /* · */ case 0x2026: /* … */
        return true;
    default:
        return false;
    }
}

} // namespace

std::string localizeModError(const std::string& en, bool zh)
{
    if (!zh || en.empty()) return en;

    if (startsWith(en, "skin XML did not parse: "))
        return "\xE7\x9A\xAE\xE8\x82\xA4 XML \xE8\xA7\xA3\xE6\x9E\x90\xE5\xA4\xB1\xE8\xB4\xA5\xEF\xBC\x9A" + en.substr(24);
    if (startsWith(en, "cannot copy DLL (") && endsWith(en, ")"))
        return "\xE6\x97\xA0\xE6\xB3\x95\xE5\xA4\x8D\xE5\x88\xB6 DLL\xEF\xBC\x88\xE9\x94\x99\xE8\xAF\xAF\xE7\xA0\x81 " + en.substr(17, en.size() - 18) + "\xEF\xBC\x89";
    if (startsWith(en, "LoadLibrary failed "))
        return "\xE5\x8A\xA0\xE8\xBD\xBD DLL \xE5\xA4\xB1\xE8\xB4\xA5\xEF\xBC\x88LoadLibrary \xE9\x94\x99\xE8\xAF\xAF\xE7\xA0\x81 " + en.substr(19) + "\xEF\xBC\x89";
    if (en == "no CubaysModMain export")
        return "\xE7\xBC\xBA\xE5\xB0\x91 CubaysModMain \xE5\xAF\xBC\xE5\x87\xBA\xE5\x87\xBD\xE6\x95\xB0";
    if (startsWith(en, "built for host API ")) {
        size_t sep = en.find(", this Cubays has ");
        if (sep != std::string::npos) {
            std::string need = en.substr(19, sep - 19);
            std::string have = en.substr(sep + 18);
            return "\xE6\xAD\xA4 Mod \xE9\x9C\x80\xE8\xA6\x81\xE5\xAE\xBF\xE4\xB8\xBB API " + need +
                   "\xEF\xBC\x8C\xE5\xBD\x93\xE5\x89\x8D Cubays \xE4\xB8\xBA " + have;
        }
    }
    if (startsWith(en, "entry returned "))
        return "\xE5\x85\xA5\xE5\x8F\xA3\xE5\x87\xBD\xE6\x95\xB0\xE8\xBF\x94\xE5\x9B\x9E\xE9\x94\x99\xE8\xAF\xAF\xEF\xBC\x88" + en.substr(15) + "\xEF\xBC\x89";
    if (en == "mod installed hooks into Cubase; restart Cubase to reload it")
        return "\xE6\xAD\xA4 Mod \xE5\xB7\xB2\xE6\x8C\x82\xE9\x92\xA9 Cubase\xEF\xBC\x8C\xE8\xAF\xB7\xE9\x87\x8D\xE5\x90\xAF Cubase \xE4\xBB\xA5\xE9\x87\x8D\xE6\x96\xB0\xE5\x8A\xA0\xE8\xBD\xBD";
    if (en == "mod patched Cubase code; restart Cubase to reload it")
        return "\xE6\xAD\xA4 Mod \xE5\xB7\xB2\xE4\xBF\xAE\xE8\xA1\xA5 Cubase \xE4\xBB\xA3\xE7\xA0\x81\xEF\xBC\x8C\xE8\xAF\xB7\xE9\x87\x8D\xE5\x90\xAF Cubase \xE4\xBB\xA5\xE9\x87\x8D\xE6\x96\xB0\xE5\x8A\xA0\xE8\xBD\xBD";
    if (en == "busy (a mod callback is running); try again")
        return "\xE6\xAD\xA3\xE5\x9C\xA8\xE8\xBF\x90\xE8\xA1\x8C Mod \xE5\x9B\x9E\xE8\xB0\x83\xEF\xBC\x8C\xE8\xAF\xB7\xE7\xA8\x8D\xE5\x90\x8E\xE5\x86\x8D\xE8\xAF\x95";
    if (en == "mod left active code patches that could not be reverted; restart Cubase")
        return "\xE6\xAD\xA4 Mod \xE7\x95\x99\xE6\x9C\x89\xE6\x97\xA0\xE6\xB3\x95\xE6\x92\xA4\xE9\x94\x80\xE7\x9A\x84\xE4\xBB\xA3\xE7\xA0\x81\xE8\xA1\xA5\xE4\xB8\x81\xEF\xBC\x8C\xE8\xAF\xB7\xE9\x87\x8D\xE5\x90\xAF Cubase";
    if (en == "unknown mod")
        return "\xE6\x9C\xAA\xE7\x9F\xA5\xE7\x9A\x84 Mod";
    if (en == "Cubays is in safe mode: restart Cubase normally to run mods")
        return "Cubays \xE5\xA4\x84\xE4\xBA\x8E\xE5\xAE\x89\xE5\x85\xA8\xE6\xA8\xA1\xE5\xBC\x8F\xEF\xBC\x9A\xE6\xAD\xA3\xE5\xB8\xB8\xE9\x87\x8D\xE5\x90\xAF Cubase \xE5\x90\x8E\xE6\x89\x8D\xE4\xBC\x9A\xE8\xBF\x90\xE8\xA1\x8C Mod";
    if (en == "mod opted out of hot reload")
        return "\xE6\xAD\xA4 Mod \xE5\xB7\xB2\xE5\x85\xB3\xE9\x97\xAD\xE7\x83\xAD\xE9\x87\x8D\xE8\xBD\xBD";
    if (en == "changed on disk; restart Cubase to load the new version")
        return "\xE7\xA3\x81\xE7\x9B\x98\xE4\xB8\x8A\xE7\x9A\x84\xE6\x96\x87\xE4\xBB\xB6\xE5\xB7\xB2\xE6\x9B\xB4\xE6\x94\xB9\xEF\xBC\x8C\xE8\xAF\xB7\xE9\x87\x8D\xE5\x90\xAF Cubase \xE4\xBB\xA5\xE5\x8A\xA0\xE8\xBD\xBD\xE6\x96\xB0\xE7\x89\x88\xE6\x9C\xAC";

    // Fault reasons from runtime.cpp: localize the prose framing while keeping technical addresses intact.
    std::string out = en;
    if (startsWith(out, "crashed in "))
        out.replace(0, 11, "\xE5\xB4\xA9\xE6\xBA\x83\xE4\xBA\x8E ");
    else if (startsWith(out, "under its "))
        out.replace(0, 10, "\xE5\x9C\xA8\xE5\x85\xB6\xE5\x9B\x9E\xE8\xB0\x83 ");
    replaceAll(out, " (a host call it made)", "\xEF\xBC\x88\xE5\x85\xB6\xE8\xB0\x83\xE7\x94\xA8\xE7\x9A\x84\xE5\xAE\xBF\xE4\xB8\xBB\xE6\x8E\xA5\xE5\x8F\xA3\xEF\xBC\x89");
    replaceAll(out, " (passed on: Cubase's unstable mode is not available in this Cubase build)",
               "\xEF\xBC\x88\xE5\xB7\xB2\xE7\xBB\xA7\xE7\xBB\xAD\xE4\xBC\xA0\xE9\x80\x92\xEF\xBC\x9A\xE5\xBD\x93\xE5\x89\x8D Cubase \xE7\x89\x88\xE6\x9C\xAC\xE4\xB8\x8D\xE6\x94\xAF\xE6\x8C\x81\xE4\xB8\x8D\xE7\xA8\xB3\xE5\xAE\x9A\xE7\x8A\xB6\xE6\x80\x81\xEF\xBC\x89");
    replaceAll(out, " inside Cubase's UpdateHandler lock (passed on)",
               "\xEF\xBC\x88\xE4\xBD\x8D\xE4\xBA\x8E Cubase UpdateHandler \xE9\x94\x81\xE5\x86\x85\xEF\xBC\x8C\xE5\xB7\xB2\xE7\xBB\xA7\xE7\xBB\xAD\xE4\xBC\xA0\xE9\x80\x92\xEF\xBC\x89");
    replaceAll(out, " with a loader lock held (passed on)",
               "\xEF\xBC\x88\xE6\x8C\x81\xE6\x9C\x89\xE5\x8A\xA0\xE8\xBD\xBD\xE5\x99\xA8\xE9\x94\x81\xEF\xBC\x8C\xE5\xB7\xB2\xE7\xBB\xA7\xE7\xBB\xAD\xE4\xBC\xA0\xE9\x80\x92\xEF\xBC\x89");
    replaceAll(out, " - in Cubase code, so Cubase was put into its unstable mode: save, then restart Cubase",
               "\xE2\x80\x94\xE2\x80\x94\xE5\x8F\x91\xE7\x94\x9F\xE5\x9C\xA8 Cubase \xE4\xBB\xA3\xE7\xA0\x81\xE4\xB8\xAD\xEF\xBC\x8C" "Cubase \xE5\xB7\xB2\xE8\xBF\x9B\xE5\x85\xA5\xE4\xB8\x8D\xE7\xA8\xB3\xE5\xAE\x9A\xE7\x8A\xB6\xE6\x80\x81\xEF\xBC\x9A\xE8\xAF\xB7\xE4\xBF\x9D\xE5\xAD\x98\xE5\x90\x8E\xE9\x87\x8D\xE5\x90\xAF Cubase");
    return out;
}

std::string formatZonePlaceholder(const std::string& displayName, const std::string& errorEn, bool zh)
{
    std::string name = displayName.empty() ? "mod" : displayName;
    if (errorEn.empty()) {
        return zh
            ? name + " \xE6\x9C\xAA\xE5\x8A\xA0\xE8\xBD\xBD\xEF\xBC\x88\xE5\xB7\xB2\xE5\x81\x9C\xE7\x94\xA8\xE3\x80\x81\xE6\xAD\xA3\xE5\x9C\xA8\xE9\x87\x8D\xE6\x96\xB0\xE5\x8A\xA0\xE8\xBD\xBD\xE6\x88\x96\xE5\x8A\xA0\xE8\xBD\xBD\xE5\xA4\xB1\xE8\xB4\xA5\xEF\xBC\x8C\xE8\xA7\x81\xE2\x80\x9C\xE8\xAE\xBE\xE7\xBD\xAE > Mods\xE2\x80\x9D\xEF\xBC\x89"
            : name + " is not loaded (disabled, reloading or failed - see Settings > Mods)";
    }
    std::string err = truncateUtf8(localizeModError(errorEn, zh), 140);
    return zh
        ? name + " \xE6\x9C\xAA\xE5\x8A\xA0\xE8\xBD\xBD\xEF\xBC\x9A" + err + "\xEF\xBC\x88\xE8\xA7\x81\xE2\x80\x9C\xE8\xAE\xBE\xE7\xBD\xAE > Mods\xE2\x80\x9D\xEF\xBC\x89"
        : name + " is not loaded: " + err + " (see Settings > Mods)";
}

std::string prepareBlockText(const std::string& utf8)
{
    if (utf8.empty()) return utf8;
    std::vector<uint32_t> cps;
    cps.reserve(utf8.size());
    bool hasCjk = false;
    for (size_t i = 0; i < utf8.size();) {
        uint32_t cp = 0;
        decodeUtf8(utf8, i, cp);
        if (isAnyCjk(cp)) hasCjk = true;
        cps.push_back(cp);
    }
    if (!hasCjk || cps.size() < 2) return utf8;

    std::string out;
    out.reserve(utf8.size() + cps.size() * 3);
    for (size_t i = 0; i < cps.size(); ++i) {
        if (i > 0) {
            uint32_t prev = cps[i - 1];
            uint32_t cur = cps[i];
            if (!isSpaceCp(prev) && !isSpaceCp(cur) && !isOpenPunct(prev) && !isClosePunct(cur)) {
                bool wantBreak = isCjkCore(prev) || isCjkCore(cur) ||
                                 (isClosePunct(prev) && prev >= 0x80) ||
                                 (isOpenPunct(cur) && cur >= 0x80);
                if (wantBreak) out += "\xE2\x80\x8B";   // U+200B zero-width space
            }
        }
        encodeUtf8(cps[i], out);
    }
    return out;
}

std::wstring foldForSearch(const std::string& utf8)
{
    if (utf8.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), w.data(), n);
    for (wchar_t& ch : w) {
        if (ch >= 0xFF01 && ch <= 0xFF5E) ch = (wchar_t)(ch - 0xFEE0);   // full-width ASCII -> half-width
    }
    CharLowerBuffW(w.data(), (DWORD)w.size());
    return w;
}

std::vector<std::wstring> splitSearchTokens(const std::wstring& foldedQuery)
{
    std::vector<std::wstring> tokens;
    auto isSep = [](wchar_t ch) {
        return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n' ||
               ch == 0x00A0 || ch == 0x200B || ch == 0x3000;
    };
    size_t i = 0, n = foldedQuery.size();
    while (i < n) {
        while (i < n && isSep(foldedQuery[i])) ++i;
        size_t start = i;
        while (i < n && !isSep(foldedQuery[i])) ++i;
        if (i > start) tokens.push_back(foldedQuery.substr(start, i - start));
    }
    return tokens;
}

bool searchMatches(const std::string& name, const std::string& author,
                   const std::string& id, const std::string& description,
                   const std::string& query)
{
    auto tokens = splitSearchTokens(foldForSearch(query));
    if (tokens.empty()) return true;
    std::wstring hay = foldForSearch(name + "\n" + author + "\n" + id + "\n" + description);
    for (const auto& tok : tokens) {
        if (hay.find(tok) == std::wstring::npos) return false;
    }
    return true;
}

std::string formatModCount(size_t shown, size_t total, bool filtered, bool zh)
{
    if (!filtered) {
        return zh ? std::to_string(total) + " / " + std::to_string(total)
                  : std::to_string(total) + " / " + std::to_string(total);
    }
    return std::to_string(shown) + " / " + std::to_string(total);
}

} // namespace cucu::modtext
