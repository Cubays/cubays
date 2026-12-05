// Offline selftest of the mod.json "text" setting logic (settingtext.cpp). No Cubase. Exit code 0 = all passed.
#include <cstdio>
#include <string>
#include "settingtext.h"

using namespace cucu;
using namespace cucu::settingtext;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static json::Value entry(const std::string& text)
{
    json::Value v;
    std::string err;
    if (!json::parse(text, v, err)) std::printf("bad test json: %s\n", err.c_str());
    return v;
}

int main()
{
    std::string w;

    // declaration
    Decl d = parseDecl(entry(R"({"key":"cmd","type":"text","default":"claude"})"), w);
    CHECK(d.def == "claude" && d.maxLength == kDefaultMaxLength && w.empty());
    d = parseDecl(entry(R"({"key":"cmd","type":"text"})"), w);
    CHECK(d.def.empty() && w.empty());                                         // no default: ""
    d = parseDecl(entry(R"({"key":"cmd","type":"text","default":"  pwsh -NoLogo  ","maxLength":32})"), w);
    CHECK(d.def == "pwsh -NoLogo" && d.maxLength == 32 && w.empty());          // blanks trimmed silently
    d = parseDecl(entry(R"({"key":"cmd","type":"text","default":"abcdefgh","maxLength":4})"), w);
    CHECK(d.def == "abcd" && !w.empty());                                      // too long: cut, warned
    d = parseDecl(entry(R"({"key":"cmd","type":"text","default":"a\u0007b"})"), w);
    CHECK(d.def == "ab" && w.find("control") != std::string::npos);
    d = parseDecl(entry(R"({"key":"cmd","type":"text","default":42})"), w);
    CHECK(d.def.empty() && w.find("not text") != std::string::npos);
    for (const char* bad : { R"({"maxLength":0})", R"({"maxLength":2000})", R"({"maxLength":3.5})", R"({"maxLength":"9"})" }) {
        d = parseDecl(entry(bad), w);
        CHECK(d.maxLength == kDefaultMaxLength && w.find("maxLength") != std::string::npos);
    }
    d = parseDecl(entry(R"({"maxLength":1024,"default":"x"})"), w);
    CHECK(d.maxLength == 1024 && w.empty());

    // normalize: what the page and settingSet store
    CHECK(normalize("  claude  ", 256) == "claude");
    CHECK(normalize("a\tb\r\nc\x7f", 256) == "abc");
    CHECK(normalize("ab\xC3", 256) == "ab");                                   // cut-off sequence dropped
    CHECK(normalize("x\xC0\xAFy", 256) == "xy");                               // overlong form dropped
    CHECK(normalize("\xE4\xB8\xAD\xE6\x96\x87", 4) == "\xE4\xB8\xAD");         // cut on a character boundary
    CHECK(normalize("ab cd", 3) == "ab");                                      // and trimmed after the cut
    CHECK(normalize("", 8).empty());
    CHECK(normalize("a\xC2\x85" "b\xC2\x9F" "c\xC2\xA0", 256) == "abc\xC2\xA0");      // C1 dropped, U+00A0 kept
    CHECK(normalize("a\xE2\x80\xA8" "b\xE2\x80\xA9" "c\xE2\x80\xA6", 256) == "abc\xE2\x80\xA6");  // U+2028/9 dropped

    // effective: what settingGet returns for a declared text setting
    Decl c;
    c.def = "claude";
    c.maxLength = 16;
    std::string why, s;
    CHECK(effective(nullptr, c, &why) == "claude" && why.empty());             // missing: default, quiet
    s = "   ";
    CHECK(effective(&s, c, &why) == "claude" && why.empty());                  // empty: default, quiet
    s = " nosuchcmd-xyz ";
    CHECK(effective(&s, c, &why) == "nosuchcmd-xyz" && why.empty());           // any clean text is used as is
    s = "C:\\My Tools\\x y";                                                     // 15 bytes, inner blanks kept
    CHECK(effective(&s, c, &why) == s && why.empty());
    s = "\xE7\xBB\x88\xE7\xAB\xAF";
    CHECK(effective(&s, c, &why) == s && why.empty());                         // CJK is fine
    s = "line1\nline2";
    CHECK(effective(&s, c, &why) == "claude" && why.find("control") != std::string::npos);
    s = "next\xC2\x85line";
    CHECK(effective(&s, c, &why) == "claude" && why.find("control") != std::string::npos);   // C1 (NEL)
    s = "para\xE2\x80\xA9" "x";
    CHECK(effective(&s, c, &why) == "claude" && why.find("control") != std::string::npos);   // U+2029
    s = "bad\xFF";
    CHECK(effective(&s, c, &why) == "claude" && why.find("UTF-8") != std::string::npos);
    s = std::string(17, 'a');
    CHECK(effective(&s, c, &why) == "claude" && why.find("longer") != std::string::npos);
    s = std::string(16, 'a');
    CHECK(effective(&s, c, &why) == s && why.empty());
    s = "\xED\xA0\x80";
    CHECK(effective(&s, c, &why) == "claude" && !why.empty());                 // surrogate
    CHECK(effective(&s, c) == "claude");                                       // why is optional

    std::printf("settingtext selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
