#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include "hooks.h"
#include "log.h"
#include "runtime.h"
#include "symbols.h"
#include "textmemo.h"
#include "textmemo_logic.h"

// Cubase measures every line it breaks and every title it trims with DirectWrite: one text layout per measurement. For text
// outside ASCII each layout goes through the font fallback (Segoe UI has no CJK glyphs), about 0.3 ms instead of 0.02. A page
// with a few hundred such lines (the Mods page: its changelogs) makes three thousand measurements, a second of work, and Cubase
// builds the page again each time its tab is shown. A width is a function of the font and the text alone (see below), so a
// repeat is answered from a table and only a text seen for the first time is measured.
namespace cucu::textmemo {

namespace {

// int DrawDevice::measureText(font, const char16_t* text) (0x38F6180). `font` is the font object: size float at +0, style bits
// uint16 at +4, name FString at +0x18, the native text format Cubase keeps for it at +0x30 (made by its first measurement from
// Cubase's cache: a bounded LRU of one format per name, size and style; an evicted format is made again at another address).
// The width is the native format's (graphics2d.dll, DWFontFace): CreateTextLayout(text, the format's IDWriteTextFormat, maximum
// extents that are constants) and GetMetrics' widthIncludingTrailingWhitespace, rounded up. The IDWriteTextFormat is made from
// the family name, weight (style bit 0), italic (bit 1), the size and a fixed locale; no display scale, DPI or device state is
// read on that path. So the width is decided by the name, size, style bits and text, and the key holds exactly those. Every
// setter of the font (name 0x38F6EA0, size 0x38F6F30, style 0x38F6F90, 0x38F6110, 0x38F6DA0) releases the cached format when a
// field changes, so the format a font holds always belongs to its current fields; the size setter passes the value through a
// global scale callback before storing it, so a change of Cubase's scale or font shows as another size or name, another key:
// nothing answers for it from an old entry.
// When the native format cannot be made, or the layout fails, Cubase returns an estimate (length * size): without a format
// after the call the answer is not kept, and a width of 0 or less is never stored.
using MeasureFn = int(__fastcall*)(void* font, const char16_t* text);
MeasureFn g_orig = nullptr;
std::atomic<bool> g_active{ false };
bool g_verify = false;               // CUBAYS_DIAG=1: every answer from the table is also measured and compared

int g_offSize = -1, g_offFlags = -1, g_offName = -1, g_offFormat = -1, g_offStrBuf = -1, g_offStrFlags = -1;
int g_headBytes = 0;                 // how much of the font object the key reads

LoaderMutex g_mx;                    // the hook may run on any thread
Table g_table;

// Totals for the log (start to stop) and the current burst (reported by the ticker once the calls pause).
std::atomic<uint64_t> g_hits{ 0 }, g_misses{ 0 }, g_missUs{ 0 }, g_verified{ 0 }, g_mismatches{ 0 };
std::atomic<uint64_t> g_burstHits{ 0 }, g_burstMisses{ 0 }, g_burstMissUs{ 0 }, g_lastCallMs{ 0 };
int g_ticker = 0;

constexpr uint64_t kBurstGapMs = 250;       // calls this far apart are two bursts
constexpr uint64_t kLogBurstUs = 100000;    // a burst that measured at least this long is logged (every one with CUBAYS_DIAG=1)

uint64_t nowUs()
{
    static const double perUs = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return double(f.QuadPart) / 1e6;
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return uint64_t(double(c.QuadPart) / perUs);
}

const void* readFormat(const void* font)
{
    const void* format = nullptr;
    if (!font || !hooks::safeCopy(static_cast<const char*>(font) + g_offFormat, &format, sizeof format)) return nullptr;
    return format;
}

bool readFont(const void* font, FontId& id)
{
    unsigned char head[0x80];
    if (!font || g_headBytes <= 0 || g_headBytes > (int)sizeof head) return false;
    if (!hooks::safeCopy(font, head, (size_t)g_headBytes)) return false;
    float size = 0;
    uint16_t flags = 0;
    uint32_t strFlags = 0;
    uintptr_t buf = 0;
    memcpy(&size, head + g_offSize, sizeof size);
    memcpy(&flags, head + g_offFlags, sizeof flags);
    memcpy(&buf, head + g_offName + g_offStrBuf, sizeof buf);
    memcpy(&strFlags, head + g_offName + g_offStrFlags, sizeof strFlags);
    const size_t len = strFlags & 0x3FFFFFFF;
    if (!(strFlags & 0x40000000) || !buf || len == 0 || len > kMaxFontName) return false;   // not a wide name: not the layout expected
    if (!hooks::safeCopy(reinterpret_cast<const void*>(buf), id.name, len * sizeof(char16_t))) return false;
    id.size = size;
    id.flags = flags;
    id.nameLen = len;
    return plausible(id);
}

// CUBAYS_DIAG=1: measure again what the table answered and compare (the proof that nothing it holds went stale).
void verify(void* font, const char16_t* text, size_t len, const FontId& id, int memoized)
{
    const int fresh = g_orig(font, text);
    g_verified.fetch_add(1, std::memory_order_relaxed);
    if (fresh == memoized) return;
    if (g_mismatches.fetch_add(1, std::memory_order_relaxed) < 8)
        CU_LOGW("text memo: MISMATCH, the memo said %d, Cubase measures %d (%zu characters, font \"%.*ls\" size %.2f style %u)", memoized,
                fresh, len, (int)id.nameLen, reinterpret_cast<const wchar_t*>(id.name), (double)id.size, (unsigned)id.flags);
}

int __fastcall hkMeasure(void* font, const char16_t* text)
{
    if (!g_active.load(std::memory_order_relaxed)) return g_orig(font, text);
    size_t len = 0;
    FontId id;
    if (!memoizable(text, len) || !readFont(font, id)) return g_orig(font, text);
    g_lastCallMs.store(GetTickCount64(), std::memory_order_relaxed);
    std::u16string key = makeKey(id, text, len);
    {
        std::lock_guard<LoaderMutex> l(g_mx);
        int w = 0;
        if (g_table.find(key, w)) {
            g_hits.fetch_add(1, std::memory_order_relaxed);
            g_burstHits.fetch_add(1, std::memory_order_relaxed);
            if (g_verify) verify(font, text, len, id, w);
            return w;
        }
    }
    const uint64_t t0 = nowUs();
    const int w = g_orig(font, text);
    const uint64_t us = nowUs() - t0;
    g_misses.fetch_add(1, std::memory_order_relaxed);
    g_missUs.fetch_add(us, std::memory_order_relaxed);
    g_burstMisses.fetch_add(1, std::memory_order_relaxed);
    g_burstMissUs.fetch_add(us, std::memory_order_relaxed);
    // No native format after the call: Cubase estimated, which is not the width, so it is not kept.
    if (!readFormat(font)) return w;
    std::lock_guard<LoaderMutex> l(g_mx);
    g_table.put(std::move(key), w);
    return w;
}

// Once the calls pause: one log line for a burst that measured for long (the first time a page with CJK text is built).
void tick()
{
    if (!g_burstHits.load(std::memory_order_relaxed) && !g_burstMisses.load(std::memory_order_relaxed)) return;
    if (GetTickCount64() - g_lastCallMs.load(std::memory_order_relaxed) < kBurstGapMs) return;
    const uint64_t hits = g_burstHits.exchange(0), misses = g_burstMisses.exchange(0), us = g_burstMissUs.exchange(0);
    if (us < kLogBurstUs && !diagEnabled()) return;
    size_t entries = 0;
    {
        std::lock_guard<LoaderMutex> l(g_mx);
        entries = g_table.size();
    }
    CU_LOGI("text memo: %llu measurements of non-ASCII text, %llu answered from the memo, %llu measured (%llu ms); %zu in the memo",
            (unsigned long long)(hits + misses), (unsigned long long)hits, (unsigned long long)misses, (unsigned long long)(us / 1000),
            entries);
}

} // namespace

bool start()
{
    if (!sym::trusted()) {
        CU_LOGW("text memo: off (the symbol map is not this build's): non-ASCII text widths are measured every time");
        return false;
    }
    const uintptr_t target = sym::get("DrawDevice::measureText");
    g_offSize = sym::off("DrawFont.size");
    g_offFlags = sym::off("DrawFont.flags");
    g_offName = sym::off("DrawFont.name");
    g_offFormat = sym::off("DrawFont.format");
    g_offStrBuf = sym::off("FString.buffer");
    g_offStrFlags = sym::off("FString.flags");
    if (!target || g_offSize < 0 || g_offFlags < 0 || g_offName < 0 || g_offFormat < 0 || g_offStrBuf < 0 || g_offStrFlags < 0) {
        CU_LOGW("text memo: off (DrawDevice::measureText or the font layout is not mapped): non-ASCII text widths are measured every time");
        return false;
    }
    g_headBytes = std::max({ g_offSize + 4, g_offFlags + 2, g_offName + g_offStrBuf + 8, g_offName + g_offStrFlags + 4 });
    if (!hooks::install(target, (void*)&hkMeasure, (void**)&g_orig, "DrawDevice::measureText")) {
        CU_LOGW("text memo: off (the hook did not take): non-ASCII text widths are measured every time");
        return false;
    }
    g_verify = diagEnabled();
    g_active.store(true, std::memory_order_relaxed);
    if (!g_ticker) g_ticker = addTicker(&tick, "text memo");
    CU_LOGI("text memo: DrawDevice::measureText hooked%s", g_verify ? " (checking every answer against a fresh measurement)" : "");
    return true;
}

void stop()
{
    g_active.store(false, std::memory_order_relaxed);
    if (g_ticker) { removeTicker(g_ticker); g_ticker = 0; }
    const uint64_t hits = g_hits.load(), misses = g_misses.load(), us = g_missUs.load();
    if (hits || misses)
        CU_LOGI("text memo: %llu measurements of non-ASCII text, %llu answered from the memo, %llu measured (%llu ms; about %llu ms saved)",
                (unsigned long long)(hits + misses), (unsigned long long)hits, (unsigned long long)misses, (unsigned long long)(us / 1000),
                (unsigned long long)(misses ? hits * (us / misses) / 1000 : 0));
    if (g_verify)
        CU_LOGI("text memo: %llu answers checked against a fresh measurement, %llu differed", (unsigned long long)g_verified.load(),
                (unsigned long long)g_mismatches.load());
    std::lock_guard<LoaderMutex> l(g_mx);
    g_table.clear();
}

} // namespace cucu::textmemo
