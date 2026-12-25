// Offline check of cubays.exp.image: the reader (service_image_logic.cpp), the pictures' owners and worker
// (service_image_store.cpp) and the Windows decoders (service_image_wic.cpp). Every file is made here; no Cubase.
// "cubays-image-selftest.exe fuzz <n> [seed]" runs only the random damage, n variants per kind; "long" the long loop
// and the files that take the reader longest.
#include <windows.h>
#include <wincodec.h>
#include <winioctl.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <new>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include <cubays/service_image.h>
#include "miniz.h"
#include "service_image_store.h"
#include "service_image_wic.h"

// Memory that runs out on request: allocation number g_failFrom up to before g_failTo fails, counted on one side: the
// first thread's, or everyone else's (the worker).
std::atomic<bool> g_failArmed{ false }, g_failOnMain{ false };
std::atomic<int> g_allocs{ 0 }, g_failFrom{ 0 }, g_failTo{ 0 };
const DWORD g_mainThread = GetCurrentThreadId();
bool allocationFails()
{
    if (!g_failArmed || (GetCurrentThreadId() == g_mainThread) != g_failOnMain) return false;
    const int n = g_allocs++;
    return n >= g_failFrom && n < g_failTo;
}
#ifndef CU_IMAGE_TEST_OWN_NEW   // a checking allocator is linked in and asks allocationFails() itself
void* operator new(size_t n)
{
    void* p = allocationFails() ? nullptr : malloc(n ? n : 1);
    if (!p) throw std::bad_alloc();
    return p;
}
void operator delete(void* p) noexcept { free(p); }
void operator delete(void* p, size_t) noexcept { free(p); }
#endif

namespace {

using namespace cucu::image;
using Bytes = std::vector<uint8_t>;

int g_checks = 0;
int g_failed = 0;
bool g_noWebp = false;                  // no decoder on this Windows: what needs it was skipped

void check(bool ok, const char* expr, int line)
{
    ++g_checks;
    if (!ok) {
        ++g_failed;
        printf("FAIL line %d: %s\n", line, expr);
    }
}
#define CHECK(x) check(static_cast<bool>(x), #x, __LINE__)

// --- making files -------------------------------------------------------------------------------------------------------

void be32(Bytes& b, uint32_t v) { for (int s = 24; s >= 0; s -= 8) b.push_back((uint8_t)(v >> s)); }
void be16(Bytes& b, uint32_t v) { b.push_back((uint8_t)(v >> 8)); b.push_back((uint8_t)v); }
void le(Bytes& b, uint32_t v, int n) { for (int i = 0; i < n; ++i) b.push_back((uint8_t)(v >> (8 * i))); }
void add(Bytes& b, const Bytes& v) { b.insert(b.end(), v.begin(), v.end()); }
void text(Bytes& b, const char* s) { while (*s) b.push_back((uint8_t)*s++); }

void chunk(Bytes& b, const char* type, const Bytes& data)
{
    be32(b, (uint32_t)data.size());
    const size_t at = b.size();
    text(b, type);
    add(b, data);
    be32(b, (uint32_t)mz_crc32(MZ_CRC32_INIT, b.data() + at, b.size() - at));
}
Bytes zip(const Bytes& raw)
{
    mz_ulong n = mz_compressBound((mz_ulong)raw.size());
    Bytes out(n);
    mz_compress(out.data(), &n, raw.data(), (mz_ulong)raw.size());
    out.resize(n);
    return out;
}
Bytes pngStart() { return { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 }; }
Bytes ihdr(uint32_t w, uint32_t h, int depth = 8, int color = 6, int interlace = 0)
{
    Bytes b;
    be32(b, w);
    be32(b, h);
    for (int v : { depth, color, 0, 0, interlace }) b.push_back((uint8_t)v);
    return b;
}
// w * h pixels 0xAARRGGBB as unfiltered RGBA rows, zipped
Bytes rgba(uint32_t w, uint32_t h, const std::function<uint32_t(uint32_t, uint32_t)>& px)
{
    Bytes r;
    for (uint32_t y = 0; y < h; ++y) {
        r.push_back(0);
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t c = px(x, y);
            for (int s : { 16, 8, 0, 24 }) r.push_back((uint8_t)(c >> s));
        }
    }
    return zip(r);
}
Bytes flat(uint32_t w, uint32_t h, uint32_t c) { return rgba(w, h, [c](uint32_t, uint32_t) { return c; }); }
Bytes png(const Bytes& head, const Bytes& idat, const std::function<void(Bytes&)>& before = {})
{
    Bytes b = pngStart();
    chunk(b, "IHDR", head);
    if (before) before(b);
    chunk(b, "IDAT", idat);
    chunk(b, "IEND", {});
    return b;
}

struct Fc { uint32_t w, h, x, y, num, den; int dispose, blend; Bytes data; };
Bytes fctl(uint32_t seq, const Fc& f)
{
    Bytes b;
    for (uint32_t v : { seq, f.w, f.h, f.x, f.y }) be32(b, v);
    be16(b, f.num);
    be16(b, f.den);
    b.push_back((uint8_t)f.dispose);
    b.push_back((uint8_t)f.blend);
    return b;
}
Bytes apng(uint32_t w, uint32_t h, const std::vector<Fc>& frames, uint32_t says = 0, bool ownStill = false)
{
    Bytes b = pngStart(), actl;
    chunk(b, "IHDR", ihdr(w, h));
    be32(actl, says ? says : (uint32_t)frames.size());
    be32(actl, 0);
    chunk(b, "acTL", actl);
    if (ownStill) chunk(b, "IDAT", flat(w, h, 0xFF00FF00));
    uint32_t seq = 0;
    for (size_t i = 0; i < frames.size(); ++i) {
        chunk(b, "fcTL", fctl(seq++, frames[i]));
        if (!i && !ownStill) { chunk(b, "IDAT", frames[i].data); continue; }
        Bytes d;
        be32(d, seq++);
        add(d, frames[i].data);
        chunk(b, "fdAT", d);
    }
    chunk(b, "IEND", {});
    return b;
}

struct Gf { uint32_t x, y, w, h, cs; int dispose, clear; std::vector<uint8_t> px; bool interlaced = false; };
Bytes gifData(const std::vector<uint8_t>& px, bool growing)   // two-bit pixels
{
    Bytes bits;
    uint32_t acc = 0, have = 0;
    auto put = [&](uint32_t c, uint32_t n) { acc |= c << have; for (have += n; have >= 8; have -= 8, acc >>= 8) bits.push_back((uint8_t)acc); };
    uint32_t next = 6, n = 3;
    put(4, 3);
    for (size_t i = 0; i < px.size(); ++i) {
        if (!growing && i && i % 2 == 0) { put(4, 3); }
        put(px[i], n);
        if (growing && i && next < 4096 && ++next == 1u << n && n < 12) ++n;   // the reader adds an entry per code
    }
    put(5, n);
    if (have) bits.push_back((uint8_t)acc);
    Bytes b{ 2 };
    for (size_t i = 0; i < bits.size(); i += 255) {
        const size_t k = (std::min<size_t>)(255, bits.size() - i);
        b.push_back((uint8_t)k);
        b.insert(b.end(), bits.begin() + i, bits.begin() + i + k);
    }
    b.push_back(0);
    return b;
}
// The way every real encoder writes: the longest string that is already known, then a new one.
Bytes gifStrings(const std::vector<uint8_t>& px)
{
    Bytes bits;
    uint32_t acc = 0, have = 0;
    auto put = [&](uint32_t c, uint32_t n) { acc |= c << have; for (have += n; have >= 8; have -= 8, acc >>= 8) bits.push_back((uint8_t)acc); };
    std::map<std::pair<uint32_t, uint8_t>, uint32_t> known;    // string + pixel -> string
    uint32_t next = 6, n = 3, now = px[0];
    put(4, 3);
    for (size_t i = 1; i < px.size(); ++i) {
        if (const auto it = known.find({ now, px[i] }); it != known.end()) { now = it->second; continue; }
        put(now, n);
        if (next < 4096) {
            known[{ now, px[i] }] = next;
            if (next++ == 1u << n && n < 12) ++n;
        } else {
            put(4, n);
            known.clear();
            next = 6;
            n = 3;
        }
        now = px[i];
    }
    put(now, n);
    if (next == 1u << n && n < 12) ++n;
    put(5, n);
    if (have) bits.push_back((uint8_t)acc);
    Bytes b{ 2 };
    for (size_t i = 0; i < bits.size(); i += 255) {
        const size_t k = (std::min<size_t>)(255, bits.size() - i);
        b.push_back((uint8_t)k);
        b.insert(b.end(), bits.begin() + i, bits.begin() + i + k);
    }
    b.push_back(0);
    return b;
}
enum GifCodes { kSingle, kGrowing, kStrings };
Bytes gif(uint32_t w, uint32_t h, const std::vector<Gf>& frames, GifCodes codes = kSingle)
{
    Bytes b;
    text(b, "GIF89a");
    le(b, w, 2);
    le(b, h, 2);
    for (uint8_t v : { 0x91, 0, 0, /* black, red, green, blue */ 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255 }) b.push_back(v);
    for (const Gf& f : frames) {
        for (uint8_t v : { 0x21, 0xF9, 4, f.dispose << 2 | (f.clear >= 0 ? 1 : 0) }) b.push_back(v);
        le(b, f.cs, 2);
        b.push_back((uint8_t)(f.clear >= 0 ? f.clear : 0));
        b.push_back(0);
        b.push_back(0x2C);
        for (uint32_t v : { f.x, f.y, f.w, f.h }) le(b, v, 2);
        b.push_back(f.interlaced ? 0x40 : 0);
        add(b, codes == kStrings ? gifStrings(f.px) : gifData(f.px, codes == kGrowing));
    }
    b.push_back(0x3B);
    return b;
}

// 4 x 2, lossless: two frames of an animation made by libwebp (Pillow): opaque red, then a half transparent blue 2 x 2 at
// (2, 0) laid over it; and a still picture of one colour with alpha 128.
const Bytes kWebpStill = {
    0x52, 0x49, 0x46, 0x46, 0x1C, 0x00, 0x00, 0x00, 0x57, 0x45, 0x42, 0x50, 0x56, 0x50, 0x38, 0x4C, 0x10, 0x00, 0x00, 0x00,
    0x2F, 0x03, 0x40, 0x00, 0x10, 0x07, 0x50, 0xE4, 0x28, 0x59, 0x01, 0x03, 0x11, 0xD1, 0xFF, 0x00 };
const Bytes kWebpAnim = {
    0x52, 0x49, 0x46, 0x46, 0x84, 0x00, 0x00, 0x00, 0x57, 0x45, 0x42, 0x50, 0x56, 0x50, 0x38, 0x58, 0x0A, 0x00, 0x00, 0x00,
    0x12, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x01, 0x00, 0x00, 0x41, 0x4E, 0x49, 0x4D, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x41, 0x4E, 0x4D, 0x46, 0x28, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00,
    0x00, 0x01, 0x00, 0x00, 0x32, 0x00, 0x00, 0x00, 0x56, 0x50, 0x38, 0x4C, 0x0F, 0x00, 0x00, 0x00, 0x2F, 0x03, 0x40, 0x00,
    0x00, 0x07, 0x10, 0xFD, 0x8F, 0xFE, 0x07, 0x22, 0xA2, 0xFF, 0x01, 0x00, 0x41, 0x4E, 0x4D, 0x46, 0x28, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x64, 0x00, 0x00, 0x00, 0x56, 0x50, 0x38, 0x4C,
    0x0F, 0x00, 0x00, 0x00, 0x2F, 0x01, 0x40, 0x00, 0x10, 0x07, 0x10, 0xD1, 0xFF, 0x02, 0x06, 0x22, 0xA2, 0xFF, 0x01, 0x00 };

// What follows the size of the only chunk of a 4 x 2 still picture, lossy, one red (Pillow).
const Bytes kVp8 = {
    0x90, 0x01, 0x00, 0x9D, 0x01, 0x2A, 0x04, 0x00, 0x02, 0x00, 0x01, 0x40, 0x26, 0x25, 0xA0, 0x02, 0x74, 0xBA, 0x00, 0x03,
    0x98, 0x00, 0xFE, 0xF1, 0x4D, 0xAF, 0xE2, 0xDA, 0x47, 0x42, 0x99, 0x0F, 0xFE, 0xF1, 0x9F, 0xFF, 0x71, 0x9F, 0xFF, 0x71,
    0x9F, 0xFC, 0x88, 0x00, 0x00, 0x00 };
const Bytes kVp8l(kWebpStill.begin() + 20, kWebpStill.end());

// A WebP file of chunks, each made by riff(). Several of them in a row: just add them up.
Bytes riff(const char* type, const Bytes& data = {})
{
    Bytes b;
    text(b, type);
    le(b, (uint32_t)data.size(), 4);
    add(b, data);
    if (data.size() & 1) b.push_back(0);
    return b;
}
Bytes operator+(Bytes a, const Bytes& b) { add(a, b); return a; }
Bytes times(size_t n, const Bytes& b) { Bytes a; while (n--) add(a, b); return a; }
Bytes webp(const Bytes& chunks) { Bytes w; text(w, "WEBP"); add(w, chunks); return riff("RIFF", w); }
Bytes vp8x(uint8_t flags) { return riff("VP8X", { flags, 0, 0, 0, 3, 0, 0, 1, 0, 0 }); }      // 4 x 2
Bytes anmf(const Bytes& chunks) { return riff("ANMF", Bytes{ 0, 0, 0, 0, 0, 0, 3, 0, 0, 1, 0, 0, 50, 0, 0, 0 } + chunks); }
const Bytes kAlph(1 + 4 * 2, 0x00);                                       // its alpha, as plain bytes: all transparent
const Bytes kNotes = riff("EXIF", { 'I', 'I', 42, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0 }) + riff("XMP ", { '<', 'x', '/', '>', ' ' });

// A flat grey baseline JPEG, w x h, its three colours in `passes`; `sampling` of the first colour.
Bytes jpegPasses(uint32_t w, uint32_t h, const std::vector<Bytes>& passes, uint8_t sampling = 0x11)
{
    Bytes b{ 0xFF, 0xD8 };
    auto seg = [&](uint8_t m, const Bytes& d) { b.push_back(0xFF); b.push_back(m); be16(b, (uint32_t)d.size() + 2); add(b, d); };
    seg(0xDB, Bytes{ 0 } + Bytes(64, 1));
    Bytes sof{ 8 };
    be16(sof, h);
    be16(sof, w);
    seg(0xC0, sof + Bytes{ 3, 1, sampling, 0, 2, 0x11, 0, 3, 0x11, 0 });
    for (uint8_t table : { 0x00, 0x10 }) seg(0xC4, Bytes{ table, 1 } + Bytes(16, 0));      // one code of one bit: 0
    const uint32_t mw = 8 * (sampling >> 4), mh = 8 * (sampling & 15), units = ((w + mw - 1) / mw) * ((h + mh - 1) / mh);
    for (const Bytes& pass : passes) {
        Bytes sos{ (uint8_t)pass.size() };
        uint32_t blocks = 0;
        for (uint8_t c : pass) {
            sos.push_back(c);
            sos.push_back(0);
            blocks += units * (c == 1 ? (sampling >> 4) * (sampling & 15) : 1);
        }
        seg(0xDA, sos + Bytes{ 0, 63, 0 });
        b.resize(b.size() + (blocks * 2 + 7) / 8);
    }
    b.push_back(0xFF);
    b.push_back(0xD9);
    return b;
}

// 24 x 16, grey 200 with a square of 40 in the top left corner, progressive; 8 x 8, red as ink (CMYK). Made by libjpeg (Pillow).
const Bytes kJpegProgressive = {
    0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x4A, 0x46, 0x49, 0x46, 0x00, 0x01, 0x01, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00,
    0xFF, 0xDB, 0x00, 0x43, 0x00, 0x03, 0x02, 0x02, 0x03, 0x02, 0x02, 0x03, 0x03, 0x03, 0x03, 0x04, 0x03, 0x03, 0x04, 0x05,
    0x08, 0x05, 0x05, 0x04, 0x04, 0x05, 0x0A, 0x07, 0x07, 0x06, 0x08, 0x0C, 0x0A, 0x0C, 0x0C, 0x0B, 0x0A, 0x0B, 0x0B, 0x0D,
    0x0E, 0x12, 0x10, 0x0D, 0x0E, 0x11, 0x0E, 0x0B, 0x0B, 0x10, 0x16, 0x10, 0x11, 0x13, 0x14, 0x15, 0x15, 0x15, 0x0C, 0x0F,
    0x17, 0x18, 0x16, 0x14, 0x18, 0x12, 0x14, 0x15, 0x14, 0xFF, 0xC2, 0x00, 0x0B, 0x08, 0x00, 0x10, 0x00, 0x18, 0x01, 0x01,
    0x11, 0x00, 0xFF, 0xC4, 0x00, 0x16, 0x00, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x07, 0x08, 0xFF, 0xDA, 0x00, 0x08, 0x01, 0x01, 0x00, 0x00, 0x00, 0x01, 0x84, 0xED, 0x60, 0xFF,
    0xC4, 0x00, 0x14, 0x10, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x20, 0xFF, 0xDA, 0x00, 0x08, 0x01, 0x01, 0x00, 0x01, 0x05, 0x02, 0x5F, 0xFF, 0xC4, 0x00, 0x14, 0x10, 0x01, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0xFF, 0xDA, 0x00, 0x08, 0x01, 0x01,
    0x00, 0x06, 0x3F, 0x02, 0x5F, 0xFF, 0xC4, 0x00, 0x14, 0x10, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0xFF, 0xDA, 0x00, 0x08, 0x01, 0x01, 0x00, 0x01, 0x3F, 0x21, 0x5F, 0xFF, 0xDA,
    0x00, 0x08, 0x01, 0x01, 0x00, 0x00, 0x00, 0x10, 0x83, 0xFF, 0xC4, 0x00, 0x14, 0x10, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0xFF, 0xDA, 0x00, 0x08, 0x01, 0x01, 0x00, 0x01, 0x3F,
    0x10, 0x5F, 0xFF, 0xD9 };
const Bytes kJpegInk = {
    0xFF, 0xD8, 0xFF, 0xEE, 0x00, 0x0E, 0x41, 0x64, 0x6F, 0x62, 0x65, 0x00, 0x64, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xDB,
    0x00, 0x43, 0x00, 0x03, 0x02, 0x02, 0x03, 0x02, 0x02, 0x03, 0x03, 0x03, 0x03, 0x04, 0x03, 0x03, 0x04, 0x05, 0x08, 0x05,
    0x05, 0x04, 0x04, 0x05, 0x0A, 0x07, 0x07, 0x06, 0x08, 0x0C, 0x0A, 0x0C, 0x0C, 0x0B, 0x0A, 0x0B, 0x0B, 0x0D, 0x0E, 0x12,
    0x10, 0x0D, 0x0E, 0x11, 0x0E, 0x0B, 0x0B, 0x10, 0x16, 0x10, 0x11, 0x13, 0x14, 0x15, 0x15, 0x15, 0x0C, 0x0F, 0x17, 0x18,
    0x16, 0x14, 0x18, 0x12, 0x14, 0x15, 0x14, 0xFF, 0xC0, 0x00, 0x14, 0x08, 0x00, 0x08, 0x00, 0x08, 0x04, 0x43, 0x11, 0x00,
    0x4D, 0x11, 0x00, 0x59, 0x11, 0x00, 0x4B, 0x11, 0x00, 0xFF, 0xC4, 0x00, 0x14, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x09, 0xFF, 0xC4, 0x00, 0x14, 0x10, 0x01, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xDA, 0x00, 0x0E, 0x04, 0x43, 0x00,
    0x4D, 0x00, 0x59, 0x00, 0x4B, 0x00, 0x00, 0x3F, 0x00, 0x54, 0xC5, 0x50, 0xAA, 0x2A, 0x6F, 0xFF, 0xD9 };

// A JPEG by the encoder of Windows, with little loss, from pixels 0xRRGGBB.
Bytes jpeg(uint32_t w, uint32_t h, const std::function<uint32_t(uint32_t, uint32_t)>& px)
{
    Bytes raw, out;
    for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) for (int s : { 0, 8, 16 }) raw.push_back((uint8_t)(px(x, y) >> s));
    IWICImagingFactory* wic = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    IPropertyBag2* bag = nullptr;
    IStream* s = nullptr;
    HGLOBAL mem = nullptr;
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    PROPBAG2 names[2]{};
    names[0].pstrName = const_cast<LPOLESTR>(L"ImageQuality");
    names[1].pstrName = const_cast<LPOLESTR>(L"JpegYCrCbSubsampling");
    VARIANT v[2]{};
    v[0].vt = VT_R4;
    v[0].fltVal = 1.f;
    v[1].vt = VT_UI1;
    v[1].bVal = WICJpegYCrCbSubsampling444;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
        SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &s)) && SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &enc)) &&
        SUCCEEDED(enc->Initialize(s, WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&frame, &bag)) &&
        SUCCEEDED(bag->Write(2, names, v)) && SUCCEEDED(frame->Initialize(bag)) && SUCCEEDED(frame->SetSize(w, h)) &&
        SUCCEEDED(frame->SetPixelFormat(&format)) && SUCCEEDED(frame->WritePixels(h, w * 3, (UINT)raw.size(), raw.data())) &&
        SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit()) && SUCCEEDED(GetHGlobalFromStream(s, &mem))) {
        STATSTG st{};
        s->Stat(&st, STATFLAG_NONAME);
        const uint8_t* p = static_cast<const uint8_t*>(GlobalLock(mem));
        out.assign(p, p + st.cbSize.LowPart);
        GlobalUnlock(mem);
    }
    for (IUnknown* u : std::initializer_list<IUnknown*>{ bag, frame, enc, s, wic }) if (u) u->Release();
    return out;
}
// The same file with the orientation a camera would write.
Bytes turned(const Bytes& b, uint32_t orientation, bool big = false, uint32_t type = 3)
{
    Bytes t;
    auto n = [&](uint32_t v, int bytes) { if (!big) le(t, v, bytes); else if (bytes == 2) be16(t, v); else be32(t, v); };
    text(t, big ? "MM" : "II");
    n(42, 2);
    n(8, 4);
    n(2, 2);
    for (uint32_t v : { 0x10Fu, 2u }) n(v, 2);              // the maker, "abc"
    n(4, 4);
    text(t, "abc");
    t.push_back(0);
    for (uint32_t v : { 0x112u, type }) n(v, 2);
    n(1, 4);
    n(orientation, 2);
    n(0, 2);
    n(0, 4);
    Bytes out{ 0xFF, 0xD8, 0xFF, 0xE1 };
    be16(out, (uint32_t)t.size() + 8);
    text(out, "Exif");
    out.push_back(0);
    out.push_back(0);
    add(out, t);
    out.insert(out.end(), b.begin() + 2, b.end());
    return out;
}

// --- helpers ------------------------------------------------------------------------------------------------------------

struct Got { bool ok = false; Picture p; Failure why; };
Got get(const Bytes& b, ReadEnv env = {})
{
    if (!env.webp) env.webp = webpFrames;
    if (!env.jpeg) env.jpeg = jpegRows;
    Got g;
    g.ok = read(b.data(), b.size(), env, g.p, g.why);
    return g;
}
bool refused(const Bytes& b, int code, const char* part = "")
{
    Got g = get(b);
    if (!g.ok && g.why.code == code && g.p.frames.empty() && strstr(g.why.reason, part)) return true;
    printf("  got ok=%d code=%d '%s'\n", g.ok, g.why.code, g.why.reason);
    return false;
}
uint32_t at(const Got& g, uint32_t frame, uint32_t x, uint32_t y)
{
    return g.ok && frame < g.p.frames.size() ? g.p.frames[frame].px[(size_t)g.p.w * y + x] : 0xDEADBEEF;
}

constexpr uint32_t kRed = 0xFFFF0000, kBlue = 0xFF0000FF, kGreen = 0xFF00FF00;

bool isBox(const Box& b, uint32_t x, uint32_t y, uint32_t w, uint32_t h) { return b.x0 == x && b.y0 == y && b.w() == w && b.h() == h; }
Bytes rect(uint32_t w, uint32_t h, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t in = kRed, uint32_t out = 0)
{
    return rgba(w, h, [=](uint32_t x, uint32_t y) { return x >= x0 && x < x1 && y >= y0 && y < y1 ? in : out; });
}
ReadEnv shown(uint32_t w, uint32_t h) { ReadEnv e; e.shownW = w; e.shownH = h; return e; }

// --- tests --------------------------------------------------------------------------------------------------------------

void testPngKinds()
{
    Got g = get(png(ihdr(3, 2), rgba(3, 2, [](uint32_t x, uint32_t y) { return x == 1 ? 0x80FF8000u : y ? 0u : kBlue; })));
    CHECK(g.ok && g.p.w == 3 && g.p.h == 2 && g.p.frames.size() == 1 && g.p.frames[0].ms == 0);
    CHECK(at(g, 0, 0, 0) == kBlue);
    CHECK(at(g, 0, 1, 1) == 0x80804000);          // premultiplied
    CHECK(at(g, 0, 2, 1) == 0);

    // grey 1, 2, 4, 8, 16 bit: the two ends of the scale; a transparent grey
    for (int depth : { 1, 2, 4, 8, 16 }) {
        Bytes raw{ 0 };
        if (depth == 16) raw.insert(raw.end(), { 0, 0, 0xFF, 0xFF });
        else if (depth == 8) raw.insert(raw.end(), { 0, 0xFF });
        else raw.push_back((uint8_t)(((1 << depth) - 1) << (8 - 2 * depth)));
        g = get(png(ihdr(2, 1, depth, 0), zip(raw)));
        CHECK(g.ok && at(g, 0, 0, 0) == 0xFF000000 && at(g, 0, 1, 0) == 0xFFFFFFFF);
        g = get(png(ihdr(2, 1, depth, 0), zip(raw), [](Bytes& b) { chunk(b, "tRNS", { 0, 0 }); }));
        CHECK(g.ok && at(g, 0, 0, 0) == 0 && at(g, 0, 1, 0) == 0xFFFFFFFF);
    }
    // colour, with one transparent colour; grey + alpha; 16 bit colour + alpha
    g = get(png(ihdr(2, 1, 8, 2), zip({ 0, 1, 2, 3, 4, 5, 6 }), [](Bytes& b) { chunk(b, "tRNS", { 0, 4, 0, 5, 0, 6 }); }));
    CHECK(g.ok && at(g, 0, 0, 0) == 0xFF010203 && at(g, 0, 1, 0) == 0);
    g = get(png(ihdr(1, 1, 8, 4), zip({ 0, 200, 128 })));
    CHECK(g.ok && at(g, 0, 0, 0) == 0x80646464);
    g = get(png(ihdr(1, 1, 16, 6), zip({ 0, 0xFF, 0xFF, 0x80, 0x80, 0, 0, 0xFF, 0xFF })));
    CHECK(g.ok && at(g, 0, 0, 0) == 0xFFFF8000);
    g = get(png(ihdr(1, 1, 16, 4), zip({ 0, 0xFF, 0xFF, 0x80, 0x80 })));
    CHECK(g.ok && at(g, 0, 0, 0) == 0x80808080);
    // palette with transparency; 4 bit; an index past its end; no palette
    auto pal = [](Bytes& b) { chunk(b, "PLTE", { 255, 0, 0, 0, 0, 255 }); chunk(b, "tRNS", { 128 }); };
    g = get(png(ihdr(2, 1, 4, 3), zip({ 0, 0x01 }), pal));
    CHECK(g.ok && at(g, 0, 0, 0) == 0x80800000 && at(g, 0, 1, 0) == kBlue);
    g = get(png(ihdr(2, 1, 4, 3), zip({ 0, 0x02 }), pal));
    CHECK(g.ok && at(g, 0, 0, 0) == 0x80800000 && at(g, 0, 1, 0) == 0xFF000000);
    CHECK(refused(png(ihdr(2, 1, 4, 3), zip({ 0, 0x01 })), CU_IMAGE_ERR_DAMAGED, "palette"));

    // every row filter gives the picture of filter 0
    auto px = [](uint32_t x, uint32_t y, uint32_t c) { return (uint8_t)(x * 37 + y * 101 + c * 53 + x * y * 7); };
    const uint32_t w = 9, h = 26;
    Got g0, g1;
    for (auto [color, depth, n] : { std::array<int, 3>{ 2, 8, 3 }, { 6, 8, 4 }, { 2, 16, 6 }, { 6, 16, 8 }, { 0, 8, 1 }, { 4, 8, 2 } }) {
    Bytes plain, mixed;
    for (uint32_t y = 0; y < h; ++y) {
        const int f = y % 5;
        plain.push_back(0);
        mixed.push_back((uint8_t)f);
        for (uint32_t x = 0; x < w; ++x) for (uint32_t c = 0; c < (uint32_t)n; ++c) {
            const int v = px(x, y, c), a = x ? px(x - 1, y, c) : 0, b = y ? px(x, y - 1, c) : 0, d = x && y ? px(x - 1, y - 1, c) : 0;
            const int pa = abs(b - d), pb = abs(a - d), pc = abs(a + b - 2 * d);
            const int guess[5] = { 0, a, b, (a + b) / 2, pa <= pb && pa <= pc ? a : pb <= pc ? b : d };
            plain.push_back((uint8_t)v);
            mixed.push_back((uint8_t)(v - guess[f]));
        }
    }
    g0 = get(png(ihdr(w, h, depth, color), zip(plain)));
    g1 = get(png(ihdr(w, h, depth, color), zip(mixed)));
    CHECK(g0.ok && g1.ok && !memcmp(g0.p.frames[0].px.get(), g1.p.frames[0].px.get(), w * h * 4));
    }
    // interlaced = not interlaced, also for sizes with empty passes
    for (auto [iw, ih] : { std::pair<uint32_t, uint32_t>{ 1, 1 }, { 9, 6 }, { 3, 17 }, { 8, 8 } }) {
        static const int p[7][4] = { { 0, 0, 8, 8 }, { 4, 0, 8, 8 }, { 0, 4, 4, 8 }, { 2, 0, 4, 4 }, { 0, 2, 2, 4 }, { 1, 0, 2, 2 }, { 0, 1, 1, 2 } };
        Bytes a, b;
        for (uint32_t y = 0; y < ih; ++y) { a.push_back(0); for (uint32_t x = 0; x < iw; ++x) for (int c = 0; c < 3; ++c) a.push_back(px(x, y, c)); }
        for (auto& s : p) for (uint32_t y = s[1]; y < ih; y += s[3]) {
            if ((uint32_t)s[0] >= iw) break;
            b.push_back(0);
            for (uint32_t x = s[0]; x < iw; x += s[2]) for (int c = 0; c < 3; ++c) b.push_back(px(x, y, c));
        }
        g0 = get(png(ihdr(iw, ih, 8, 2), zip(a)));
        g1 = get(png(ihdr(iw, ih, 8, 2, 1), zip(b)));
        CHECK(g0.ok && g1.ok && !memcmp(g0.p.frames[0].px.get(), g1.p.frames[0].px.get(), (size_t)iw * ih * 4));
    }
    // the data cut into pieces, one of them empty; an unknown extra chunk is skipped, a required one is not
    const Bytes z = flat(5, 5, kRed);
    Bytes b = pngStart();
    chunk(b, "IHDR", ihdr(5, 5));
    chunk(b, "teXt", { 1, 2, 3 });
    chunk(b, "IDAT", Bytes(z.begin(), z.begin() + 3));
    chunk(b, "IDAT", {});
    for (size_t i = 3; i < z.size(); ++i) chunk(b, "IDAT", { z[i] });
    chunk(b, "IDAT", {});
    chunk(b, "IEND", {});
    g = get(b);
    CHECK(g.ok && at(g, 0, 4, 4) == kRed);
    CHECK(refused(png(ihdr(5, 5), z, [](Bytes& c) { chunk(c, "NEED", {}); }), CU_IMAGE_ERR_KIND));
}

void testPngDamage()
{
    const Bytes good = png(ihdr(8, 8), flat(8, 8, kRed));
    CHECK(get(good).ok);
    for (size_t n = 0; n < good.size(); ++n) CHECK(!get(Bytes(good.begin(), good.begin() + n)).ok);      // cut anywhere
    CHECK(refused(Bytes(good.begin(), good.begin() + 40), CU_IMAGE_ERR_DAMAGED, "ends early"));
    for (size_t i = 8; i < good.size(); ++i) { Bytes b = good; b[i] ^= 0x20; CHECK(!get(b).ok); }        // any byte wrong
    Bytes b = good;
    b[good.size() - 1] ^= 1;
    CHECK(refused(b, CU_IMAGE_ERR_DAMAGED, "checksum"));
    b = good;
    b[33] = 0x7F;                                                         // the length of IDAT
    CHECK(refused(b, CU_IMAGE_ERR_DAMAGED, "ends early"));
    CHECK(refused({}, CU_IMAGE_ERR_DAMAGED, "empty"));
    CHECK(refused({ 'h', 'e', 'l', 'l', 'o' }, CU_IMAGE_ERR_KIND));
    CHECK(refused(png(ihdr(0, 8), flat(8, 8, kRed)), CU_IMAGE_ERR_DAMAGED, "zero"));
    CHECK(refused(png(ihdr(8, 0), flat(8, 8, kRed)), CU_IMAGE_ERR_DAMAGED, "zero"));
    CHECK(refused(png(ihdr(8, 9), flat(8, 8, kRed)), CU_IMAGE_ERR_DAMAGED, "too few"));    // says more than it holds
    Got more = get(png(ihdr(8, 7), flat(8, 8, kRed)));                     // holds more than it says: left alone
    CHECK(more.ok && more.p.h == 7 && at(more, 0, 7, 6) == kRed);
    Bytes tail = flat(8, 8, kRed);
    tail.insert(tail.end(), 40, 0xEE);
    CHECK(get(png(ihdr(8, 8), tail)).ok);
    CHECK(refused(png(ihdr(kMaxSide + 1, 1), flat(8, 8, kRed)), CU_IMAGE_ERR_TOO_LARGE));
    CHECK(refused(png(ihdr(0x7FFFFFFF, 0x7FFFFFFF), flat(8, 8, kRed)), CU_IMAGE_ERR_TOO_LARGE));
    CHECK(refused(png(ihdr(8, 8, 3, 6), flat(8, 8, kRed)), CU_IMAGE_ERR_DAMAGED, "header"));
    CHECK(refused(png(ihdr(1, 1, 8, 0), zip({ 7, 1 })), CU_IMAGE_ERR_DAMAGED, "filter"));
    Bytes sum = flat(8, 8, kRed);                                         // chunk checksum right, the one inside wrong
    sum.back() ^= 1;
    CHECK(refused(png(ihdr(8, 8), sum), CU_IMAGE_ERR_DAMAGED, "checksum"));
    Bytes cut = flat(8, 8, kRed);
    cut.resize(cut.size() / 2);
    CHECK(refused(png(ihdr(8, 8), cut), CU_IMAGE_ERR_DAMAGED));
}

void testApng()
{
    // 4 x 2: red; half blue over the left half, then put back; green 1 x 1 at (3, 1) replacing, cleared; nothing at (0, 0)
    const std::vector<Fc> fr = {
        { 4, 2, 0, 0, 1, 20, 0, 0, flat(4, 2, kRed) },
        { 2, 2, 0, 0, 100, 1000, 2, 1, flat(2, 2, 0x800000FF) },
        { 1, 1, 3, 1, 0, 0, 1, 0, flat(1, 1, 0x4000FF00) },
        { 1, 1, 0, 0, 3, 0, 0, 0, flat(1, 1, 0) },
    };
    for (bool own : { false, true }) {
        Got g = get(apng(4, 2, fr, 0, own));
        CHECK(g.ok && g.p.frames.size() == 4);
        if (!g.ok) continue;
        CHECK(g.p.frames[0].ms == 50 && g.p.frames[1].ms == 100 && g.p.frames[2].ms == 100 && g.p.frames[3].ms == 30);
        CHECK(at(g, 0, 0, 0) == kRed && at(g, 0, 3, 1) == kRed);          // not the separate still picture's green
        CHECK(at(g, 1, 0, 0) == 0xFF7F0080 && at(g, 1, 2, 0) == kRed);     // blended over
        CHECK(at(g, 2, 0, 0) == kRed && at(g, 2, 3, 1) == 0x40004000);     // put back; replaced, not blended
        CHECK(at(g, 3, 3, 1) == 0 && at(g, 3, 0, 0) == 0 && at(g, 3, 1, 0) == kRed);   // cleared; replaced by nothing
    }
    // soft over soft: 0x80 over 0x80 white
    Got g = get(apng(1, 1, { { 1, 1, 0, 0, 1, 10, 0, 0, flat(1, 1, 0x80FFFFFF) }, { 1, 1, 0, 0, 1, 10, 0, 1, flat(1, 1, 0x80FFFFFF) } }));
    CHECK(at(g, 1, 0, 0) == 0xC0C0C0C0);
    CHECK(g.p.plays == 0);                                                 // for ever
    g = get(apng(1, 1, { { 1, 1, 0, 0, 1, 10, 0, 0, flat(1, 1, kRed) } }));
    CHECK(g.ok && g.p.frames[0].ms == 0 && g.p.plays == 1);                 // one frame: still
    Bytes thrice = apng(1, 1, std::vector<Fc>(2, Fc{ 1, 1, 0, 0, 1, 10, 0, 0, flat(1, 1, kRed) }));
    thrice[33 + 8 + 7] = 3;                                                // acTL follows IHDR; its second number
    const uint32_t crc = (uint32_t)mz_crc32(MZ_CRC32_INIT, thrice.data() + 33 + 4, 12);
    for (int s = 0; s < 4; ++s) thrice[33 + 16 + s] = (uint8_t)(crc >> (24 - 8 * s));
    g = get(thrice);
    CHECK(g.ok && g.p.plays == 3);

    CHECK(refused(apng(4, 2, fr, 5), CU_IMAGE_ERR_DAMAGED, "fewer frames"));
    CHECK(refused(apng(4, 2, fr, 3), CU_IMAGE_ERR_DAMAGED, "more frames"));
    CHECK(refused(apng(4, 2, fr, kMaxFrames + 1), CU_IMAGE_ERR_TOO_LARGE, "frames"));
    CHECK(refused(apng(4, 2, fr, 0xFFFFFFFF), CU_IMAGE_ERR_TOO_LARGE, "frames"));
    auto bad = fr;
    bad[1].x = 3;
    CHECK(refused(apng(4, 2, bad), CU_IMAGE_ERR_DAMAGED, "outside"));
    bad = fr;
    bad[1].x = 0xFFFFFFFF;
    CHECK(refused(apng(4, 2, bad), CU_IMAGE_ERR_DAMAGED, "outside"));
    bad = fr;
    bad[2].w = 0;
    CHECK(refused(apng(4, 2, bad), CU_IMAGE_ERR_DAMAGED, "no size"));
    bad = fr;
    bad[2].data = {};
    CHECK(refused(apng(4, 2, bad), CU_IMAGE_ERR_DAMAGED, "ends early"));
    bad = fr;
    bad[0].h = 1;
    CHECK(refused(apng(4, 2, bad), CU_IMAGE_ERR_DAMAGED, "first frame"));
}

void testGif()
{
    // 4 x 2 red; blue 2 x 1 at (1, 0), its second pixel clear, then cleared; green at (0, 0), then put back; one more
    const std::vector<Gf> fr = {
        { 0, 0, 4, 2, 5, 1, -1, std::vector<uint8_t>(8, 1) },
        { 1, 0, 2, 1, 10, 2, 0, { 3, 0 } },
        { 0, 0, 1, 1, 0, 3, -1, { 2 } },
        { 3, 1, 1, 1, 7, 0, -1, { 3 } },
    };
    Got g = get(gif(4, 2, fr));
    CHECK(g.ok && g.p.frames.size() == 4);
    CHECK(g.p.frames[0].ms == 50 && g.p.frames[1].ms == 100 && g.p.frames[2].ms == 100 && g.p.frames[3].ms == 70);
    CHECK(at(g, 0, 3, 1) == kRed);
    CHECK(at(g, 1, 1, 0) == kBlue && at(g, 1, 2, 0) == kRed);
    CHECK(at(g, 2, 1, 0) == 0 && at(g, 2, 2, 0) == 0 && at(g, 2, 0, 0) == kGreen);
    CHECK(at(g, 3, 0, 0) == kRed && at(g, 3, 3, 1) == kBlue);

    // codes growing to 12 bits and a full table; the same picture interlaced
    std::vector<uint8_t> px(120 * 90);
    for (size_t i = 0; i < px.size(); ++i) px[i] = (uint8_t)((i * i / 7 + i / 120) & 3);
    Got g0 = get(gif(120, 90, { { 0, 0, 120, 90, 0, 0, -1, px } }));
    Got g1 = get(gif(120, 90, { { 0, 0, 120, 90, 0, 0, -1, px } }, kGrowing));
    CHECK(g0.ok && g1.ok && g0.p.frames[0].ms == 0);
    CHECK(g0.ok && g1.ok && !memcmp(g0.p.frames[0].px.get(), g1.p.frames[0].px.get(), px.size() * 4));
    // strings of many pixels, as real files have them: patterns, runs (the "next code" case), a table filled up and cleared
    for (int kind = 0; kind < 4; ++kind) {
        std::vector<uint8_t> q(200 * 300);
        for (size_t i = 0; i < q.size(); ++i)
            q[i] = (uint8_t)(kind == 0 ? (i * i / 7 + i / 200) & 3 : kind == 1 ? i / 977 & 3 : kind == 2 ? "\1\2\3\1\1\0"[i % 6] : i * 2654435761u >> 21 & 3);
        const Got s = get(gif(200, 300, { { 0, 0, 200, 300, 0, 0, -1, q } }, kStrings));
        static const uint32_t kColors[4] = { 0xFF000000, kRed, kGreen, kBlue };
        size_t right = 0;
        for (size_t i = 0; s.ok && i < q.size(); ++i) right += s.p.frames[0].px[i] == kColors[q[i]];
        CHECK(right == q.size());
    }
    std::vector<uint8_t> il;
    for (auto [s, d] : { std::pair<int, int>{ 0, 8 }, { 4, 8 }, { 2, 4 }, { 1, 2 } })
        for (int y = s; y < 90; y += d) il.insert(il.end(), px.begin() + y * 120, px.begin() + (y + 1) * 120);
    g1 = get(gif(120, 90, { { 0, 0, 120, 90, 0, 0, -1, il, true } }));
    CHECK(g0.ok && g1.ok && !memcmp(g0.p.frames[0].px.get(), g1.p.frames[0].px.get(), px.size() * 4));
    // the "next code" case of the packing: five equal pixels as codes 1, 6, 6
    Bytes b = gif(5, 1, { { 0, 0, 5, 1, 0, 0, -1, { 1 } } });
    b.resize(b.size() - 5);
    CHECK(b.back() == 2);                                                  // ends with the code size now
    // clear 4, 1, 6 (= 1 1), 7 (= 1 1 + 1 -> three) would be six: 1, 6, then 6 again gives five; end 5
    { uint32_t acc = 4 | 1 << 3 | 6 << 6 | 6 << 9 | 5 << 12; b.push_back(2); b.push_back((uint8_t)acc); b.push_back((uint8_t)(acc >> 8)); b.push_back(0); b.push_back(0x3B); }
    g = get(b);
    CHECK(g.ok && at(g, 0, 0, 0) == kRed && at(g, 0, 4, 0) == kRed);

    const Bytes good = gif(4, 2, fr);
    // Cut anywhere: damaged, but right behind a whole frame it is a file without its end mark.
    std::vector<size_t> ends;
    for (size_t k = 1; k <= fr.size(); ++k) ends.push_back(gif(4, 2, std::vector<Gf>(fr.begin(), fr.begin() + k)).size() - 1);
    for (size_t n = 0; n < good.size(); ++n) {
        g = get(Bytes(good.begin(), good.begin() + n));
        const auto whole = std::find(ends.begin(), ends.end(), n);
        CHECK(g.ok == (whole != ends.end()) && (!g.ok || g.p.frames.size() == (size_t)(whole - ends.begin()) + 1));
        CHECK(g.ok || g.why.code == CU_IMAGE_ERR_DAMAGED || n < 6);
    }
    // stray bytes between two blocks and at the end
    Bytes stray = good;
    stray.insert(stray.end() - 1, { 0, 9 });
    for (size_t k = ends.size(); k-- > 0;) stray.insert(stray.begin() + ends[k], { 0, 0, 0x77 });
    const Got g2 = get(good);
    for (int end : { 1, 0 }) {                                             // with its end mark, and without
        g = get(stray);
        CHECK(g.ok && g.p.frames.size() == 4);
        for (uint32_t f = 0; g.ok && f < 4; ++f) CHECK(!memcmp(g.p.frames[f].px.get(), g2.p.frames[f].px.get(), 32));
        if (end) stray.pop_back();
    }
    // how often: once without a word about it; for ever; twice more
    CHECK(g2.p.plays == 1);
    for (auto [says, plays] : { std::pair<uint8_t, uint32_t>{ 0, 0 }, { 2, 3 } }) {
        Bytes l = good, ext{ 0x21, 0xFF, 11 };
        text(ext, "NETSCAPE2.0");
        for (int v : { 3, 1, (int)says, 0, 0 }) ext.push_back((uint8_t)v);
        l.insert(l.begin() + 25, ext.begin(), ext.end());
        g = get(l);
        CHECK(g.ok && g.p.frames.size() == 4 && g.p.plays == plays);
    }
    auto bad = fr;
    bad[1].px = { 3 };
    CHECK(refused(gif(4, 2, bad), CU_IMAGE_ERR_DAMAGED, "too few"));
    // past the canvas: clipped, on each side, also interlaced; wholly outside; more pixels than it says; no such colour
    bad = fr;
    bad[1] = { 3, 1, 2, 3, 10, 1, -1, { 3, 1, 1, 1, 1, 1 } };
    bad[2] = { 60000, 0, 2, 2, 10, 1, -1, { 2, 2, 2, 2 } };
    bad[3] = { 2, 0, 1, 5, 10, 1, -1, { 2, 3, 3, 3, 3 }, true };             // rows 0, 4, 2, 1, 3
    g = get(gif(4, 2, bad));
    CHECK(g.ok && at(g, 1, 3, 1) == kBlue && at(g, 1, 2, 1) == kRed && at(g, 1, 3, 0) == kRed);
    CHECK(g.ok && !memcmp(g.p.frames[1].px.get(), g.p.frames[2].px.get(), 32));
    CHECK(g.ok && at(g, 3, 2, 0) == kGreen && at(g, 3, 2, 1) == kBlue);
    bad = fr;
    bad[1].px = { 3, 0, 1, 1, 1 };
    g = get(gif(4, 2, bad));
    CHECK(g.ok && at(g, 1, 1, 0) == kBlue && at(g, 1, 3, 0) == kRed);
    Bytes few = gif(4, 2, { { 0, 0, 4, 2, 5, 1, -1, { 1, 1, 3, 3, 0, 0, 1, 1 } } });
    few[10] = 0x90;                                                       // two colours, 0 and 1
    few.erase(few.begin() + 19, few.begin() + 25);
    g = get(few);
    CHECK(g.ok && at(g, 0, 0, 0) == kRed && at(g, 0, 2, 0) == 0 && at(g, 0, 3, 1) == kRed);
    bad = fr;
    bad[1].w = 0;
    bad[1].px = {};
    CHECK(refused(gif(4, 2, bad), CU_IMAGE_ERR_DAMAGED, "no size"));
    CHECK(refused(gif(0, 2, fr), CU_IMAGE_ERR_DAMAGED, "zero"));
    CHECK(refused(gif(4, 2, {}), CU_IMAGE_ERR_DAMAGED, "no pixels"));
    CHECK(refused(gif(65535, 65535, fr), CU_IMAGE_ERR_TOO_LARGE));
    CHECK(refused(gif(4, 2, std::vector<Gf>(kMaxFrames + 1, fr[0])), CU_IMAGE_ERR_TOO_LARGE, "frames"));
}

void testWebp()
{
    ReadEnv none;
    none.webp = nullptr;
    Picture p;
    Failure why;
    CHECK(!read(kWebpStill.data(), kWebpStill.size(), none, p, why) && why.code == CU_IMAGE_ERR_NO_CODEC);
    // Everything before the decoder works without it.
    for (size_t n = 12; n < kWebpAnim.size(); ++n) CHECK(!get(Bytes(kWebpAnim.begin(), kWebpAnim.begin() + n)).ok);
    Bytes b = kWebpAnim;
    b[24] = b[25] = b[26] = 0xFF;                                          // canvas width - 1
    CHECK(refused(b, CU_IMAGE_ERR_TOO_LARGE));

    Got g = get(kWebpStill);
    if (!g.ok && g.why.code == CU_IMAGE_ERR_NO_CODEC) { g_noWebp = true; return; }
    CHECK(g.ok && g.p.w == 4 && g.p.h == 2 && g.p.frames.size() == 1 && g.p.frames[0].ms == 0);
    CHECK(at(g, 0, 3, 1) >> 24 == 0x80 && (at(g, 0, 3, 1) >> 8 & 255) <= 0x80);        // premultiplied
    g = get(kWebpAnim);
    CHECK(g.ok && g.p.frames.size() == 2 && g.p.frames[0].ms == 50 && g.p.frames[1].ms == 100);
    CHECK(at(g, 0, 3, 1) == kRed && at(g, 1, 0, 0) == kRed && g.p.plays == 0);
    const uint32_t c = at(g, 1, 3, 1);                                     // half blue over red, by the decoder
    CHECK(c >> 24 == 255 && abs((int)(c >> 16 & 255) - 127) <= 2 && abs((int)(c & 255) - 128) <= 2);
    b = kWebpStill;                                                       // right lengths, wrong content
    for (size_t i = b.size() - 6; i < b.size(); ++i) b[i] ^= 0x5A;
    get(b);                                                               // whatever the decoder says: no crash

    // What normal files carry beside the pixels is no reason to refuse one.
    const Bytes profile = riff("ICCP", Bytes(3145, 7));
    for (const Bytes& px : { riff("VP8L", kVp8l), riff("VP8 ", kVp8), riff("ALPH", kAlph) + riff("VP8 ", kVp8) }) {
        g = get(webp(vp8x(0x3C) + profile + px + kNotes));
        CHECK(g.ok && g.p.w == 4 && g.p.h == 2 && g.p.frames.size() == 1);
        g = get(webp(vp8x(0x3E) + profile + riff("ANIM", Bytes(6, 0)) + anmf(px) + anmf(px) + kNotes));
        CHECK(g.ok && g.p.frames.size() == 2);
    }
    CHECK(get(webp(vp8x(0x30) + riff("ICCP", Bytes(1 << 20, 7)) + riff("VP8L", kVp8l))).ok);
    CHECK(get(webp(vp8x(0x18) + riff("VP8L", kVp8l) + riff("EXIF", Bytes(3 << 20, 7)))).ok);
}

// WebP files that would keep the Windows decoder busy for long with what are no pixels: refused before it sees them.
void testWebpChunks()
{
    static int decoded;
    decoded = 0;
    ReadEnv env;
    env.webp = [](const uint8_t*, size_t, uint32_t, uint32_t, uint32_t, const std::function<uint32_t*(uint32_t)>&, const std::atomic<bool>*, Failure& why) {
        ++decoded;
        why = failure(CU_IMAGE_ERR_DAMAGED, "decoder");
        return false;
    };
    auto stopped = [&](const Bytes& chunks, const char* part, int code = CU_IMAGE_ERR_TOO_LARGE) {
        const int before = decoded;
        const Got g = get(webp(chunks), env);
        if (g.why.code == code && strstr(g.why.reason, part) && decoded == before) return true;
        printf("  got code=%d '%s'\n", g.why.code, g.why.reason);
        return false;
    };
    auto passes = [&](const Bytes& chunks) { const int before = decoded; get(webp(chunks), env); return decoded == before + 1; };
    const Bytes still = riff("VP8L", kVp8l), lossy = riff("VP8 ", kVp8), anim = riff("ANIM", Bytes(6, 0)), frame = anmf(still);
    for (const char* type : { "JUNK", "EXIF", "XMP ", "ICCP" }) {
        const Bytes many = times(100000, riff(type));
        CHECK(stopped(vp8x(0) + many + still, "64 parts"));
        CHECK(stopped(vp8x(0) + many + lossy, "64 parts"));
        CHECK(stopped(vp8x(0) + still + many, "64 parts"));
        CHECK(stopped(vp8x(2) + anim + many + frame + frame, "64 parts"));
        CHECK(stopped(vp8x(2) + anim + frame + many + frame, "64 parts"));
        CHECK(stopped(vp8x(2) + anim + frame + frame + many, "64 parts"));
        CHECK(stopped(vp8x(2) + anim + frame + anmf(many + still), "16 parts"));
        CHECK(stopped(vp8x(2) + anim + anmf(still + many) + frame, "16 parts"));
        const Bytes large = riff(type, Bytes((1 << 20) + 1, 7));
        CHECK(stopped(vp8x(0) + large + still, "1025 KB"));
        CHECK(stopped(vp8x(0) + riff("ALPH", kAlph) + large + lossy, "1025 KB"));
        CHECK(passes(vp8x(2) + large + anim + frame + frame));            // a loop is read only once
    }
    CHECK(stopped(vp8x(2) + times(64, anim) + frame + frame, "64 parts"));
    const Bytes junk = riff("JUNK");
    CHECK(passes(vp8x(0) + times(62, junk) + still) && stopped(vp8x(0) + times(63, junk) + still, "64 parts"));
    CHECK(passes(vp8x(2) + anim + anmf(still + times(15, junk)) + frame) && stopped(vp8x(2) + anim + anmf(still + times(16, junk)) + frame, "16 parts"));
    CHECK(passes(vp8x(2) + anim + times(kMaxFrames, frame)));             // frames are not parts
    CHECK(passes(vp8x(2) + anim + anmf(still + Bytes{ 'J', 'U', 'N', 'K', 0xFF, 0xFF, 0xFF, 0xFF }) + frame));   // it leads out of the frame

    // The header of an extended file is 10 bytes. A longer one, filled with zeros, keeps the decoder busy just as long.
    auto header = [](uint8_t flags, size_t n) {
        Bytes d{ flags, 0, 0, 0, 3, 0, 0, 1, 0, 0 };                       // 4 x 2
        d.resize(n);
        return riff("VP8X", d);
    };
    CHECK(passes(header(0, 10) + still) && passes(header(2, 10) + anim + frame + frame));
    for (size_t n : { (size_t)11, (size_t)12, (size_t)4 << 20 }) {
        CHECK(stopped(header(0, n) + still, "header", CU_IMAGE_ERR_DAMAGED));
        CHECK(stopped(header(2, n) + anim + frame + frame, "header", CU_IMAGE_ERR_DAMAGED));
    }

    // Stopped while it goes over the chunks: before the count is full, and before the decoder.
    std::atomic<bool> cancel{ true };
    env.cancel = &cancel;
    const Got g = get(webp(vp8x(0) + times(100000, junk) + still), env);
    CHECK(!g.ok && g.why.cancelled && !g.why.code);
}

void testJpeg()
{
    auto picture = [](uint32_t x, uint32_t y) { return y < 8 ? (x < 16 ? 0xFF0000u : 0x00FF00u) : x < 8 ? 0x0000FFu : 0xF0F0F0u; };
    const Bytes good = jpeg(40, 24, picture);
    CHECK(good.size() > 100);
    if (good.size() <= 100) return;
    Got g = get(good);
    CHECK(g.ok && g.p.w == 40 && g.p.h == 24 && g.p.frames.size() == 1 && g.p.frames[0].ms == 0 && g.p.plays == 1 && isBox(g.p.visible, 0, 0, 40, 24));
    bool close = g.ok;
    for (uint32_t y = 0; close && y < 24; ++y) for (uint32_t x = 0; x < 40; ++x) {
        const uint32_t p = at(g, 0, x, y), want = picture(x, y);
        for (int s : { 0, 8, 16 }) close = close && abs((int)(p >> s & 255) - (int)(want >> s & 255)) <= 6;
        close = close && p >> 24 == 255;
    }
    CHECK(close);

    // Every orientation, in both byte orders, as Exif words it: on which side of what is seen row 0 and column 0 are.
    static const char* const kSides[9] = { "", "TL", "TR", "BR", "BL", "LT", "RT", "RB", "LB" };
    for (uint32_t o = 1; o <= 8; ++o) for (bool big : { false, true }) {
        const Got t = get(turned(good, o, big));
        const char row = kSides[o][0], col = kSides[o][1];
        const bool upright = row == 'T' || row == 'B';
        CHECK(t.ok && t.p.w == (upright ? 40u : 24u) && t.p.h == (upright ? 24u : 40u) && isBox(t.p.visible, 0, 0, t.p.w, t.p.h));
        bool same = t.ok;
        for (uint32_t y = 0; same && y < 24; ++y) for (uint32_t x = 0; x < 40; ++x) {
            uint32_t tx = 0, ty = 0;
            for (auto [side, away] : { std::pair<char, uint32_t>{ row, y }, { col, x } }) {
                if (side == 'T') ty = away;
                if (side == 'B') ty = t.p.h - 1 - away;
                if (side == 'L') tx = away;
                if (side == 'R') tx = t.p.w - 1 - away;
            }
            same = same && at(t, 0, tx, ty) == at(g, 0, x, y);
        }
        CHECK(same);
    }
    for (const Bytes& b : { turned(good, 0), turned(good, 9), turned(good, 6, false, 4) }) {     // no such orientation
        const Got t = get(b);
        CHECK(t.ok && t.p.w == 40);
    }
    Bytes lost = turned(good, 6);
    lost[2 + 4 + 6 + 4] = 0xFF;                                            // its directory lies outside
    g = get(lost);
    CHECK(g.ok && g.p.w == 40);
    // turned and kept smaller, more rows than one strip
    g = get(turned(jpeg(90, 300, [](uint32_t, uint32_t y) { return y < 150 ? 0xFF0000u : 0x0000FFu; }), 6), shown(100, 0));
    CHECK(g.ok && g.p.w == 300 && g.p.h == 90 && g.p.pw == 150 && g.p.ph == 45 && (g.p.frames[0].px[0] & 0xFF) > 0xF0 &&
          (g.p.frames[0].px[149] >> 16 & 0xFF) > 0xF0);

    g = get(kJpegProgressive);
    CHECK(g.ok && g.p.w == 24 && g.p.h == 16 && abs((int)(at(g, 0, 2, 2) & 255) - 40) < 8 && abs((int)(at(g, 0, 20, 12) & 255) - 200) < 8);
    g = get(kJpegInk);
    CHECK(g.ok && (at(g, 0, 4, 4) >> 16 & 255) > 180 && (at(g, 0, 4, 4) & 255) < 90);

    // Cut anywhere; what follows the end is left alone; kinds and sizes that are refused.
    for (const Bytes& b : { good, kJpegProgressive }) for (size_t n = 3; n < b.size(); ++n) {
        const Got t = get(Bytes(b.begin(), b.begin() + n));
        CHECK(!t.ok && t.why.code == CU_IMAGE_ERR_DAMAGED);
    }
    Bytes b = good;
    b.insert(b.end(), 100, 0x55);
    CHECK(get(b).ok);
    size_t sof = 0, sos = 0;
    for (size_t i = 2; i + 9 < good.size() && !sos; i += 2 + (good[i + 2] << 8 | good[i + 3])) {
        if (good[i + 1] == 0xC0) sof = i;
        if (good[i + 1] == 0xDA) sos = i;
    }
    CHECK(sof && sos);
    b = good;
    b[sof + 1] = 0xC3;                                                    // lossless
    CHECK(refused(b, CU_IMAGE_ERR_KIND));
    b = good;
    b[sof + 5] = b[sof + 6] = 0;
    CHECK(refused(b, CU_IMAGE_ERR_DAMAGED, "zero"));
    b[sof + 5] = 0xFF;
    CHECK(refused(b, CU_IMAGE_ERR_TOO_LARGE));
    b = good;                                                             // 40 times over 8192 x 8192, in a few bytes
    b[sof + 5] = b[sof + 7] = 0x20;
    b[sof + 6] = b[sof + 8] = 0;
    const Bytes scan(good.begin() + sos, good.begin() + sos + 2 + (good[sos + 2] << 8 | good[sos + 3]));
    for (int i = 0; i < 39; ++i) b.insert(b.begin() + sos, scan.begin(), scan.end());
    CHECK(refused(b, CU_IMAGE_ERR_TOO_LARGE, "40 passes"));
    Picture p;
    Failure why;
    CHECK(!read(good.data(), good.size(), {}, p, why) && why.code == CU_IMAGE_ERR_NO_CODEC);
}

// A file that is small and quick to make, and slow to read.
Bytes slowGif(uint32_t side, uint32_t frames) { return gif(side, side, std::vector<Gf>(frames, Gf{ 0, 0, 1, 1, 5, 0, -1, { 1 } })); }
Bytes slowWebp(uint32_t side, uint32_t frames)
{
    Bytes b;
    text(b, "RIFF");
    le(b, 0, 4);
    text(b, "WEBPVP8X");
    for (uint32_t v : { 10u, 0x12u }) le(b, v, 4);
    for (int i = 0; i < 2; ++i) le(b, side - 1, 3);
    text(b, "ANIM");
    le(b, 6, 4);
    le(b, 0, 4);
    le(b, 0, 2);
    const Bytes frame(kWebpAnim.end() - 48, kWebpAnim.end());             // 2 x 2 pixels
    for (uint32_t i = 0; i < frames; ++i) add(b, frame);
    const uint32_t n = (uint32_t)b.size() - 8;
    for (int s = 0; s < 4; ++s) b[4 + s] = (uint8_t)(n >> (8 * s));
    return b;
}

// The same bytes, zipped, behind `size` bytes of empty blocks: each makes the reader set up its tables for nothing.
Bytes padded(const Bytes& raw, size_t size)
{
    Bytes z{ 0x78, 0x01 };
    uint64_t acc = 0;
    int have = 0;
    auto put = [&](uint32_t v, int n) { acc |= (uint64_t)v << have; for (have += n; have >= 8; have -= 8, acc >>= 8) z.push_back((uint8_t)acc); };
    while (z.size() < size) {
        put(0, 1); put(2, 2); put(0, 5); put(0, 5); put(14, 4);
        for (int i = 0; i < 18; ++i) put(i == 2 || i == 17 ? 1 : 0, 3);       // the lengths 18 and 1: one bit each
        put(1, 1); put(127, 7); put(1, 1); put(107, 7);                        // 138 + 118 zeros,
        put(0, 1); put(0, 1);                                                  // then the end code and one distance
        put(0, 1);                                                             // the end code
    }
    put(0, 3);                                                                 // an empty stored block, to end at a whole byte
    while (have) put(0, 1);
    le(z, 0, 2);
    le(z, 0xFFFF, 2);
    const Bytes body = zip(raw);
    z.insert(z.end(), body.begin() + 2, body.end());                           // its blocks and its checksum
    return z;
}

void testWork()
{
    // 1000 frames of a pixel or a few on a large canvas, in some 50 KB: refused at once, with or without a wish.
    std::vector<Fc> one(1000, Fc{ 1, 1, 0, 0, 1, 10, 0, 0, flat(1, 1, kRed) });
    one[0] = { 6600, 6600, 0, 0, 1, 10, 0, 0, {} };
    ULONGLONG most = 0;
    size_t largest = 0;
    for (const Bytes& b : { slowGif(6600, 1000), apng(6600, 6600, one), slowWebp(6600, 1000) }) for (uint32_t h : { 0u, 100u }) {
        const ULONGLONG t = GetTickCount64();
        const Got g = get(b, shown(0, h));
        most = (std::max)(most, GetTickCount64() - t);
        largest = (std::max)(largest, b.size());
        CHECK(!g.ok && g.why.code == CU_IMAGE_ERR_TOO_LARGE && strstr(g.why.reason, "43560 million pixels"));
    }
    CHECK(most < 500);
    printf("image selftest: 1000 small frames on 6600 x 6600, %zu KB at most: refused after %llu ms at most\n", largest >> 10, most);
    // A frame counts with its own size where that is larger: 65535 x 65535 on a canvas of 4 x 4.
    CHECK(refused(gif(4, 4, { { 0, 0, 65535, 65535, 5, 0, -1, { 1 } } }), CU_IMAGE_ERR_TOO_LARGE, "million pixels"));
    Bytes deep = apng(1000, 1000, std::vector<Fc>(376, Fc{ 1000, 1000, 0, 0, 1, 10, 0, 0, {} }));
    CHECK(!strstr(get(deep).why.reason, "million pixels"));
    deep[24] = 16;                                                         // 16 bit: every pixel counts twice
    const uint32_t crc = (uint32_t)mz_crc32(MZ_CRC32_INIT, deep.data() + 12, 17);
    for (int s = 0; s < 4; ++s) deep[29 + s] = (uint8_t)(crc >> (24 - 8 * s));
    CHECK(refused(deep, CU_IMAGE_ERR_TOO_LARGE, "752 million pixels"));
    // Twice the size that has to be possible passes this limit (and is stopped here by the answer about the memory).
    ReadEnv env = shown(0, 400);
    env.reserve = [](uint64_t) { return false; };
    std::vector<Fc> loop(300, Fc{ 1, 1, 0, 0, 1, 10, 0, 0, {} });
    loop[0] = { 1000, 2000, 0, 0, 1, 10, 0, 0, {} };
    CHECK(get(apng(1000, 2000, loop), env).why.code == CU_IMAGE_ERR_MOD_MEMORY);

    // Empty blocks: some are fine, 1 MB of them is not, in one frame or in many.
    const Bytes one8{ 0, 255, 0, 0, 255 };
    Got g = get(png(ihdr(1, 1), padded(one8, 300000)));
    CHECK(g.ok && at(g, 0, 0, 0) == kRed);
    CHECK(refused(png(ihdr(1, 1), padded(one8, 1100000)), CU_IMAGE_ERR_DAMAGED, "packed"));
    CHECK(refused(apng(1, 1, std::vector<Fc>(12, Fc{ 1, 1, 0, 0, 1, 10, 0, 0, padded(one8, 100000) })), CU_IMAGE_ERR_DAMAGED, "packed"));

}

// What a Windows decoder takes for itself counts. The numbers are measured: see readWebp and readJpeg.
void testDecoderMemory()
{
    uint64_t asked = 0;
    ReadEnv env;
    env.reserve = [&](uint64_t n) { asked = n; return false; };
    // `frames` of 4 x 2 (32 bytes each) are kept; the rest is the decoder's.
    auto decoder = [&](const Bytes& b, uint64_t frames) { asked = 0; get(b, env); return asked - frames * 32; };
    const Bytes anim = riff("ANIM", Bytes(6, 0)), still = riff("VP8L", kVp8l), lossy = riff("VP8 ", kVp8), clear = riff("ALPH", kAlph) + lossy;
    // still: the file and two canvases; a plain lossy one a canvas, and the file or an eighth
    CHECK(decoder(kWebpStill, 1) == kWebpStill.size() + 2 * 32);
    CHECK(decoder(webp(vp8x(16) + clear), 1) == webp(vp8x(16) + clear).size() + 2 * 32);
    CHECK(decoder(webp(lossy), 1) == webp(lossy).size() + 32);
    // moving: the file, two canvases, and one frame more, the largest that is not plain lossy
    CHECK(decoder(kWebpAnim, 2) == kWebpAnim.size() + 2 * 32 + 32);
    for (const Bytes& f : { still, clear, lossy }) {
        const Bytes b = webp(vp8x(18) + anim + anmf(f) + anmf(lossy) + anmf(lossy));
        CHECK(decoder(b, 3) == b.size() + 2 * 32 + (f == lossy ? 0 : 32));
    }
    Bytes b = webp(vp8x(18) + anim + anmf(lossy) + Bytes(kWebpAnim.end() - 48, kWebpAnim.end()));      // 2 x 2 lossless
    CHECK(decoder(b, 2) == b.size() + 2 * 32 + 16);
    // EXIF and XMP twice more
    b = webp(vp8x(12) + still + kNotes);
    CHECK(decoder(b, 1) == b.size() + 2 * 32 + 2 * (14 + 5));
    // JPEG: two bytes per coefficient, where it needs them all: progressive, or the colours one after the other
    const uint64_t kept = frameBytes(48, 32);
    auto jpegDecoder = [&](const Bytes& j) { asked = 0; get(j, env); return asked - kept; };
    CHECK(decoder(kJpegProgressive, 0) == 24 * 16 * 4 + 24 * 16 * 2);
    CHECK(jpegDecoder(jpegPasses(48, 32, { { 1, 2, 3 } })) == 0);
    CHECK(jpegDecoder(jpegPasses(48, 32, { { 1 }, { 2 }, { 3 } })) == 48 * 32 * 6);
    CHECK(jpegDecoder(jpegPasses(48, 32, { { 1 }, { 2, 3 } })) == 48 * 32 * 6);
    CHECK(jpegDecoder(jpegPasses(48, 32, { { 1 }, { 2 }, { 3 } }, 0x22)) == 48 * 32 * 3);
    CHECK(jpegDecoder(jpegPasses(48, 32, { { 1, 2, 3 }, { 1 } })) == 0);  // it stops after the first pass
    for (uint8_t sampling : { 0x11, 0x22 }) for (const std::vector<Bytes>& p : { std::vector<Bytes>{ { 1, 2, 3 } }, { { 1 }, { 2 }, { 3 } } }) {
        const Got g = get(jpegPasses(48, 32, p, sampling));
        CHECK(g.ok && at(g, 0, 40, 30) == 0xFF808080);
    }

    // Working memory of 512 MB to the byte (8192 x 8192 at 4:2:2: four for the coefficients, four for the canvas) leaves
    // no room for the picture: refused at once, not after the decoder has done its work.
    static int decoded;
    decoded = 0;
    env = shown(100, 100);
    env.jpeg = [](const uint8_t*, size_t, uint32_t, uint32_t, uint32_t*, uint32_t, const std::function<void(uint32_t, uint32_t)>&, const std::atomic<bool>*, Failure& why) {
        ++decoded;
        why = failure(CU_IMAGE_ERR_DAMAGED, "decoder");
        return false;
    };
    b = jpegPasses(16, 8, { { 1 }, { 2 }, { 3 } }, 0x21);
    const size_t sof = 2 + 69;                                             // behind the table
    CHECK(b[sof + 1] == 0xC0);
    b[sof + 5] = b[sof + 7] = 0x20;                                        // 8192 x 8192
    b[sof + 6] = b[sof + 8] = 0;
    Got g = get(b, env);
    CHECK(g.why.code == CU_IMAGE_ERR_TOO_LARGE && strstr(g.why.reason, "need 513 MB at the size asked for") && !decoded);
    b[sof + 5] = 0x1F;                                                     // one row less fits
    b[sof + 6] = 0xFF;
    g = get(b, env);
    CHECK(g.why.code == CU_IMAGE_ERR_DAMAGED && decoded == 1);
}

// What this thread has worked: other programs do not count.
unsigned long long cpuMs()
{
    FILETIME a, b, kernel, user;
    GetThreadTimes(GetCurrentThread(), &a, &b, &kernel, &user);
    return (((unsigned long long)kernel.dwHighDateTime + user.dwHighDateTime) << 32) / 10000 + ((unsigned long long)kernel.dwLowDateTime + user.dwLowDateTime) / 10000;
}

// The files that take longest among those that are read ("long"): the most pixels, with the most work each.
void slowest()
{
    auto time = [](const char* what, const Bytes& b, uint32_t shownH) {
        const ULONGLONG t = GetTickCount64(), cpu = cpuMs();
        const Got g = get(b, shown(0, shownH));
        printf("  %-52s %6.1f MB %7llu ms, %7llu ms of them working  %s\n", what, (double)b.size() / 1048576, GetTickCount64() - t, cpuMs() - cpu, g.ok ? "read" : g.why.reason);
        fflush(stdout);
    };
    time("GIF, 18 frames of 1 x 1 on 6400 x 6400", slowGif(6400, 18), 100);
    time("GIF, 1000 frames of 1 x 1 on 866 x 866", slowGif(866, 1000), 100);
    time("WebP, 18 frames of 2 x 2 on 6400 x 6400", slowWebp(6400, 18), 100);
    time("WebP, 1000 frames of 2 x 2 on 866 x 866", slowWebp(866, 1000), 100);
    for (bool interlaced : { false, true }) {              // 375 frames of 1000 x 1000, 16 bit; one row stays empty, so that both passes go to the end
        Bytes r, b = pngStart(), actl;
        auto rows = [&](uint32_t w, uint32_t h) {
            for (uint32_t y = 0; y < h; ++y) {
                r.push_back(4);
                for (uint32_t x = 0; x < w * 8; ++x) r.push_back(y == 1 ? 0x35 : x % 61 == 0 && y % 7 == 0 && y ? (uint8_t)(x * 7 + y) : 0);
            }
        };
        static const uint32_t p[7][4] = { { 0, 0, 8, 8 }, { 4, 0, 8, 8 }, { 0, 4, 4, 8 }, { 2, 0, 4, 4 }, { 0, 2, 2, 4 }, { 1, 0, 2, 2 }, { 0, 1, 1, 2 } };
        if (!interlaced) rows(1000, 1000);
        else for (auto& s : p) rows((1000 - s[0] + s[2] - 1) / s[2], (1000 - s[1] + s[3] - 1) / s[3]);
        const Bytes d = zip(r);
        chunk(b, "IHDR", ihdr(1000, 1000, 16, 6, interlaced));
        be32(actl, 375);
        be32(actl, 0);
        chunk(b, "acTL", actl);
        uint32_t seq = 0;
        for (int i = 0; i < 375; ++i) {
            chunk(b, "fcTL", fctl(seq++, Fc{ 1000, 1000, 0, 0, 1, 10, 2, 1, {} }));
            Bytes f;
            if (i) be32(f, seq++);
            add(f, d);
            chunk(b, i ? "fdAT" : "IDAT", f);
        }
        chunk(b, "IEND", {});
        time(interlaced ? "PNG, 375 frames of 1000 x 1000, 16 bit, interlaced" : "PNG, 375 frames of 1000 x 1000, 16 bit", b, 200);
    }
    {   // as many empty blocks between the pixels as are let through, on top of the most pixels
        Bytes r;
        time("PNG, 500 frames of 1000 x 750, 16 bit, padded",
             [&] {
                 Bytes b = pngStart(), actl;
                 chunk(b, "IHDR", ihdr(1000, 750, 16, 6));
                 be32(actl, 500);
                 be32(actl, 0);
                 chunk(b, "acTL", actl);
                 r.assign(8001 * 750, 0);
                 for (size_t y = 0; y < 750; ++y) r[y * 8001] = 4;
                 const Bytes d = padded(r, 200000);
                 uint32_t seq = 0;
                 for (int i = 0; i < 500; ++i) {
                     chunk(b, "fcTL", fctl(seq++, Fc{ 1000, 750, 0, 0, 1, 10, 2, 1, {} }));
                     Bytes f;
                     if (i) be32(f, seq++);
                     add(f, d);
                     chunk(b, i ? "fdAT" : "IDAT", f);
                 }
                 chunk(b, "IEND", {});
                 return b;
             }(), 200);
    }
    {   // pixels that hardly pack
        const Bytes d = rgba(1000, 1000, [](uint32_t x, uint32_t y) { return y ? ((x * 2654435761u ^ y * 2246822519u) >> 7 & 0x070707) | 0xFF000000u : 0u; });
        time("PNG, frames of 1000 x 1000 that hardly pack",
             apng(1000, 1000, std::vector<Fc>((std::min<size_t>)(1000, (127u << 20) / (d.size() + 60)), Fc{ 1000, 1000, 0, 0, 1, 10, 0, 0, d })), 300);
    }
}

void testLimits()
{
    CHECK(levelCount(1, 1) == 1 && levelCount(32, 32) == 1 && levelCount(33, 1) == 2 && levelCount(8192, 100) == 9);
    CHECK(frameBytes(3, 2) == 24 && frameBytes(64, 65) == (64 * 65 + 32 * 33 + 16 * 17) * 4);
    // The smaller copies: means of 2 x 2, an odd edge counted twice, the picture covers part of the last pixel.
    Got g = get(png(ihdr(65, 33), rgba(65, 33, [](uint32_t x, uint32_t) { return x < 2 ? kRed : x == 64 ? kBlue : x % 2 ? 0u : 0xFFFFFFFFu; })));
    CHECK(g.ok);
    LevelView v = levelView(g.p, 0, 1);
    CHECK(v.w == 33 && v.h == 17 && v.srcW == 32.5f && v.srcH == 16.5f);
    CHECK(v.px[0] == kRed && v.px[1] == 0x80808080 && v.px[32] == kBlue && v.px[33 * 16] == kRed);
    auto pick = [](float w, float h, uint32_t most = 16384) { return pickLevel(1200, 3000, w, h, most); };
    CHECK(pick(1200, 3000) == 0 && pick(601, 1502) == 0 && pick(300, 750) == 1 && pick(74, 185) == 3 && pick(1, 1) == 7);
    CHECK(pick(1, 3000) == 0);                                              // squeezed one way: the larger need counts
    CHECK(pick(1200, 3000, 3000) == 0 && pick(1200, 3000, 2999) == 1 && pick(1200, 3000, 1024) == 2);    // the target takes no more
    CHECK(pick(74, 185, 1024) == 3 && pick(1200, 3000, 0) == 7 && pickLevel(2049, 5, 2049, 5, 1024) == 2);

    // Memory is asked for before it is taken: 70 frames of 1024 x 2048 are over the limit, in a file of a few KB.
    std::vector<Fc> many(70, Fc{ 1, 1, 0, 0, 1, 10, 0, 0, flat(1, 1, 0) });
    many[0] = { 1024, 2048, 0, 0, 1, 10, 0, 0, flat(1024, 2048, 0) };
    CHECK(refused(apng(1024, 2048, many), CU_IMAGE_ERR_TOO_LARGE, "MB"));
    // A mod's share: asked once, with the peak.
    std::vector<uint64_t> asked;
    ReadEnv env;
    env.reserve = [&](uint64_t n) { asked.push_back(n); return false; };
    g = get(png(ihdr(8, 8), flat(8, 8, kRed)), env);
    CHECK(!g.ok && g.why.code == CU_IMAGE_ERR_MOD_MEMORY && asked == std::vector<uint64_t>{ 256 });
    std::atomic<bool> cancel{ true };
    env = {};
    env.cancel = &cancel;
    g = get(png(ihdr(8, 8), flat(8, 8, kRed)), env);
    CHECK(!g.ok && g.why.cancelled && !g.why.code);
}

// --- the visible part, and frames kept smaller --------------------------------------------------------------------------

void testVisible()
{
    // margins on each side, all at once, one lit pixel in each corner, all, nothing; the same when it is kept smaller
    struct Case { uint32_t x0, y0, x1, y1; };
    for (const Case c : { Case{ 3, 0, 40, 30 }, { 0, 4, 40, 30 }, { 0, 0, 35, 30 }, { 0, 0, 40, 24 }, { 3, 4, 35, 24 },
                          { 0, 0, 1, 1 }, { 39, 0, 40, 1 }, { 0, 29, 1, 30 }, { 39, 29, 40, 30 }, { 0, 0, 40, 30 } }) {
        const Bytes b = png(ihdr(40, 30), rect(40, 30, c.x0, c.y0, c.x1, c.y1));
        for (uint32_t shownH : { 0u, 6u }) {
            Got g = get(b, shown(0, shownH));
            CHECK(g.ok && g.p.w == 40 && g.p.h == 30 && isBox(g.p.visible, c.x0, c.y0, c.x1 - c.x0, c.y1 - c.y0));
        }
    }
    for (uint32_t shownH : { 0u, 6u }) {
        Got g = get(png(ihdr(40, 30), flat(40, 30, 0)), shown(0, shownH));
        CHECK(g.ok && g.p.visible.empty() && g.p.visible.w() == 0 && g.p.visible.h() == 0);
        // the line between visible and not: 24 of 255
        g = get(png(ihdr(40, 30), rect(40, 30, 5, 6, 7, 9, 0x18FFFFFF, 0x17FFFFFF)), shown(0, shownH));
        CHECK(g.ok && isBox(g.p.visible, 5, 6, 2, 3));
        // two far apart, given in an order that makes the box grow each way
        g = get(png(ihdr(40, 30), rgba(40, 30, [](uint32_t x, uint32_t y) { return (x == 20 && y == 2) || (x == 4 && y == 9) || (x == 31 && y == 12) ? kBlue : 0u; })), shown(0, shownH));
        CHECK(g.ok && isBox(g.p.visible, 4, 2, 28, 11));
        // over all frames: each lights one corner and is cleared again; then an empty loop
        std::vector<Fc> corners = { { 40, 30, 0, 0, 1, 20, 1, 0, rect(40, 30, 2, 3, 3, 4) } };
        for (auto [x, y] : { std::pair<uint32_t, uint32_t>{ 36, 3 }, { 2, 27 }, { 36, 27 } }) corners.push_back({ 1, 1, x, y, 1, 20, 1, 0, flat(1, 1, kRed) });
        g = get(apng(40, 30, corners), shown(0, shownH));
        CHECK(g.ok && g.p.frames.size() == 4 && isBox(g.p.visible, 2, 3, 35, 25));
        g = get(apng(40, 30, { { 40, 30, 0, 0, 1, 20, 0, 0, flat(40, 30, 0) }, { 1, 1, 7, 7, 1, 20, 0, 0, flat(1, 1, 0x10FFFFFF) } }), shown(0, shownH));
        CHECK(g.ok && g.p.frames.size() == 2 && g.p.visible.empty());
    }
    // a frame that is drawn over later still counts
    Got g = get(apng(40, 30, { { 40, 30, 0, 0, 1, 20, 0, 0, rect(40, 30, 0, 0, 1, 1) }, { 40, 30, 0, 0, 1, 20, 0, 0, rect(40, 30, 9, 9, 12, 12) } }));
    CHECK(g.ok && isBox(g.p.visible, 0, 0, 12, 12));
    // GIF: two frames, the second behind a transparent colour; WebP: still and moving
    std::vector<uint8_t> px(40 * 30, 0);
    px[40 * 5 + 6] = 1;
    const Bytes moving = gif(40, 30, { { 0, 0, 40, 30, 5, 2, 0, px }, { 30, 20, 2, 1, 5, 2, 0, { 0, 2 } } });
    for (uint32_t shownH : { 0u, 6u }) {
        g = get(moving, shown(0, shownH));
        CHECK(g.ok && g.p.frames.size() == 2 && isBox(g.p.visible, 6, 5, 26, 16));
        for (const Bytes& b : { kWebpStill, kWebpAnim }) {
            g = get(b, shown(0, shownH ? 1 : 0));
            CHECK(g.why.code == CU_IMAGE_ERR_NO_CODEC || (g.ok && isBox(g.p.visible, 0, 0, 4, 2)));
        }
    }
}

void testShown()
{
    // Not smaller than 1.5 x the wish: kept as it is. No limit one way.
    Got g = get(png(ihdr(30, 60), flat(30, 60, kRed)), shown(20, 40));
    CHECK(g.ok && g.p.pw == 30 && g.p.ph == 60 && isBox(g.p.kept, 0, 0, 30, 60));
    g = get(png(ihdr(30, 60), flat(30, 60, kRed)), shown(0, 20));
    CHECK(g.ok && g.p.w == 30 && g.p.h == 60 && g.p.pw == 15 && g.p.ph == 30 && g.p.bytes == 15 * 30 * 4);
    g = get(png(ihdr(30, 60), flat(30, 60, kRed)), shown(4, 20));                 // fits into both: 4 wide counts
    CHECK(g.ok && g.p.pw == 6 && g.p.ph == 12);
    g = get(png(ihdr(8192, 1), flat(8192, 1, kRed)), shown(1, 0));                 // the ends of the scale
    CHECK(g.ok && g.p.pw == 2 && g.p.ph == 1 && at(g, 0, 0, 0) == kRed);
    g = get(png(ihdr(3, 8000), flat(3, 8000, kBlue)), shown(0xFFFFFFFF, 1));
    CHECK(g.ok && g.p.pw == 1 && g.p.ph == 2 && g.p.frames[0].px[1] == kBlue);
    // Margins are left out, and only what is visible sets the size; faint pixels around it stay when they can be seen.
    g = get(png(ihdr(400, 400), rect(400, 400, 100, 40, 200, 340)), shown(0, 100));
    CHECK(g.ok && isBox(g.p.kept, 100, 40, 100, 300) && g.p.pw == 50 && g.p.ph == 150);
    g = get(png(ihdr(400, 400), rgba(400, 400, [](uint32_t x, uint32_t y) {
        return x >= 100 && x < 200 && y >= 40 && y < 340 ? kRed : x >= 90 && x < 210 && y >= 30 && y < 350 ? 0x0AFF0000u : 0x03FF0000u; })), shown(0, 100));
    CHECK(g.ok && isBox(g.p.visible, 100, 40, 100, 300) && isBox(g.p.kept, 90, 30, 120, 320) && g.p.pw == 60 && g.p.ph == 160);
    g = get(png(ihdr(100, 100), flat(100, 100, 0)), shown(10, 10));                 // nothing to keep
    CHECK(g.ok && g.p.pw == 1 && g.p.ph == 1 && at(g, 0, 0, 0) == 0);

    // Flat stays flat at every size, a soft edge gets no fringe, and the edge stays where it was.
    for (uint32_t c : { 0xFFFFFFFFu, 0xFF000000u, 0x80FFFFFFu }) for (uint32_t h : { 7u, 20u, 33u, 50u }) {
        g = get(png(ihdr(90, 120), rgba(90, 120, [c](uint32_t x, uint32_t y) { return x > 2 * y ? 0u : c; })), shown(0, h));
        bool flatColour = g.ok, seenAll = false;
        for (uint32_t i = 0; g.ok && i < g.p.pw * g.p.ph; ++i) {
            const uint32_t p = g.p.frames[0].px[i], a = p >> 24;
            const uint32_t want = c & 0xFFFFFF ? a * 0x010101u : 0u;
            flatColour = flatColour && (p & 0xFFFFFF) == want && a <= (c >> 24) + (c >> 24 < 255 ? 12u : 0u);
            seenAll |= a == c >> 24;
        }
        CHECK(flatColour && seenAll);
    }
    g = get(png(ihdr(300, 300), rgba(300, 300, [](uint32_t x, uint32_t) { return x < 150 ? kRed : kBlue; })), shown(0, 100));
    CHECK(g.ok && g.p.pw == 150 && at(g, 0, 0, 0) == kRed && g.p.frames[0].px[72] == kRed && g.p.frames[0].px[77] == kBlue);

    // Every kind gives the frames of a still made from the same pixels; durations as in the file.
    const std::vector<Fc> fr = {
        { 60, 90, 0, 0, 1, 20, 0, 0, rect(60, 90, 10, 10, 50, 80) },
        { 20, 30, 20, 30, 1, 10, 2, 1, flat(20, 30, kBlue) },
        { 10, 10, 10, 10, 1, 25, 1, 0, flat(10, 10, 0) } };
    const Got full = get(apng(60, 90, fr)), less = get(apng(60, 90, fr), shown(0, 30));
    CHECK(full.ok && less.ok && less.p.frames.size() == 3 && isBox(less.p.kept, 10, 10, 40, 70));
    for (uint32_t f = 0; full.ok && less.ok && f < 3; ++f) {
        CHECK(less.p.frames[f].ms == full.p.frames[f].ms);
        // The frame alone, with marks that hold the crop: the same reduction.
        const Bytes one = png(ihdr(60, 90), rgba(60, 90, [&](uint32_t x, uint32_t y) { return at(full, f, x, y); }));
        const Got still = get(one, shown(0, 30));
        CHECK(still.ok && still.p.pw == less.p.pw && still.p.ph == less.p.ph &&
              !memcmp(still.p.frames[0].px.get(), less.p.frames[f].px.get(), (size_t)frameBytes(less.p.pw, less.p.ph)));
    }
    std::vector<uint8_t> px(60 * 90);
    for (size_t i = 0; i < px.size(); ++i) px[i] = (uint8_t)(1 + i / 60 / 30);
    const std::vector<Gf> gf = { { 0, 0, 60, 90, 5, 1, -1, px }, { 20, 30, 1, 1, 5, 0, -1, { 1 } } };
    g = get(gif(60, 90, gf), shown(0, 30));
    CHECK(g.ok && g.p.frames.size() == 2 && g.p.frames[1].ms == 50 && g.p.ph == 45 && at(g, 1, 0, 0) == kRed && g.p.frames[1].px[30 * 44] == kBlue);
    g = get(kWebpAnim, shown(0, 1));
    CHECK(g.why.code == CU_IMAGE_ERR_NO_CODEC || (g.ok && g.p.frames.size() == 2 && g.p.ph == 2 && g.p.pw == 3 && g.p.frames[1].ms == 100 && at(g, 0, 0, 0) >> 24 == 255));

    // Damage in a later frame is still found when the first already shows everything.
    std::vector<Fc> bad(3, Fc{ 60, 90, 0, 0, 1, 20, 0, 0, flat(60, 90, kRed) });
    bad[2].data.back() ^= 1;
    g = get(apng(60, 90, bad), shown(0, 30));
    CHECK(!g.ok && g.why.code == CU_IMAGE_ERR_DAMAGED && g.p.frames.empty());

    // Memory: asked for in two steps, the working buffers first; over the limit with what is kept, or with the buffers alone.
    std::vector<uint64_t> asked;
    ReadEnv env = shown(0, 30);
    env.reserve = [&](uint64_t n) { asked.push_back(n); return true; };
    g = get(apng(60, 90, fr), env);
    CHECK(g.ok && asked == (std::vector<uint64_t>{ 3 * 60 * 90 * 4, frameBytes(less.p.pw, less.p.ph) * 3 }) && g.p.bytes == asked[1]);
    asked = { 1 };
    env.reserve = [&](uint64_t) { const bool first = !asked.empty(); asked.clear(); return first; };
    g = get(apng(60, 90, fr), env);
    CHECK(!g.ok && g.why.code == CU_IMAGE_ERR_MOD_MEMORY);
    std::vector<Fc> many(300, Fc{ 1, 1, 0, 0, 1, 10, 0, 0, flat(1, 1, 0) });
    many[0] = { 1000, 2000, 0, 0, 1, 10, 0, 0, flat(1000, 2000, kRed) };
    g = get(apng(1000, 2000, many), shown(0, 700));
    CHECK(!g.ok && g.why.code == CU_IMAGE_ERR_TOO_LARGE && strstr(g.why.reason, "size asked for"));
    many.assign(2, Fc{ 1, 1, 0, 0, 1, 10, 0, 0, flat(1, 1, 0) });
    many[0] = { kMaxSide, kMaxSide, 0, 0, 1, 10, 0, 0, {} };
    asked.clear();
    env.reserve = [&](uint64_t n) { asked.push_back(n); return true; };
    g = get(apng(kMaxSide, kMaxSide, many), env);
    CHECK(!g.ok && g.why.code == CU_IMAGE_ERR_TOO_LARGE && asked.empty());
}

// 150 frames of 1000 x 2000, opaque everywhere (nothing to leave out), shown 700 high. A build checks what memory it asks
// for; "cubays-image-selftest.exe long" reads it to the end (some seconds).
void testLongLoop(bool whole)
{
    std::vector<Fc> fr(150, Fc{ 1000, 2000, 0, 0, 1, 30, 0, 0, {} });
    const Bytes data = rgba(1000, 2000, [](uint32_t x, uint32_t y) { return 0xFF000000u | (x / 8 * 7 + y / 8 * 3) % 256 * 0x010101u; });
    for (Fc& f : fr) f.data = data;
    const Bytes b = apng(1000, 2000, fr);
    CHECK(refused(b, CU_IMAGE_ERR_TOO_LARGE, "MB"));                                // without the wish
    uint64_t peak = 0;
    int asks = 0;
    ReadEnv env = shown(0, 700);
    env.reserve = [&](uint64_t n) { peak += n; return ++asks < 2 || whole; };
    const ULONGLONG t = GetTickCount64();
    Got g = get(b, env);
    CHECK(asks == 2 && peak == frameBytes(525, 1050) * 150 + 3 * 1000 * 2000 * 4 && peak < kMaxPictureBytes);
    if (!whole) return;
    CHECK(g.ok && g.p.frames.size() == 150 && g.p.pw == 525 && g.p.ph == 1050 && isBox(g.p.visible, 0, 0, 1000, 2000));
    printf("image selftest: 150 frames of 1000 x 2000 for 700 high: %.1f MB kept, %.1f MB at most, %llu ms\n",
           (double)g.p.bytes / 1048576.0, (double)peak / 1048576.0, GetTickCount64() - t);
}

// --- the store ----------------------------------------------------------------------------------------------------------

std::wstring g_dir;
std::vector<std::string> g_lines;
std::mutex g_linesMx;

std::string put(const wchar_t* name, const Bytes& b)
{
    const std::wstring p = g_dir + name;
    FILE* f = nullptr;
    if (_wfopen_s(&f, p.c_str(), L"wb") == 0 && f) {
        fwrite(b.data(), 1, b.size(), f);
        fclose(f);
    }
    char u[1024]{};
    WideCharToMultiByte(CP_UTF8, 0, p.c_str(), -1, u, sizeof u, nullptr, nullptr);
    return u;
}
int wait(Store& s, const char* owner, uint64_t id, DWORD ms = 20000)
{
    for (const ULONGLONG t = GetTickCount64(); GetTickCount64() - t < ms; Sleep(2)) {
        const Item* i = s.find(owner, id);
        if (!i) return -1;
        if (const int st = i->state.load(std::memory_order_acquire); st != CU_IMAGE_STATE_LOADING) return st;
    }
    return -2;
}
bool idle(Store& s, const char* owner)      // everything it released is freed
{
    for (int i = 0; i < 5000 && s.reservedBytes(owner); ++i) Sleep(2);
    return s.reservedBytes(owner) == 0;
}

void testStore()
{
    const std::string good = put(L"good \u6f22\u5b57.png", png(ihdr(64, 64), flat(64, 64, kRed)));
    const std::string broken = put(L"broken.png", { 0x89, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0 });
    Bytes noise;                            // a loop that takes a while: 40 frames of 512 x 1024
    std::vector<Fc> loop(40, Fc{ 512, 1024, 0, 0, 1, 20, 0, 0, rgba(512, 1024, [](uint32_t x, uint32_t y) { return x * 2654435761u ^ y * 40503u; }) });
    const std::string slow = put(L"slow.png", apng(512, 1024, loop));

    Store::Env env;
    env.webp = webpFrames;
    env.log = [](bool, const std::string& l) { std::lock_guard<std::mutex> g(g_linesMx); g_lines.push_back(l); };
    env.modBytes = 200ull << 20;
    uint64_t a = 0, b = 0, c = 0;
    {
        Store s(env);
        CHECK(s.load("one", good.c_str(), 0, 0, a) == CU_IMAGE_OK && a);
        CHECK(wait(s, "one", a) == CU_IMAGE_STATE_READY);
        CHECK(s.find("one", a) && s.find("one", a)->pic.w == 64);
        CHECK(!s.find("two", a) && !s.release("two", a) && s.find("one", a));   // another mod's
        CHECK(!s.find("one", 0) && !s.find("one", a + 1000));
        CHECK(s.release("one", a) && !s.find("one", a) && !s.release("one", a)); // twice
        CHECK(s.load("one", good.c_str(), 0, 0, b) == CU_IMAGE_OK && b != a);          // never used again
        CHECK(s.load("one", broken.c_str(), 0, 0, c) == CU_IMAGE_OK && wait(s, "one", c) == CU_IMAGE_STATE_FAILED);
        CHECK(s.find("one", c)->why.code == CU_IMAGE_ERR_DAMAGED && *s.find("one", c)->why.reason);
        const std::string missing = good + ".missing";
        CHECK(s.load("one", missing.c_str(), 0, 0, c) == CU_IMAGE_OK && wait(s, "one", c) == CU_IMAGE_STATE_FAILED);
        CHECK(s.find("one", c)->why.code == CU_IMAGE_ERR_READ);
        char dir[1024]{};
        WideCharToMultiByte(CP_UTF8, 0, g_dir.c_str(), (int)g_dir.size() - 1, dir, sizeof dir, nullptr, nullptr);
        CHECK(s.load("one", dir, 0, 0, c) == CU_IMAGE_OK && wait(s, "one", c) == CU_IMAGE_STATE_FAILED);   // a folder
        CHECK(s.load("one", "C:\\NUL", 0, 0, c) == CU_IMAGE_OK && wait(s, "one", c) == CU_IMAGE_STATE_FAILED);
        for (const char* p : { "", "figure.png", "C:figure.png", "\\figure.png", "\\\\.\\pipe\\x", "C:\\\xFF\xFE.png" })
            CHECK(s.load("one", p, 0, 0, c) == CU_IMAGE_BAD_ARG && c == 0);
        s.dropOwner("one");
        CHECK(idle(s, "one"));

        // the limit of a mod: 40 x 2.7 MB + the working buffers fit once, not twice; another mod has its own
        CHECK(s.load("one", slow.c_str(), 0, 0, a) == CU_IMAGE_OK && s.load("one", slow.c_str(), 0, 0, b) == CU_IMAGE_OK &&
              s.load("two", slow.c_str(), 0, 0, c) == CU_IMAGE_OK);
        CHECK(wait(s, "one", a) == CU_IMAGE_STATE_READY && wait(s, "one", b) == CU_IMAGE_STATE_FAILED &&
              wait(s, "two", c) == CU_IMAGE_STATE_READY);
        CHECK(s.find("one", b)->why.code == CU_IMAGE_ERR_MOD_MEMORY);
        CHECK(s.reservedBytes("one") == frameBytes(512, 1024) * 40);
        CHECK(s.release("one", a) && s.load("one", slow.c_str(), 0, 0, a) == CU_IMAGE_OK);   // its memory counts again at once
        CHECK(wait(s, "one", a) == CU_IMAGE_STATE_READY);
        CHECK(s.dropOwner("one").size() == 2 && s.find("two", c));
        CHECK(idle(s, "one") && s.reservedBytes("two"));

        // given up while it runs, over and over: nothing stays, no line in the log
        size_t before = 0;
        { std::lock_guard<std::mutex> g(g_linesMx); before = g_lines.size(); }
        for (int i = 0; i < 20; ++i) {
            CHECK(s.load("one", slow.c_str(), 0, 0, a) == CU_IMAGE_OK && s.load("one", slow.c_str(), 0, 0, b) == CU_IMAGE_OK);
            Sleep(i * 3 % 25);
            CHECK(s.dropOwner("one").size() == 2 && !s.find("one", a));
        }
        CHECK(idle(s, "one"));
        { std::lock_guard<std::mutex> g(g_linesMx); CHECK(g_lines.size() == before); }

        for (size_t i = 0; i < kMaxModPictures; ++i) CHECK(s.load("many", broken.c_str(), 0, 0, a) == CU_IMAGE_OK);
        CHECK(s.load("many", broken.c_str(), 0, 0, a) == CU_IMAGE_LIMIT && !a);
        CHECK(s.load("two", good.c_str(), 0, 0, a) == CU_IMAGE_OK);

    }
    {   // the end with a load running: at once, and nothing starts any more
        Store s(env);
        CHECK(s.load("two", slow.c_str(), 0, 0, b) == CU_IMAGE_OK && s.load("two", slow.c_str(), 0, 0, a) == CU_IMAGE_OK);
        while (s.reservedBytes("two") < 100u << 20) Sleep(1);                         // it has asked for its frames
        CHECK(s.find("two", b)->state == CU_IMAGE_STATE_LOADING);
        const ULONGLONG t = GetTickCount64();
        CHECK(s.stop(5000) && GetTickCount64() - t < 1000);
        CHECK(!s.find("two", b) && s.load("two", good.c_str(), 0, 0, a) == CU_IMAGE_FAILED);
    }
    { Store s(env); CHECK(s.stop(0)); }     // never used: no thread
}

// The worker stays in the decoder until it may go on.
std::atomic<bool> g_inDecoder{ false }, g_goOn{ false };
bool pausingWebp(const uint8_t*, size_t, uint32_t w, uint32_t h, uint32_t frames, const std::function<uint32_t*(uint32_t)>& target,
                 const std::atomic<bool>*, Failure&)
{
    g_inDecoder = true;
    while (!g_goOn) Sleep(1);
    for (uint32_t i = 0; i < frames; ++i) {
        uint32_t* px = target(i);
        if (!px) break;
        std::fill(px, px + (size_t)w * h, kRed);
    }
    return true;
}

void testMemory()
{
    const Bytes first = png(ihdr(64, 64), flat(64, 64, kRed));
    const std::string still = put(L"big.png", first), loop = put(L"loop.webp", kWebpAnim);
    Store::Env env;
    env.webp = pausingWebp;
    const uint64_t held = frameBytes(64, 64), loading = 2 * kWebpAnim.size() + 4 * 32;   // the file, one canvas; the decoder: the file, three
    uint64_t a = 0, b = 0;
    for (bool release : { false, true }) {
        // The second picture asks once more for memory, at its end; what is released until then does not count.
        env.modBytes = (std::max)(held + first.size(), held + loading);
        g_inDecoder = g_goOn = false;
        Store s(env);
        CHECK(s.load("one", still.c_str(), 0, 0, a) == CU_IMAGE_OK && wait(s, "one", a) == CU_IMAGE_STATE_READY && s.reservedBytes("one") == held);
        CHECK(s.load("one", loop.c_str(), 0, 1, b) == CU_IMAGE_OK);
        while (!g_inDecoder) Sleep(1);
        CHECK(s.reservedBytes("one") == held + loading);
        if (release) CHECK(s.release("one", a));
        g_goOn = true;
        CHECK(wait(s, "one", b) == (release ? CU_IMAGE_STATE_READY : CU_IMAGE_STATE_FAILED));
        const Item* i = s.find("one", b);
        CHECK(i && (release ? s.reservedBytes("one") == i->pic.bytes : i->why.code == CU_IMAGE_ERR_MOD_MEMORY && s.reservedBytes("one") == held));
    }
    {   // the file counts before it is read
        env.modBytes = first.size() - 1;
        Store s(env);
        CHECK(s.load("one", still.c_str(), 0, 0, a) == CU_IMAGE_OK && wait(s, "one", a) == CU_IMAGE_STATE_FAILED);
        CHECK(s.find("one", a)->why.code == CU_IMAGE_ERR_MOD_MEMORY && s.reservedBytes("one") == 0);
    }
    env.modBytes = kMaxModBytes;
    {   // a decoder that does not come back in time: the end is said to be open, and the worker still ends by itself
        g_inDecoder = g_goOn = false;
        Store s(env);
        CHECK(s.load("one", loop.c_str(), 0, 0, a) == CU_IMAGE_OK);
        while (!g_inDecoder) Sleep(1);
        CHECK(!s.stop(60) && !s.find("one", a));
        g_goOn = true;
        CHECK(s.stop(5000) && s.reservedBytes("one") == 0);
    }
    {   // a file whose opening does not come back, as on a drive that is gone: another program holds it (an oplock)
        const HANDLE f = CreateFileW((g_dir + L"big.png").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                     OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        for (bool stop : { false, true }) {
            OVERLAPPED o{};
            o.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            DeviceIoControl(f, FSCTL_REQUEST_BATCH_OPLOCK, nullptr, 0, nullptr, 0, nullptr, &o);
            CHECK(GetLastError() == ERROR_IO_PENDING);
            Store s(env);
            CHECK(s.load("one", still.c_str(), 0, 0, a) == CU_IMAGE_OK && s.load("one", loop.c_str(), 0, 0, b) == CU_IMAGE_OK);
            CHECK(WaitForSingleObject(o.hEvent, 5000) == WAIT_OBJECT_0);                  // the worker wants to open it
            Sleep(30);
            CHECK(s.find("one", a)->state == CU_IMAGE_STATE_LOADING);
            const ULONGLONG t = GetTickCount64();
            if (stop) CHECK(s.stop(3000));
            else CHECK(s.release("one", a) && wait(s, "one", b, 3000) == CU_IMAGE_STATE_READY);
            CHECK(GetTickCount64() - t < 2000);
            CloseHandle(o.hEvent);
            DWORD none = 0;
            OVERLAPPED ack{};
            DeviceIoControl(f, FSCTL_OPLOCK_BREAK_ACKNOWLEDGE, nullptr, 0, nullptr, 0, &none, &ack);
        }
        CloseHandle(f);
    }

    // Memory runs out at every step of a load, once or for good: the picture fails and says so, nothing stays reserved,
    // and the worker takes the next one.
    const std::vector<Fc> fr(3, Fc{ 40, 30, 0, 0, 1, 20, 2, 0, rect(40, 30, 5, 5, 30, 20) });
    const std::vector<std::pair<const wchar_t*, Bytes>> files = {
        { L"m.png", apng(40, 30, fr) },
        { L"m.gif", gif(40, 30, { { 0, 0, 40, 30, 5, 2, 0, std::vector<uint8_t>(1200, 1) }, { 3, 3, 1, 1, 5, 3, 0, { 2 } } }, kStrings) },
        { L"m.webp", kWebpAnim }, { L"m.jpg", turned(jpeg(40, 24, [](uint32_t x, uint32_t) { return x * 6; }), 6) }, { L"m.bad", { 1, 2, 3 } } };
    env.webp = webpFrames;
    env.jpeg = jpegRows;
    env.log = [](bool, const std::string& l) { std::lock_guard<std::mutex> g(g_linesMx); g_lines.push_back(l + " and more, so that it needs memory"); };
    g_failOnMain = false;
    int steps = 0;
    {
        Store s(env);
        for (const auto& [name, bytes] : files) {
            const std::string path = put(name, bytes);
            auto run = [&](int from, int to) {
                g_allocs = 0;
                g_failFrom = from;
                g_failTo = to;
                g_failArmed = true;
                CHECK(s.load("one", path.c_str(), 0, 10, a) == CU_IMAGE_OK && s.load("one", path.c_str(), 0, 10, b) == CU_IMAGE_OK);
                const int st = wait(s, "one", a), second = wait(s, "one", b);
                g_failArmed = false;
                CHECK((st == CU_IMAGE_STATE_READY || st == CU_IMAGE_STATE_FAILED) && second > 0);
                const Item* i = s.find("one", a);
                CHECK(st == CU_IMAGE_STATE_READY ? !i->pic.frames.empty() : i->pic.frames.empty() && *i->why.reason && !i->reserved);
                const int code = i->why.code;
                CHECK(s.reservedBytes("one") == i->reserved + s.find("one", b)->reserved);
                s.dropOwner("one");
                CHECK(idle(s, "one"));
                return code;
            };
            const int usual = run(0, 0), n = g_allocs / 2;                         // two loads
            int told = 0;
            for (int k = 0; k < n; ++k) for (int to : { k + 1, 1 << 30 }) {
                const int code = run(k, to);
                CHECK(code == usual || code == CU_IMAGE_ERR_NO_MEMORY);
                told += code == CU_IMAGE_ERR_NO_MEMORY;
            }
            CHECK(n > 2 && told > 2);
            steps += n;
            CHECK(run(0, 0) == usual);                                             // and everything works again
        }
    }
    g_failOnMain = true;                                                          // the call itself, on the UI thread
    {
        Store s(env);
        const std::string path = put(L"m.png", files[0].second);
        size_t refusedCalls = 0;
        for (int k = 0; k < 40; ++k) {
            g_allocs = 0;
            g_failFrom = k;
            g_failTo = k + 1;
            int rc = -99;
            g_failArmed = true;
            try { rc = s.load("one", path.c_str(), 0, 0, a); } catch (...) {}
            g_failArmed = false;
            CHECK(rc == CU_IMAGE_OK ? a != 0 && wait(s, "one", a) == CU_IMAGE_STATE_READY : rc == CU_IMAGE_FAILED && a == 0);
            refusedCalls += rc != CU_IMAGE_OK;
        }
        CHECK(refusedCalls > 2 && s.dropOwner("one").size() == 40 - refusedCalls && idle(s, "one"));
    }
    printf("image selftest: memory failed at each of the %d steps of a load\n", steps);
    for (const wchar_t* n : { L"big.png", L"loop.webp", L"m.png", L"m.gif", L"m.webp", L"m.jpg", L"m.bad" }) DeleteFileW((g_dir + n).c_str());
}

// --- random damage ------------------------------------------------------------------------------------------------------

// Changes bytes, cuts, doubles or drops pieces; for PNG the checksums are set right afterwards most of the time, so that
// the damage reaches what lies behind them. Memory is held low by the reserve answer. Counts what was still accepted.
int damageRun(int n, unsigned seed)
{
    const std::vector<Fc> fr = {
        { 24, 18, 0, 0, 1, 20, 0, 0, rgba(24, 18, [](uint32_t x, uint32_t y) { return (x / 5 + y / 4) * 0x35A17C29u; }) },   // small, or every hit lands in it
        { 9, 7, 3, 2, 1, 10, 2, 1, flat(9, 7, 0x800000FF) }, { 5, 5, 1, 1, 1, 10, 1, 1, flat(5, 5, 0x4000FF00) } };
    std::vector<uint8_t> px(24 * 18);
    for (size_t i = 0; i < px.size(); ++i) px[i] = (uint8_t)(i * 7 / 3 & 3);
    const std::vector<Bytes> seeds = {
        apng(24, 18, fr),
        png(ihdr(24, 18, 4, 3, 1), zip(Bytes(600, 0)), [](Bytes& b) { chunk(b, "PLTE", { 1, 2, 3, 4, 5, 6 }); chunk(b, "tRNS", { 9 }); }),
        gif(24, 18, { { 0, 0, 24, 18, 5, 1, -1, px }, { 2, 2, 4, 4, 5, 3, 0, std::vector<uint8_t>(16, 2) } }, kStrings),
        kWebpAnim, kWebpStill, turned(jpeg(24, 18, [](uint32_t x, uint32_t y) { return x * 9 | y * 12 << 8; }), 7), kJpegProgressive,
        webp(vp8x(0x3C) + riff("ICCP", Bytes(20, 7)) + riff("ALPH", kAlph) + riff("VP8 ", kVp8) + kNotes),
        webp(vp8x(0x1E) + riff("ANIM", Bytes(6, 0)) + anmf(riff("VP8 ", kVp8)) + anmf(riff("ALPH", kAlph) + riff("VP8 ", kVp8) + riff("JUNK")) + kNotes),
        jpegPasses(24, 16, { { 1 }, { 2, 3 } }, 0x21) };
    std::mt19937 rng(seed);
    int accepted = 0;
    for (size_t k = 0; k < seeds.size(); ++k) {
        const int before = accepted;
        for (int i = 0; i < n; ++i) {
            Bytes b = seeds[k];
            for (int hits = 1 + rng() % 4; hits > 0 && !b.empty(); --hits) {
                const size_t p = rng() % b.size(), len = 1 + rng() % 16;
                switch (rng() % 7) {
                case 0: case 1: b[p] = (uint8_t)rng(); break;
                case 2: b[p] ^= (uint8_t)(1 << rng() % 8); break;
                case 3: b.resize(p); break;
                case 4: b.erase(b.begin() + p, b.begin() + (std::min)(b.size(), p + len)); break;
                case 5: { const Bytes c(b.begin() + p, b.begin() + (std::min)(b.size(), p + len)); b.insert(b.begin() + p, c.begin(), c.end()); break; }
                default: for (size_t j = p; j < (std::min)(b.size(), p + 4); ++j) b[j] = rng() % 2 ? 0xFF : 0; break;
                }
            }
            if (k < 2 && rng() % 8) {
                for (size_t at = 8; at + 12 <= b.size();) {
                    const size_t len = (size_t)b[at] << 24 | (size_t)b[at + 1] << 16 | (size_t)b[at + 2] << 8 | b[at + 3];
                    if (len > b.size() - at - 12) break;
                    const uint32_t crc = (uint32_t)mz_crc32(MZ_CRC32_INIT, b.data() + at + 4, len + 4);
                    for (int s = 0; s < 4; ++s) b[at + 8 + len + s] = (uint8_t)(crc >> (24 - 8 * s));
                    at += len + 12;
                }
            }
            ReadEnv env;
            env.reserve = [](uint64_t need) { return need <= 64ull << 20; };
            if (rng() % 2) { env.shownW = rng() % 12; env.shownH = rng() % 12; }
            // In a block of exactly its size, so that a read past the end shows under a checking allocator.
            const std::unique_ptr<uint8_t[]> exact(new uint8_t[b.size() + !b.size()]);
            std::copy(b.begin(), b.end(), exact.get());
            env.webp = webpFrames;
            env.jpeg = jpegRows;
            Picture p;
            Failure why;
            const bool ok = read(exact.get(), b.size(), env, p, why);
            accepted += ok;
            const Box& v = p.visible;
            if (ok && (v.x1 > p.w || v.y1 > p.h || p.kept.x1 > p.w || p.kept.y1 > p.h || p.kept.empty() || !p.pw || !p.ph)) CHECK(!"a part outside the picture");
            if (ok ? p.frames.empty() || !p.w || !p.h : !*why.reason || !why.code) CHECK(!"an answer without its details");
        }
        // Enough of them get through to the end, or this run tests only the refusals.
        if (!(g_noWebp && (k == 3 || k == 4))) CHECK((accepted - before) * 200 > n);
    }
    return accepted;
}

} // namespace

int main(int argc, char** argv)
{
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 2;     // for jpeg()
    FILE* quiet = nullptr;
    freopen_s(&quiet, "NUL", "w", stderr);                // the JPEG decoder of Windows complains there about each damaged file
    g_noWebp = get(kWebpStill).why.code == CU_IMAGE_ERR_NO_CODEC;
    if (argc > 2 && !strcmp(argv[1], "fuzz")) {
        const int n = atoi(argv[2]);
        const int accepted = damageRun(n, argc > 3 ? (unsigned)atoi(argv[3]) : 1u);
        printf("image selftest: %d damaged files, %d still pictures, %d failed\n", n * 10, accepted, g_failed);
        return g_failed ? 1 : 0;
    }
    if (argc > 1 && !strcmp(argv[1], "long")) {
        testLongLoop(true);
        slowest();
        return g_failed ? 1 : 0;
    }
    wchar_t tmp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp);
    g_dir = std::wstring(tmp) + L"cubays-image-selftest-" + std::to_wstring(GetCurrentProcessId()) + L"\\";
    CreateDirectoryW(g_dir.c_str(), nullptr);

    testPngKinds();
    testPngDamage();
    testApng();
    testGif();
    testWebp();
    testWebpChunks();
    testJpeg();
    testLimits();
    testWork();
    testDecoderMemory();
    testVisible();
    testShown();
    testLongLoop(false);
    testStore();
    testMemory();
    damageRun(1500, 1);

    for (const wchar_t* n : { L"good \u6f22\u5b57.png", L"broken.png", L"slow.png" }) DeleteFileW((g_dir + n).c_str());
    RemoveDirectoryW(g_dir.c_str());
    printf("image selftest: %d checks, %d failed%s\n", g_checks, g_failed, g_noWebp ? "; NOT CHECKED: WebP pixels, this Windows has no decoder" : "");
    return g_failed ? 1 : 0;
}
