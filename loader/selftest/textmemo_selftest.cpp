#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include "textmemo_logic.h"

namespace {

int g_checks = 0;
int g_failed = 0;

void check(bool ok, const char* expr, int line)
{
    ++g_checks;
    if (!ok) {
        ++g_failed;
        fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    }
}
#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

using namespace cucu::textmemo;

FontId font(const char16_t* name, float size, uint16_t flags)
{
    FontId f;
    f.size = size;
    f.flags = flags;
    f.nameLen = std::char_traits<char16_t>::length(name);
    std::memcpy(f.name, name, f.nameLen * sizeof(char16_t));
    return f;
}

// What the hook does around Cubase's measuring, with a counter for the calls that reach it.
int g_cubaseCalls = 0;
int memoized(Table& t, const FontId& f, const char16_t* text, int cubaseWidth)
{
    size_t len = 0;
    if (!memoizable(text, len) || !plausible(f)) {
        ++g_cubaseCalls;
        return cubaseWidth;
    }
    const std::u16string key = makeKey(f, text, len);
    int w = 0;
    if (t.find(key, w)) return w;
    ++g_cubaseCalls;
    t.put(key, cubaseWidth);
    return cubaseWidth;
}

} // namespace

int main()
{
    // 1. Which text is memoized: outside ASCII only (the Latin path is cheap), and not without end.
    {
        size_t n = 99;
        CHECK(!memoizable(nullptr, n) && n == 0);
        CHECK(!memoizable(u"", n) && n == 0);
        CHECK(!memoizable(u"Show all versions (12 more)", n));                      // ASCII: measured every time
        CHECK(memoizable(u"显示全部版本", n) && n == 6);
        CHECK(memoizable(u"v1.0.0  ·  installed", n) && n == 20);              // one character past ASCII is enough
        CHECK(memoizable(u"…", n) && n == 1);
        std::u16string longText(kMaxTextLen, u'中');
        CHECK(memoizable(longText.c_str(), n) && n == kMaxTextLen);
        longText.push_back(u'中');
        CHECK(!memoizable(longText.c_str(), n) && n == 0);
    }

    // 2. A key needs a sane font.
    {
        CHECK(plausible(font(u"Segoe UI", 12.f, 0)));
        CHECK(plausible(font(u"Microsoft Sans Serif", 9.5f, 5)));
        CHECK(!plausible(font(u"Segoe UI", 0.f, 0)));
        CHECK(!plausible(font(u"Segoe UI", -3.f, 0)));
        CHECK(!plausible(font(u"Segoe UI", 4096.f, 0)));
        CHECK(!plausible(font(u"Segoe UI", std::numeric_limits<float>::quiet_NaN(), 0)));
        CHECK(!plausible(font(u"Segoe UI", std::numeric_limits<float>::infinity(), 0)));
        CHECK(!plausible(font(u"", 12.f, 0)));
        FontId bad = font(u"Segoe UI", 12.f, 0);
        bad.name[3] = 0x07;
        CHECK(!plausible(bad));
        FontId tooLong = font(u"Segoe UI", 12.f, 0);
        tooLong.nameLen = kMaxFontName + 1;
        CHECK(!plausible(tooLong));
    }

    // 3. The key: font name, size, style bits and text each tell two measurements apart; equal inputs make equal keys.
    {
        const char16_t* t = u"更新日志";
        const std::u16string base = makeKey(font(u"Segoe UI", 12.f, 0), t, 4);
        CHECK(base == makeKey(font(u"Segoe UI", 12.f, 0), t, 4));
        CHECK(base != makeKey(font(u"Segoe UI", 13.f, 0), t, 4));
        CHECK(base != makeKey(font(u"Segoe UI", 12.f, 1), t, 4));
        CHECK(base != makeKey(font(u"Segoe UI Semibold", 12.f, 0), t, 4));
        CHECK(base != makeKey(font(u"Segoe UI", 12.f, 0), u"更新日志。", 5));
        CHECK(base != makeKey(font(u"Segoe UI", 12.f, 0), t, 3));                 // a prefix is another text
        // The end of the name never runs into the text: "ab" + "c.." and "a" + "bc.." differ.
        CHECK(makeKey(font(u"ab", 12.f, 0), u"c中", 2) != makeKey(font(u"a", 12.f, 0), u"bc中", 3));
        // Sizes that print alike but are not the same float are two fonts.
        CHECK(makeKey(font(u"Segoe UI", 12.f, 0), t, 4) != makeKey(font(u"Segoe UI", 12.01f, 0), t, 4));
    }

    // 4. The table: a width is kept by key; nothing measured (0 or less) is not kept.
    {
        Table tab;
        int w = 0;
        CHECK(!tab.find(u"k", w));
        CHECK(tab.put(u"k", 57));
        CHECK(tab.find(u"k", w) && w == 57);
        CHECK(!tab.put(u"z", 0));
        CHECK(!tab.put(u"z", -4));
        CHECK(!tab.find(u"z", w));
        CHECK(tab.size() == 1 && tab.chars() == 1);
        CHECK(tab.put(u"k", 99));                   // the first measurement stays
        CHECK(tab.find(u"k", w) && w == 57);
        tab.clear();
        CHECK(tab.size() == 0 && tab.chars() == 0 && !tab.find(u"k", w));
    }

    // 5. The bounds: a full table is emptied whole and keeps working (entries, then characters).
    {
        Table tab;
        int w = 0;
        for (size_t i = 0; i < kMaxEntries; ++i) CHECK(tab.put(std::u16string(1, char16_t(0x4E00 + (i % 5000))) + std::u16string(1, char16_t(i / 5000 + 1)), 10));
        CHECK(tab.size() == kMaxEntries && tab.clears() == 0);
        CHECK(tab.put(u"overflow", 11));
        CHECK(tab.clears() == 1 && tab.size() == 1 && tab.find(u"overflow", w) && w == 11);

        Table big;
        const std::u16string chunk(kMaxTextLen, u'中');
        size_t stored = 0;
        for (size_t i = 0; i < kMaxChars / kMaxTextLen + 3; ++i) {
            std::u16string k = chunk;
            k.push_back(char16_t(0x4E00 + i));
            big.put(std::move(k), 5);
            ++stored;
        }
        CHECK(big.clears() == 1 && big.chars() <= kMaxChars && big.size() < stored);
    }

    // 6. Around Cubase's measuring: a repeat is answered from the table; ASCII, a text too long and a bad font always go to Cubase.
    {
        Table tab;
        const FontId seg = font(u"Segoe UI", 12.f, 0);
        g_cubaseCalls = 0;
        CHECK(memoized(tab, seg, u"这是一行更新日志", 321) == 321 && g_cubaseCalls == 1);
        CHECK(memoized(tab, seg, u"这是一行更新日志", 999) == 321 && g_cubaseCalls == 1);     // answered from the table
        CHECK(memoized(tab, font(u"Segoe UI", 13.f, 0), u"这是一行更新日志", 400) == 400 && g_cubaseCalls == 2);   // another size: measured
        CHECK(memoized(tab, seg, u"这是一行更新", 280) == 280 && g_cubaseCalls == 3);          // a shorter prefix: measured
        CHECK(memoized(tab, seg, u"Latin only", 70) == 70 && g_cubaseCalls == 4);
        CHECK(memoized(tab, seg, u"Latin only", 71) == 71 && g_cubaseCalls == 5);               // never kept
        FontId broken = seg;
        broken.size = 0;
        CHECK(memoized(tab, broken, u"这是一行更新日志", 1) == 1 && g_cubaseCalls == 6);
        CHECK(memoized(tab, broken, u"这是一行更新日志", 2) == 2 && g_cubaseCalls == 7);
        CHECK(tab.size() == 3);
        CHECK(memoized(tab, seg, u"这是一行更新日志", 5) == 321 && g_cubaseCalls == 7);
    }

    printf("textmemo selftest: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
