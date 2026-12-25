// The reader behind "cubays.exp.image" (service_image_logic.h). A picture comes from a stranger: every length is checked
// against the bytes that are there before it is used, the size and the number of frames are known (and refused when over
// a limit) before anything of that size is allocated.
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <emmintrin.h>
#include <cubays/service_image.h>
#include "miniz.h"
#include "service_image_logic.h"

namespace cucu::image {

namespace {

// Left with an exception inside this file only: read() turns it into its Failure.
struct Cancelled {};

[[noreturn]] void fail(int code, const char* fmt, ...)
{
    Failure f;
    va_list ap;
    va_start(ap, fmt);
    f.code = code;
    vsnprintf(f.reason, sizeof f.reason, fmt, ap);
    va_end(ap);
    throw f;
}
[[noreturn]] void damaged(const char* what) { fail(CU_IMAGE_ERR_DAMAGED, "The file is damaged: %s.", what); }

struct Span { const uint8_t* p = nullptr; size_t n = 0; };

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
uint32_t be16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
uint32_t le16(const uint8_t* p) { return (uint32_t)p[1] << 8 | p[0]; }
uint32_t le24(const uint8_t* p) { return (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0]; }
uint32_t le32(const uint8_t* p) { return (uint32_t)p[3] << 24 | le24(p); }

// --- pixels -------------------------------------------------------------------------------------------------------------

uint32_t mul255(uint32_t a, uint32_t b)
{
    const uint32_t t = a * b + 128;
    return (t + (t >> 8)) >> 8;
}

uint32_t premul(uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
    if (a == 255) return 0xFF000000u | r << 16 | g << 8 | b;
    if (a == 0) return 0;
    return a << 24 | mul255(r, a) << 16 | mul255(g, a) << 8 | mul255(b, a);
}

uint32_t over(uint32_t dst, uint32_t src)
{
    const uint32_t a = src >> 24;
    if (a == 255 || dst == 0) return src;
    if (a == 0) return dst;
    const uint32_t k = 255 - a;
    return src + (mul255(dst >> 24, k) << 24 | mul255(dst >> 16 & 255, k) << 16 | mul255(dst >> 8 & 255, k) << 8 |
                  mul255(dst & 255, k));
}

// Level 0 is in place: fills the smaller ones, each pixel the mean of 2 x 2 (an odd last row / column counts twice).
void fillLevels(uint32_t* px, uint32_t w, uint32_t h, const std::atomic<bool>* cancel)
{
    const int levels = levelCount(w, h);
    for (int l = 1; l < levels; ++l) {
        const uint32_t nw = (w + 1) / 2, nh = (h + 1) / 2;
        uint32_t* out = px + (size_t)w * h;
        for (uint32_t y = 0; y < nh; ++y) {
            if (cancel && *cancel) throw Cancelled{};
            const uint32_t* a = px + (size_t)w * (2 * y);
            const uint32_t* b = 2 * y + 1 < h ? a + w : a;
            uint32_t* o = out + (size_t)nw * y;
            for (uint32_t x = 0; x < nw; ++x) {
                const uint32_t x0 = 2 * x, x1 = x0 + 1 < w ? x0 + 1 : x0;
                constexpr uint32_t m = 0x00FF00FFu;
                const uint32_t lo = (a[x0] & m) + (a[x1] & m) + (b[x0] & m) + (b[x1] & m) + 0x00020002u;
                const uint32_t hi = (a[x0] >> 8 & m) + (a[x1] >> 8 & m) + (b[x0] >> 8 & m) + (b[x1] >> 8 & m) + 0x00020002u;
                o[x] = (lo >> 2 & m) | (hi >> 2 & m) << 8;
            }
        }
        px = out;
        w = nw;
        h = nh;
    }
}

// --- frames -------------------------------------------------------------------------------------------------------------

enum class Dispose { Keep, Clear, Previous };

struct FrameSpec {
    uint32_t x = 0, y = 0, w = 0, h = 0, ms = 0;
    Dispose dispose = Dispose::Keep;
    bool blend = false;                // false: the rectangle is replaced
};

uint32_t shownMs(uint64_t ms) { return ms < kMinFrameMs ? 100u : (uint32_t)std::min<uint64_t>(ms, 0x7FFFFFFF); }

// Catmull-Rom weights to bring n pixels to m; to fewer: stretched over the pixels that fall together.
struct Weights {
    uint32_t taps = 0;
    std::vector<uint32_t> first;       // per result pixel: its first source pixel
    std::vector<float> w;              // per result pixel: `taps` weights, their sum is 1
    Weights(uint32_t n, uint32_t m) : taps(std::min(n, (uint32_t)std::ceil(std::max(4.0 * n / m, 4.0)) + 1)), first(m), w((size_t)m * taps)
    {
        const double step = (double)n / m, span = std::max(step, 1.0);
        for (uint32_t i = 0; i < m; ++i) {
            const double mid = (i + 0.5) * step;
            first[i] = (uint32_t)std::clamp(std::floor(mid - 2 * span), 0.0, (double)(n - taps));
            double sum = 0;
            for (int pass = 0; pass < 2; ++pass)
                for (uint32_t t = 0; t < taps; ++t) {
                    const double x = std::abs((first[i] + t + 0.5 - mid) / span);
                    const double v = x < 1 ? (1.5 * x - 2.5) * x * x + 1 : x < 2 ? ((-0.5 * x + 2.5) * x - 4) * x + 2 : 0;
                    if (!pass) sum += v;
                    else w[(size_t)i * taps + t] = (float)(v / sum);
                }
        }
    }
};

// The pixels of `box` of a picture `w` wide -> out, ow x oh. Averaging instead makes the picture
// visibly softer once it is drawn (measured). Flat colours stay flat: colour and alpha get the same weights, and what
// the filter overshoots is cut off, so no edge gets a fringe.
void reduce(const uint32_t* px, uint32_t w, const Box& box, uint32_t* out, uint32_t ow, uint32_t oh, const std::atomic<bool>* cancel)
{
    px += (size_t)w * box.y0 + box.x0;
    if (ow == box.w() && oh == box.h()) {
        for (uint32_t y = 0; y < oh; ++y) std::memcpy(out + (size_t)ow * y, px + (size_t)w * y, (size_t)ow * 4);
        return;
    }
    const Weights wx(box.w(), ow), wy(box.h(), oh);
    std::vector<float> rows((size_t)wy.taps * ow * 4);             // the last source rows, already narrowed
    std::vector<const float*> from(wy.taps);
    const __m128i zero = _mm_setzero_si128();
    const __m128 full = _mm_set1_ps(255.f);
    uint32_t next = 0;
    for (uint32_t y = 0; y < oh; ++y) {
        if (cancel && *cancel) throw Cancelled{};
        next = std::max(next, wy.first[y]);
        for (; next < wy.first[y] + wy.taps; ++next) {
            const uint32_t* s = px + (size_t)w * next;
            float* r = &rows[(size_t)(next % wy.taps) * ow * 4];
            for (uint32_t x = 0; x < ow; ++x) {
                const uint32_t* p = s + wx.first[x];
                const float* k = &wx.w[(size_t)x * wx.taps];
                __m128 sum = _mm_setzero_ps();
                for (uint32_t t = 0; t < wx.taps; ++t) {
                    const __m128i v = _mm_unpacklo_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128((int)p[t]), zero), zero);
                    sum = _mm_add_ps(sum, _mm_mul_ps(_mm_cvtepi32_ps(v), _mm_set1_ps(k[t])));
                }
                _mm_storeu_ps(r + (size_t)x * 4, sum);
            }
        }
        for (uint32_t t = 0; t < wy.taps; ++t) from[t] = &rows[(size_t)((wy.first[y] + t) % wy.taps) * ow * 4];
        const float* k = &wy.w[(size_t)y * wy.taps];
        uint32_t* o = out + (size_t)ow * y;
        for (uint32_t x = 0; x < ow; ++x) {
            __m128 sum = _mm_setzero_ps();
            for (uint32_t t = 0; t < wy.taps; ++t)
                sum = _mm_add_ps(sum, _mm_mul_ps(_mm_loadu_ps(from[t] + (size_t)x * 4), _mm_set1_ps(k[t])));
            sum = _mm_max_ps(_mm_min_ps(sum, full), _mm_setzero_ps());
            sum = _mm_min_ps(sum, _mm_shuffle_ps(sum, sum, _MM_SHUFFLE(3, 3, 3, 3)));      // no colour above its alpha
            const __m128i v = _mm_cvtps_epi32(sum);
            o[x] = (uint32_t)_mm_cvtsi128_si32(_mm_packus_epi16(_mm_packs_epi32(v, v), v));
        }
    }
}

constexpr double kSpare = 1.5;         // kept pixels per shown pixel, each way: from here on it looks like the full size
constexpr uint32_t kFaintAlpha = 4;    // below it a pixel may be left out: cutting there changes the screen by 3 of 255

// Builds the complete frames. Its memory is asked for before it is allocated.
//
// With a wish (ReadEnv::shownW / shownH) smaller than the file the frames keep only the part of the canvas that is not
// empty in all of them, at kSpare times the size the visible part is shown at. Both are known only after every frame was
// seen, so the reader goes through an animation twice:
//     do { for (each frame, until b.seen()) ...compose() or add(), finish()... } while (b.again());
class Builder {
public:
    Builder(Picture& p, const ReadEnv& env) : p_(p), env_(env) {}

    struct Load {
        uint64_t pixels = 0;           // of all frames, where that is more than w * h each
        size_t scans = 0;              // JPEG: how often the file goes over the picture
        uint64_t decoder = 0;          // memory the Windows decoder takes for itself
        bool deep = false;             // PNG with more than 8 bits: twice the bytes to unpack, twice the time
    };
    void begin(uint32_t w, uint32_t h, uint32_t frames, bool composed, const Load& load = {})
    {
        checkWork(w, h, frames, load);
        p_.w = p_.pw = w;
        p_.h = p_.ph = h;
        p_.kept = { 0, 0, w, h };
        checkFrames(frames);
        count_ = frames;
        less_ = (env_.shownW && env_.shownW * kSpare < w) || (env_.shownH && env_.shownH * kSpare < h);
        measuring_ = less_ && frames > 1;
        work_ = (composed ? 3ull : less_ ? 1ull : 0ull) * w * h * 4 + load.decoder;
        if (less_) {
            checkMemory(work_ + frameBytes(1, 1) * frames);     // the least that will be kept: no work for a picture that cannot fit
            reserve(work_);
        } else take(work_);
        if (composed || less_) canvas_.assign((size_t)w * h, 0);
        if (composed) region_.resize((size_t)w * h);
    }

    static void checkSize(uint32_t w, uint32_t h)
    {
        if (!w || !h) damaged("its size is zero");
        if (w > kMaxSide || h > kMaxSide)
            fail(CU_IMAGE_ERR_TOO_LARGE, "The picture is too large: %u x %u pixels, the limit is %u x %u.", w, h, kMaxSide, kMaxSide);
    }
    static void checkFrames(size_t n)
    {
        if (n > kMaxFrames) fail(CU_IMAGE_ERR_TOO_LARGE, "The picture has more than %u frames.", kMaxFrames);
    }
    // Every frame costs the time of its whole canvas, even one that changes a single pixel: a file of 50 KB could keep the
    // worker for a quarter of an hour.
    static void checkWork(uint32_t w, uint32_t h, uint32_t frames, const Load& load)
    {
        const size_t n = load.scans ? load.scans : frames;
        const uint64_t pixels = std::max(load.pixels, (uint64_t)w * h * n) * (load.deep ? 2 : 1);
        if (pixels > kMaxFramePixels)
            fail(CU_IMAGE_ERR_TOO_LARGE, "The picture is too large: %u x %u pixels in %zu %s are %llu million pixels, the limit is %llu million.",
                 w, h, n, load.scans ? "passes" : load.deep ? "frames (16 bit, counted twice)" : "frames",
                 (unsigned long long)(pixels / 1000000), (unsigned long long)(kMaxFramePixels / 1000000));
    }

    // The first of two passes needs no more frames: the whole canvas is visible.
    bool seen() const { return measuring_ && p_.visible.w() == p_.w && p_.visible.h() == p_.h; }
    // After a pass: true when the frames are wanted once more, from the first.
    bool again()
    {
        if (!measuring_) return false;
        measuring_ = false;
        shrink();
        std::fill(canvas_.begin(), canvas_.end(), 0u);
        return true;
    }

    // The w * h pixels of the next complete frame, to be filled by the caller, then finish().
    uint32_t* add(uint32_t ms)
    {
        ms_ = ms;
        if (less_) return canvas_.data();
        return push();
    }
    void finish()
    {
        const uint32_t* px = less_ ? canvas_.data() : p_.frames.back().px.get();
        if (!less_ || measuring_ || count_ == 1) growBox(p_.visible, px, p_.w, p_.h, kVisibleAlpha);
        if (less_) {
            if (measuring_ || count_ == 1) growBox(ink_, px, p_.w, p_.h, kFaintAlpha);
            if (measuring_) return;
            if (count_ == 1) shrink();
            reduce(px, p_.w, p_.kept, push(), p_.pw, p_.ph, env_.cancel);
        }
        fillLevels(p_.frames.back().px.get(), p_.pw, p_.ph, env_.cancel);
    }

    // An animation: where the rectangle of the next frame goes (f.w * f.h pixels), then compose(f).
    uint32_t* region() { return region_.data(); }
    void compose(const FrameSpec& f)
    {
        if (f.dispose == Dispose::Previous) saved_ = canvas_;
        for (uint32_t y = 0; y < f.h; ++y) {
            uint32_t* d = &canvas_[(size_t)p_.w * (f.y + y) + f.x];
            const uint32_t* s = &region_[(size_t)f.w * y];
            if (f.blend) for (uint32_t x = 0; x < f.w; ++x) d[x] = over(d[x], s[x]);
            else std::memcpy(d, s, (size_t)f.w * 4);
        }
        uint32_t* to = add(f.ms);
        if (!less_) std::memcpy(to, canvas_.data(), canvas_.size() * 4);
        finish();
        if (f.dispose == Dispose::Previous) canvas_.swap(saved_);
        else if (f.dispose == Dispose::Clear)
            for (uint32_t y = 0; y < f.h; ++y) std::memset(&canvas_[(size_t)p_.w * (f.y + y) + f.x], 0, (size_t)f.w * 4);
    }

private:
    uint32_t* push()
    {
        Frame f;
        f.px = std::make_unique_for_overwrite<uint32_t[]>((size_t)(frameBytes(p_.pw, p_.ph) / 4));
        f.ms = ms_;
        p_.frames.push_back(std::move(f));
        return p_.frames.back().px.get();
    }
    void checkMemory(uint64_t peak) const
    {
        if (peak > kMaxPictureBytes)
            fail(CU_IMAGE_ERR_TOO_LARGE, "The picture is too large: %u x %u pixels in %u frame%s need %llu MB%s, the limit is %llu MB.",
                 p_.w, p_.h, count_, count_ == 1 ? "" : "s", (unsigned long long)((peak + (1 << 20) - 1) >> 20), less_ ? " at the size asked for" : "",
                 (unsigned long long)(kMaxPictureBytes >> 20));
    }
    void reserve(uint64_t bytes)
    {
        if (env_.reserve && !env_.reserve(bytes)) throw overModMemory();
    }
    // The size of the frames is settled: asks for their memory and `more`.
    void take(uint64_t more)
    {
        p_.bytes = frameBytes(p_.pw, p_.ph) * count_;
        checkMemory(p_.bytes + work_);
        reserve(p_.bytes + more);
        p_.frames.reserve(count_);
    }
    // Every frame was seen: which part of the canvas is kept, and how small.
    void shrink()
    {
        const uint32_t vw = p_.visible.empty() ? p_.w : p_.visible.w(), vh = p_.visible.empty() ? p_.h : p_.visible.h();
        double s = 1;
        if (env_.shownW) s = std::min(s, env_.shownW * kSpare / vw);
        if (env_.shownH) s = std::min(s, env_.shownH * kSpare / vh);
        p_.kept = ink_.empty() ? Box{ 0, 0, 1, 1 } : ink_;
        p_.pw = std::clamp((uint32_t)std::ceil(p_.kept.w() * s), 1u, p_.kept.w());
        p_.ph = std::clamp((uint32_t)std::ceil(p_.kept.h() * s), 1u, p_.kept.h());
        take(0);
    }

    Picture& p_;
    const ReadEnv& env_;
    uint32_t count_ = 0, ms_ = 0;
    uint64_t work_ = 0;
    bool less_ = false;                // frames are built on canvas_ and kept smaller
    bool measuring_ = false;           // the first of two passes
    Box ink_;                          // every pixel that is not faint
    std::vector<uint32_t> canvas_, region_, saved_;
};

void checkInside(const FrameSpec& f, uint32_t w, uint32_t h)
{
    if (!f.w || !f.h) damaged("a frame has no size");
    if (f.x > w || f.w > w - f.x || f.y > h || f.h > h - f.y) damaged("a frame lies outside the picture");
}

// --- PNG and animated PNG -----------------------------------------------------------------------------------------------

// One zlib stream spread over several chunks, given out piece by piece; its checksum is checked at the end. What it
// holds beyond the pixels is left alone, as browsers do, and with it the checksum.
class Inflate {
public:
    // What went in and came out, over all frames. Packed data may consist of empty blocks: 100 MB of them take a minute and
    // give nothing. Real data always gives about its own size at least.
    struct Flow { size_t in = 0, out = 0; };
    Inflate(const std::vector<Span>& segs, Flow& flow, const std::atomic<bool>* cancel) : flow_(flow), cancel_(cancel)
    {
        for (const Span& s : segs) if (s.n) segs_.push_back(s);
        tinfl_init(&d_);
    }
    void read(uint8_t* dst, size_t n)
    {
        while (n) {
            if (!avail_) {
                if (done_) damaged("a frame holds too few pixels");
                fill();
                continue;
            }
            const size_t k = std::min(n, avail_);
            std::memcpy(dst, dict_ + at_, k);
            dst += k;
            n -= k;
            at_ += k;
            avail_ -= k;
        }
    }
    void end()
    {
        while (!avail_ && !done_) fill();
    }

private:
    void fill()
    {
        if (cancel_ && *cancel_) throw Cancelled{};
        if (seg_ >= segs_.size()) damaged("a frame ends early");
        const Span& s = segs_[seg_];
        size_t in = std::min<size_t>(s.n - pos_, 1 << 16), out = sizeof dict_ - next_;    // a large one may hold no pixels at all
        const bool more = seg_ + 1 < segs_.size() || pos_ + in < s.n;
        const tinfl_status st = tinfl_decompress(&d_, s.p + pos_, &in, dict_, dict_ + next_, &out,
            TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_COMPUTE_ADLER32 | (more ? TINFL_FLAG_HAS_MORE_INPUT : 0));
        at_ = next_;
        avail_ = out;
        next_ = (next_ + out) & (sizeof dict_ - 1);
        pos_ += in;
        if (st == TINFL_STATUS_FAILED_CANNOT_MAKE_PROGRESS) damaged("a frame ends early");
        if (st == TINFL_STATUS_ADLER32_MISMATCH) damaged("a checksum is wrong");
        if (st < 0) damaged("a frame cannot be unpacked");
        flow_.in += in;
        flow_.out += out;
        if (flow_.in >= 1 << 20) {
            if (flow_.out < flow_.in / 4 * 3) damaged("a frame is packed into more bytes than it has");
            flow_ = {};
        }
        done_ = st == TINFL_STATUS_DONE;
        if (!done_ && pos_ == s.n && st == TINFL_STATUS_NEEDS_MORE_INPUT) { ++seg_; pos_ = 0; }
    }

    Flow& flow_;
    const std::atomic<bool>* cancel_;
    std::vector<Span> segs_;
    size_t seg_ = 0, pos_ = 0;
    tinfl_decompressor d_{};
    uint8_t dict_[TINFL_LZ_DICT_SIZE];
    size_t next_ = 0, at_ = 0, avail_ = 0;
    bool done_ = false;
};

struct PngFormat {
    uint32_t depth = 8, color = 6;
    bool interlaced = false;
    uint32_t channels = 4;
    uint32_t palette[256]{};           // a pixel may name a colour that is not in it: black, as browsers show it
    uint32_t paletteSize = 0;
    bool keyed = false;                // tRNS of a grey or colour picture: this one sample value is transparent
    uint32_t key[3]{};
};

uint32_t to8(uint32_t v16) { return (v16 * 255 + 32895) >> 16; }

// Filter 4 for whole pixels of N bytes: every byte gets the one of left, above and above left that is nearest to
// left + above - above left. Several times as fast as byte by byte.
template <size_t N> void paeth(uint8_t* row, const uint8_t* up, size_t n)
{
    const __m128i zero = _mm_setzero_si128();
    auto get = [&](const uint8_t* p) { uint64_t v = 0; std::memcpy(&v, p, N); return _mm_unpacklo_epi8(_mm_cvtsi64_si128((long long)v), zero); };
    auto abs = [&](__m128i v) { return _mm_max_epi16(v, _mm_sub_epi16(zero, v)); };
    auto pick = [](__m128i mask, __m128i yes, __m128i no) { return _mm_or_si128(_mm_and_si128(mask, yes), _mm_andnot_si128(mask, no)); };
    __m128i a = zero, c = zero;
    for (size_t i = 0; i + N <= n; i += N) {
        const __m128i b = get(up + i), pa = _mm_sub_epi16(b, c), pb = _mm_sub_epi16(a, c);
        const __m128i da = abs(pa), db = abs(pb), dc = abs(_mm_add_epi16(pa, pb)), least = _mm_min_epi16(dc, _mm_min_epi16(da, db));
        const __m128i guess = pick(_mm_cmpeq_epi16(least, da), a, pick(_mm_cmpeq_epi16(least, db), b, c));
        a = _mm_and_si128(_mm_add_epi16(get(row + i), guess), _mm_set1_epi16(255));
        c = b;
        const uint64_t v = (uint64_t)_mm_cvtsi128_si64(_mm_packus_epi16(a, a));
        std::memcpy(row + i, &v, N);
    }
}

void unfilter(uint8_t* row, const uint8_t* up, size_t n, size_t bpp, int filter)
{
    switch (filter) {
    case 0: break;
    case 1: for (size_t i = bpp; i < n; ++i) row[i] = (uint8_t)(row[i] + row[i - bpp]); break;
    case 2: for (size_t i = 0; i < n; ++i) row[i] = (uint8_t)(row[i] + up[i]); break;
    case 3:
        for (size_t i = 0; i < n; ++i) row[i] = (uint8_t)(row[i] + (((i >= bpp ? row[i - bpp] : 0) + up[i]) >> 1));
        break;
    case 4:
        if (bpp == 3) return paeth<3>(row, up, n);
        if (bpp == 4) return paeth<4>(row, up, n);
        if (bpp == 6) return paeth<6>(row, up, n);
        if (bpp == 8) return paeth<8>(row, up, n);
        for (size_t i = 0; i < n; ++i) {
            const int a = i >= bpp ? row[i - bpp] : 0, b = up[i], c = i >= bpp ? up[i - bpp] : 0;
            const int pa = std::abs(b - c), pb = std::abs(a - c), pc = std::abs(a + b - 2 * c);
            row[i] = (uint8_t)(row[i] + (pa <= pb && pa <= pc ? a : pb <= pc ? b : c));
        }
        break;
    default: damaged("an unknown row filter");
    }
}

// `n` pixels of one unfiltered row -> every `step`-th pixel of `out`.
void convertRow(const PngFormat& f, const uint8_t* s, uint32_t n, uint32_t* out, uint32_t step)
{
    if (f.color == 6 && f.depth == 8) {
        for (uint32_t i = 0; i < n; ++i, s += 4) out[(size_t)i * step] = premul(s[0], s[1], s[2], s[3]);
        return;
    }
    if (f.color == 6) {
        for (uint32_t i = 0; i < n; ++i, s += 8) out[(size_t)i * step] = premul(to8(be16(s)), to8(be16(s + 2)), to8(be16(s + 4)), to8(be16(s + 6)));
        return;
    }
    if (f.color == 3) {
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t bit = i * f.depth;
            const uint32_t v = f.depth == 8 ? s[i] : s[bit >> 3] >> (8 - f.depth - (bit & 7)) & ((1u << f.depth) - 1);
            out[(size_t)i * step] = f.palette[v];
        }
        return;
    }
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t v[4]{};
        for (uint32_t c = 0; c < f.channels; ++c) {
            if (f.depth == 16) v[c] = be16(s + ((size_t)i * f.channels + c) * 2);
            else if (f.depth == 8) v[c] = s[(size_t)i * f.channels + c];
            else v[c] = s[i * f.depth >> 3] >> (8 - f.depth - (i * f.depth & 7)) & ((1u << f.depth) - 1);   // grey only
        }
        const bool grey = f.color == 0 || f.color == 4;
        const bool clear = f.keyed && v[0] == f.key[0] && (grey || (v[1] == f.key[1] && v[2] == f.key[2]));
        for (uint32_t c = 0; c < f.channels; ++c)
            v[c] = f.depth == 16 ? to8(v[c]) : f.depth == 8 ? v[c] : v[c] * 255 / ((1u << f.depth) - 1);
        const uint32_t a = clear ? 0 : f.color == 4 ? v[1] : 255;
        out[(size_t)i * step] = grey ? premul(v[0], v[0], v[0], a) : premul(v[0], v[1], v[2], a);
    }
}

void decodePng(const PngFormat& f, const std::vector<Span>& data, uint32_t w, uint32_t h, uint32_t* out,
               Inflate::Flow& flow, const std::atomic<bool>* cancel)
{
    struct Pass { uint32_t x0, y0, dx, dy; };
    static const Pass kAdam7[7] = { { 0, 0, 8, 8 }, { 4, 0, 8, 8 }, { 0, 4, 4, 8 }, { 2, 0, 4, 4 }, { 0, 2, 2, 4 }, { 1, 0, 2, 2 }, { 0, 1, 1, 2 } };
    static const Pass kWhole[1] = { { 0, 0, 1, 1 } };
    const Pass* passes = f.interlaced ? kAdam7 : kWhole;
    const size_t bpp = std::max<size_t>(1, f.channels * f.depth / 8);
    auto z = std::make_unique<Inflate>(data, flow, cancel);
    std::vector<uint8_t> row, up;
    for (int p = 0; p < (f.interlaced ? 7 : 1); ++p) {
        const Pass& s = passes[p];
        if (w <= s.x0 || h <= s.y0) continue;
        const uint32_t pw = (w - s.x0 + s.dx - 1) / s.dx, ph = (h - s.y0 + s.dy - 1) / s.dy;
        const size_t n = ((size_t)pw * f.channels * f.depth + 7) / 8;
        row.resize(n);
        up.assign(n, 0);
        for (uint32_t y = 0; y < ph; ++y) {
            if (cancel && *cancel) throw Cancelled{};
            uint8_t filter = 0;
            z->read(&filter, 1);
            z->read(row.data(), n);
            unfilter(row.data(), up.data(), n, bpp, filter);
            convertRow(f, row.data(), pw, out + (size_t)w * (s.y0 + (size_t)y * s.dy) + s.x0, s.dx);
            row.swap(up);
        }
    }
    z->end();
}

constexpr size_t kMaxChunks = 500000;  // the list of them stays small beside the file; a normal file has a few thousand
constexpr uint8_t kPngSig[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };   // cubase-number-ok: the first bytes of every PNG file
constexpr uint32_t tag(const char (&t)[5])
{
    return (uint32_t)(uint8_t)t[0] << 24 | (uint32_t)(uint8_t)t[1] << 16 | (uint32_t)(uint8_t)t[2] << 8 | (uint8_t)t[3];
}

void readPng(const uint8_t* d, size_t size, const ReadEnv& env, Picture& out)
{
    struct Anim { FrameSpec f; std::vector<Span> data; };
    PngFormat fmt;
    uint32_t w = 0, h = 0, wanted = 0, seq = 0;
    uint8_t alpha[256];
    std::memset(alpha, 255, sizeof alpha);
    bool animated = false, seenData = false, seenEnd = false;
    std::vector<Span> still;
    std::vector<Anim> frames;

    size_t at = sizeof kPngSig;
    for (size_t chunks = 0; !seenEnd; ++chunks) {
        if (chunks > kMaxChunks) fail(CU_IMAGE_ERR_TOO_LARGE, "The PNG file is cut into more than %zu pieces.", kMaxChunks);
        if (env.cancel && *env.cancel) throw Cancelled{};
        if (size - at < 12) damaged("it ends early");
        const uint32_t n = be32(d + at), type = be32(d + at + 4);
        if (n > size - at - 12) damaged("it ends early");
        const uint8_t* p = d + at + 8;
        if (be32(p + n) != (uint32_t)mz_crc32(MZ_CRC32_INIT, d + at + 4, (size_t)n + 4)) damaged("a checksum is wrong");
        at += (size_t)n + 12;
        if (!w && type != tag("IHDR")) damaged("it does not start with its size");
        switch (type) {
        case tag("IHDR"): {
            if (w || n != 13) damaged("its header is wrong");
            w = be32(p);
            h = be32(p + 4);
            Builder::checkSize(w, h);
            fmt.depth = p[8];
            fmt.color = p[9];
            fmt.interlaced = p[12] == 1;
            const bool low = fmt.depth == 1 || fmt.depth == 2 || fmt.depth == 4;
            const bool ok = fmt.color == 0 ? low || fmt.depth == 8 || fmt.depth == 16 : fmt.color == 3 ? low || fmt.depth == 8
                          : (fmt.color == 2 || fmt.color == 4 || fmt.color == 6) && (fmt.depth == 8 || fmt.depth == 16);
            if (!ok || p[10] || p[11] || p[12] > 1) damaged("its header is wrong");
            fmt.channels = fmt.color == 2 ? 3 : fmt.color == 4 ? 2 : fmt.color == 6 ? 4 : 1;
            break;
        }
        case tag("PLTE"):
            if (seenData || fmt.paletteSize || !n || n % 3 || n > 768) damaged("its palette is wrong");
            fmt.paletteSize = n / 3;
            for (uint32_t i = 0; i < fmt.paletteSize; ++i) fmt.palette[i] = (uint32_t)p[i * 3] << 16 | (uint32_t)p[i * 3 + 1] << 8 | p[i * 3 + 2];
            break;
        case tag("tRNS"):
            if (seenData) damaged("its transparency is wrong");
            if (fmt.color == 3) {
                if (n > 256) damaged("its transparency is wrong");
                std::memcpy(alpha, p, n);
            } else if (fmt.color == 0 || fmt.color == 2) {
                if (n != fmt.channels * 2) damaged("its transparency is wrong");
                fmt.keyed = true;
                for (uint32_t i = 0; i < fmt.channels; ++i) fmt.key[i] = be16(p + i * 2);
            }
            break;
        case tag("acTL"):
            if (seenData) break;                       // too late to count: a still picture, as the format says
            if (n != 8 || animated) damaged("its animation header is wrong");
            animated = true;
            wanted = be32(p);
            if (!wanted) damaged("it has no frames");
            Builder::checkFrames(wanted);
            out.plays = be32(p + 4);
            break;
        case tag("fcTL"): {
            if (!animated) break;
            if (n != 26 || be32(p) != seq++) damaged("its frames are out of order");
            if (frames.size() >= wanted) damaged("it has more frames than it says");
            Anim a;
            a.f.w = be32(p + 4);
            a.f.h = be32(p + 8);
            a.f.x = be32(p + 12);
            a.f.y = be32(p + 16);
            checkInside(a.f, w, h);
            const uint32_t num = be16(p + 20), den = be16(p + 22) ? be16(p + 22) : 100;
            a.f.ms = shownMs((num * 1000ull + den / 2) / den);
            if (p[24] > 2 || p[25] > 1) damaged("a frame header is wrong");
            a.f.dispose = p[24] == 1 ? Dispose::Clear : p[24] == 2 ? Dispose::Previous : Dispose::Keep;
            a.f.blend = p[25] == 1;
            if (!seenData && (a.f.w != w || a.f.h != h || !frames.empty())) damaged("its first frame is wrong");
            frames.push_back(std::move(a));
            break;
        }
        case tag("IDAT"):
            seenData = true;
            if (animated && !frames.empty()) {         // the still picture is also the first frame
                if (frames.size() != 1) damaged("its frames are out of order");
                frames[0].data.push_back({ p, n });
            } else if (!animated) still.push_back({ p, n });
            break;
        case tag("fdAT"):
            if (!animated) break;
            if (!seenData || frames.empty() || n < 4 || be32(p) != seq++) damaged("its frames are out of order");
            frames.back().data.push_back({ p + 4, n - 4 });
            break;
        case tag("IEND"): seenEnd = true; break;
        default:
            if (!(type & 0x20000000u)) fail(CU_IMAGE_ERR_KIND, "The PNG file needs something this version does not know.");
        }
    }
    if (!seenData) damaged("it holds no pixels");
    if (fmt.color == 3) {
        if (!fmt.paletteSize) damaged("its palette is missing");
        for (uint32_t i = 0; i < 256; ++i)
            fmt.palette[i] = i >= fmt.paletteSize ? 0xFF000000u : premul(fmt.palette[i] >> 16, fmt.palette[i] >> 8 & 255, fmt.palette[i] & 255, alpha[i]);
    }

    Inflate::Flow flow;
    Builder b(out, env);
    if (!animated) {
        b.begin(w, h, 1, false);
        decodePng(fmt, still, w, h, b.add(0), flow, env.cancel);
        b.finish();
        return;
    }
    if (frames.size() != wanted) damaged("it has fewer frames than it says");
    b.begin(w, h, wanted, true, { 0, 0, 0, fmt.depth == 16 });
    do {
        for (Anim& a : frames) {
            if (b.seen()) break;
            if (wanted == 1) a.f.ms = 0;
            decodePng(fmt, a.data, a.f.w, a.f.h, b.region(), flow, env.cancel);
            b.compose(a.f);
        }
    } while (b.again());
}

// --- GIF ----------------------------------------------------------------------------------------------------------------

// Many GIFs in use are not quite right. As in browsers: the end mark may be missing after a whole frame, bytes between two
// blocks are skipped, a frame may reach past the canvas, a pixel may name a colour that is not in the palette (it is
// clear), a frame may hold more pixels than it says. A file that ends inside a block, or a frame with too few pixels, is
// damaged.

// Skips the sub-blocks at `at` (length byte, bytes, ..., 0): where the next thing starts.
size_t gifBlocks(const uint8_t* d, size_t size, size_t at)
{
    for (;;) {
        if (at >= size) damaged("it ends early");
        const size_t n = d[at++];
        if (!n) return at;
        if (n > size - at) damaged("it ends early");
        at += n;
    }
}

struct GifFrame {
    FrameSpec f;                       // the part inside the canvas
    uint32_t w = 0, h = 0;             // the frame's own size
    const uint8_t* palette = nullptr;
    uint32_t colors = 0;
    int clear = -1;                    // the transparent colour index
    bool interlaced = false;
    uint32_t codeSize = 0;
    const uint8_t* data = nullptr;     // its sub-blocks, checked by gifBlocks
};

void decodeGif(const GifFrame& g, uint32_t* out, const std::atomic<bool>* cancel)
{
    uint32_t lut[256]{};
    for (uint32_t i = 0; i < g.colors; ++i)
        lut[i] = 0xFF000000u | (uint32_t)g.palette[i * 3] << 16 | (uint32_t)g.palette[i * 3 + 1] << 8 | g.palette[i * 3 + 2];
    if (g.clear >= 0) lut[g.clear] = 0;

    // Pixels arrive row by row; an interlaced frame gives rows 0, 8, 16 ..., 4, 12 ..., 2, 6 ..., 1, 3 ...
    static const uint32_t kStart[4] = { 0, 4, 2, 1 }, kStep[4] = { 8, 8, 4, 2 };
    uint32_t x = 0, y = 0, pass = 0;
    uint64_t left = (uint64_t)g.w * g.h;
    auto put = [&](uint8_t v) {
        if (!left) return;
        if (x < g.f.w && y < g.f.h) out[(size_t)g.f.w * y + x] = lut[v];
        --left;
        if (++x < g.w) return;
        x = 0;
        if (cancel && *cancel) throw Cancelled{};
        if (!g.interlaced) { ++y; return; }
        y += kStep[pass];
        while (y >= g.h && pass < 3) y = kStart[++pass];
    };

    uint16_t prefix[4096];
    uint8_t suffix[4096], stack[4096];
    const uint32_t clear = 1u << g.codeSize, stop = clear + 1;
    for (uint32_t i = 0; i < clear; ++i) suffix[i] = (uint8_t)i;
    uint32_t bits = g.codeSize + 1, next = clear + 2, acc = 0, have = 0;
    int prev = -1;
    uint8_t first = 0;
    for (const uint8_t* block = g.data; *block; block += 1 + *block) {
        for (size_t i = 1; i <= *block; ++i) {
            acc |= (uint32_t)block[i] << have;
            have += 8;
            while (have >= bits) {
                const uint32_t code = acc & ((1u << bits) - 1);
                acc >>= bits;
                have -= bits;
                if (code == clear) { bits = g.codeSize + 1; next = clear + 2; prev = -1; continue; }
                if (code == stop) { if (left) damaged("a frame holds too few pixels"); return; }
                if (prev < 0) {
                    if (code > clear) damaged("a frame cannot be unpacked");
                    first = (uint8_t)code;
                    put(first);
                } else {
                    if (code > next || (code == next && next >= 4096)) damaged("a frame cannot be unpacked");
                    uint32_t c = code, n = 0;
                    if (code == next) { stack[n++] = first; c = (uint32_t)prev; }
                    while (c > clear) { stack[n++] = suffix[c]; c = prefix[c]; }
                    first = (uint8_t)c;
                    if (next < 4096) {
                        prefix[next] = (uint16_t)prev;
                        suffix[next] = first;
                        if (++next == 1u << bits && bits < 12) ++bits;
                    }
                    put(first);
                    while (n) put(stack[--n]);
                }
                prev = (int)code;
                if (!left) return;                     // what follows is the end code at most
            }
        }
    }
    if (left) damaged("a frame holds too few pixels");
}

void readGif(const uint8_t* d, size_t size, const ReadEnv& env, Picture& out)
{
    if (size < 13) damaged("it ends early");
    const uint32_t w = le16(d + 6), h = le16(d + 8);
    Builder::checkSize(w, h);
    size_t at = 13;
    const uint8_t* global = nullptr;
    uint32_t globalColors = 0;
    auto palette = [&](uint8_t flags, const uint8_t*& p, uint32_t& n) {
        if (!(flags & 0x80)) return;
        n = 2u << (flags & 7);
        if (size - at < (size_t)n * 3) damaged("it ends early");
        p = d + at;
        at += (size_t)n * 3;
    };
    palette(d[10], global, globalColors);

    out.plays = 1;                     // unless the file says otherwise
    uint64_t pixels = 0;
    std::vector<GifFrame> frames;
    GifFrame next;
    next.f.blend = true;
    const GifFrame fresh = next;
    bool begun = false;                // a frame header was read, its frame was not
    for (bool end = false; !end;) {
        if (env.cancel && *env.cancel) throw Cancelled{};
        if (at >= size) {
            if (frames.empty() || begun) damaged("it ends early");
            break;
        }
        switch (d[at++]) {
        case 0x3B: end = true; break;
        case 0x21: {
            if (at >= size) damaged("it ends early");
            const uint8_t label = d[at++];
            if (label == 0xF9) {
                if (size - at < 6) damaged("it ends early");
                if (d[at] != 4) damaged("a frame header is wrong");
                const uint8_t flags = d[at + 1], dispose = flags >> 2 & 7;
                next.f.dispose = dispose == 2 ? Dispose::Clear : dispose == 3 ? Dispose::Previous : Dispose::Keep;
                next.f.ms = le16(d + at + 2) * 10;
                next.clear = flags & 1 ? d[at + 4] : -1;
                begun = true;
            } else if (label == 0xFF && size - at >= 16 && d[at] == 11 && !std::memcmp(d + at + 1, "NETSCAPE2.0", 11) &&
                       d[at + 12] == 3 && d[at + 13] == 1) {
                const uint32_t again = le16(d + at + 14);              // how often after the first time
                out.plays = again ? again + 1 : 0;
            }
            at = gifBlocks(d, size, at);
            break;
        }
        case 0x2C: {
            if (size - at < 10) damaged("it ends early");
            next.f.x = le16(d + at);
            next.f.y = le16(d + at + 2);
            next.w = le16(d + at + 4);
            next.h = le16(d + at + 6);
            if (!next.w || !next.h) damaged("a frame has no size");
            if (next.f.x >= w || next.f.y >= h) next.f.x = next.f.y = 0;   // nothing of it is inside
            else {
                next.f.w = std::min(next.w, w - next.f.x);
                next.f.h = std::min(next.h, h - next.f.y);
            }
            pixels += std::max((uint64_t)next.w * next.h, (uint64_t)w * h);
            const uint8_t flags = d[at + 8];
            at += 9;
            next.interlaced = (flags & 0x40) != 0;
            next.palette = global;
            next.colors = globalColors;
            palette(flags, next.palette, next.colors);
            if (!next.palette) damaged("its palette is missing");
            if (at >= size) damaged("it ends early");
            next.codeSize = d[at++];
            if (next.codeSize < 2 || next.codeSize > 8) damaged("a frame header is wrong");
            next.data = d + at;
            at = gifBlocks(d, size, at);
            next.f.ms = shownMs(next.f.ms);
            frames.push_back(std::move(next));
            next = fresh;
            begun = false;
            Builder::checkFrames(frames.size());
            break;
        }
        default: break;
        }
    }
    if (frames.empty()) damaged("it holds no pixels");
    Builder b(out, env);
    b.begin(w, h, (uint32_t)frames.size(), true, { pixels });
    do {
        for (GifFrame& g : frames) {
            if (b.seen()) break;
            if (frames.size() == 1) g.f.ms = 0;
            decodeGif(g, b.region(), env.cancel);
            b.compose(g.f);
        }
    } while (b.again());
}

// --- WebP ---------------------------------------------------------------------------------------------------------------

// The size in the first bytes of a VP8 (lossy) or VP8L (lossless) chunk.
void webpStillSize(uint32_t type, const uint8_t* p, size_t n, uint32_t& w, uint32_t& h)
{
    if (type == tag("VP8L")) {
        if (n < 5 || p[0] != 0x2F) damaged("its header is wrong");
        const uint32_t v = le32(p + 1);
        w = (v & 0x3FFF) + 1;
        h = (v >> 14 & 0x3FFF) + 1;
    } else {
        if (n < 10 || p[3] != 0x9D || p[4] != 0x01 || p[5] != 0x2A) damaged("its header is wrong");
        w = le16(p + 6) & 0x3FFF;
        h = le16(p + 8) & 0x3FFF;
    }
}

// The Windows decoder goes over all chunks before the pixels of a still picture again and again, in one call that cannot be
// stopped: 200,000 empty ones took it 15 s, a single one of 8 MB 23 s. It also keeps a record of every chunk. A normal file
// has up to seven chunks beside its frames, two in each frame, and a colour profile of a few KB before the pixels.
constexpr size_t kMaxWebpChunks = 64, kMaxWebpFrameChunks = 16;
constexpr uint64_t kMaxWebpAhead = 1ull << 20;

void readWebp(const uint8_t* d, size_t size, const ReadEnv& env, Picture& out)
{
    const uint64_t riff = (uint64_t)le32(d + 4) + 8;
    if (riff > size || riff < 12) damaged("it ends early");
    size = (size_t)riff;
    uint32_t w = 0, h = 0;
    bool extended = false, animated = false, still = false, alpha = false;
    std::vector<uint32_t> ms;
    size_t at = 12, chunks = 0;
    uint64_t ahead = 0, notes = 0, largest = 0;    // bytes before the pixels; of EXIF and XMP; pixels of the largest frame that is not plain lossy
    while (at < size) {
        if (env.cancel && *env.cancel) throw Cancelled{};
        if (size - at < 8) damaged("it ends early");
        const uint32_t type = be32(d + at), n = le32(d + at + 4);
        const uint8_t* p = d + at + 8;
        if (n > size - at - 8) damaged("it ends early");
        at += 8 + (size_t)n;
        if (n & 1) at = std::min(at + 1, size);
        if (type != tag("ANMF") && ++chunks > kMaxWebpChunks)
            fail(CU_IMAGE_ERR_TOO_LARGE, "The WebP file has more than %zu parts beside its frames.", kMaxWebpChunks);
        if (type == tag("EXIF") || type == tag("XMP ")) notes += n;
        if (type == tag("VP8X")) {
            // Always 10 bytes. The Windows decoder refuses a longer one too, after a time that grows with the square of it.
            if (extended || still || n != 10) damaged("its header is wrong");
            extended = true;
            animated = (p[0] & 2) != 0;
            w = le24(p + 4) + 1;
            h = le24(p + 7) + 1;
        } else if (type == tag("ANIM") && n >= 6) {
            out.plays = le16(p + 4);
        } else if (type == tag("ANMF")) {
            if (!animated || n < 24) damaged("its frames are out of order");
            FrameSpec f;
            f.x = le24(p) * 2;
            f.y = le24(p + 3) * 2;
            f.w = le24(p + 6) + 1;
            f.h = le24(p + 9) + 1;
            checkInside(f, w, h);
            ms.push_back(shownMs(le24(p + 12)));
            Builder::checkFrames(ms.size());
            size_t inside = 0;
            for (uint64_t i = 16; i + 8 <= n; i += 8 + (uint64_t)le32(p + i + 4) + (p[i + 4] & 1)) {
                if (++inside > kMaxWebpFrameChunks)
                    fail(CU_IMAGE_ERR_TOO_LARGE, "A frame of the WebP file has more than %zu parts.", kMaxWebpFrameChunks);
                const uint32_t part = be32(p + i);
                if (part == tag("VP8L") || part == tag("ALPH")) largest = std::max(largest, (uint64_t)f.w * f.h);
            }
        } else if ((type == tag("VP8 ") || type == tag("VP8L")) && !animated && !still) {
            still = true;
            alpha = alpha || type == tag("VP8L");
            if (ahead > kMaxWebpAhead)
                fail(CU_IMAGE_ERR_TOO_LARGE, "The WebP file has %llu KB of other data before its pixels, the limit is %llu KB.",
                     (unsigned long long)((ahead + 1023) >> 10), (unsigned long long)(kMaxWebpAhead >> 10));
            uint32_t sw = 0, sh = 0;
            webpStillSize(type, p, n, sw, sh);
            if (extended && (sw != w || sh != h)) damaged("its sizes do not match");
            w = sw;
            h = sh;
        } else if (type == tag("ALPH")) alpha = true;
        else ahead += n;
    }
    if (animated ? ms.empty() : !still) damaged("it holds no pixels");
    Builder::checkSize(w, h);
    if (ms.size() < 2) ms.assign(1, 0);
    if (!env.webp) fail(CU_IMAGE_ERR_NO_CODEC, "This Windows has no decoder for WebP pictures.");
    Builder b(out, env);
    // Measured. A loop: a copy of the file, two canvases, and one more frame unless it is plain lossy. A still picture: a copy
    // of the file and two canvases; a plain lossy one a single canvas, and the file or an eighth of a canvas. EXIF and XMP
    // are copied twice more.
    const uint64_t px = (uint64_t)w * h;
    const uint64_t decoder = animated ? size + px * 8 + largest * 4 : alpha ? size + px * 8 : px * 4 + std::max<uint64_t>(size, px / 2);
    b.begin(w, h, (uint32_t)ms.size(), false, { 0, 0, decoder + notes * 2 });
    do {
        Failure why;
        const bool ok = env.webp(d, size, w, h, (uint32_t)ms.size(), [&](uint32_t i) -> uint32_t* {
            if (i) b.finish();
            return b.seen() ? nullptr : b.add(ms[i]);
        }, env.cancel, why);
        if (why.cancelled) throw Cancelled{};
        if (!ok) throw why;
        b.finish();
    } while (b.again());
}

// --- JPEG ---------------------------------------------------------------------------------------------------------------

// The orientation (1 .. 8) in the Exif data of a camera, `n` bytes from the TIFF header on; 1 when there is none.
uint32_t exifTurn(const uint8_t* p, size_t n)
{
    if (n < 8 || (std::memcmp(p, "II*\0", 4) && std::memcmp(p, "MM\0*", 4))) return 1;
    const bool big = p[0] == 'M';
    auto u16 = [&](size_t at) { return big ? be16(p + at) : le16(p + at); };
    auto u32 = [&](size_t at) { return big ? be32(p + at) : le32(p + at); };
    const size_t dir = u32(4);
    if (dir > n || n - dir < 2) return 1;
    const size_t count = std::min<size_t>(u16(dir), (n - dir - 2) / 12);
    for (size_t e = dir + 2, i = 0; i < count; ++i, e += 12) {
        if (u16(e) != 0x112 || u16(e + 2) != 3 || u32(e + 4) != 1) continue;
        const uint32_t v = u16(e + 8);
        return v >= 1 && v <= 8 ? v : 1;
    }
    return 1;
}

constexpr uint32_t kStripRows = 64;

// Goes through the file as far as its end mark: a file without it is cut off, which the Windows decoder does not say (it
// fills the rest with grey). What follows the end mark, as some cameras write it, is left alone.
void readJpeg(const uint8_t* d, size_t size, const ReadEnv& env, Picture& out)
{
    uint32_t w = 0, h = 0, turn = 1;
    size_t scans = 0;
    uint64_t decoder = 0, coefficients = 0;
    uint32_t parts = 0;
    for (size_t at = 2;;) {
        while (at < size && d[at] != 0xFF) ++at;
        while (at < size && d[at] == 0xFF) ++at;
        if (at >= size) damaged("it ends early");
        const uint8_t m = d[at++];
        if (m == 0xD9) break;
        if (m == 0 || m == 1 || (m >= 0xD0 && m <= 0xD8)) continue;      // inside pixel data, or without a length
        if (size - at < 2) damaged("it ends early");
        const uint32_t n = be16(d + at);
        if (n < 2) damaged("its header is wrong");
        if (n > size - at) damaged("it ends early");
        const uint8_t* p = d + at + 2;
        at += n;
        if (m == 0xE1 && turn == 1 && n >= 8 && !std::memcmp(p, "Exif\0\0", 6)) turn = exifTurn(p + 6, n - 8);
        else if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            if (w || n < 8) damaged("its header is wrong");
            if (m > 0xC2 || p[0] != 8) fail(CU_IMAGE_ERR_KIND, "The JPEG file is of a kind this version does not know.");
            h = be16(p + 1);
            w = be16(p + 3);
            Builder::checkSize(w, h);
            if (n >= 8u + 3 * p[5]) {
                uint32_t most = 1, sum = 0;
                for (uint32_t c = 0; c < p[5]; ++c) {
                    const uint32_t part = (p[7 + 3 * c] >> 4) * (p[7 + 3 * c] & 15);
                    most = std::max(most, part);
                    sum += part;
                }
                coefficients = (uint64_t)w * h * 2 * sum / most;     // two bytes each
                parts = p[5];
            }
            if (m == 0xC2) decoder = coefficients;     // progressive: the decoder keeps them all until the last pass
        } else if (m == 0xDA) {
            if (!w) damaged("its header is wrong");
            if (!scans && n > 2 && p[0] < parts) decoder = coefficients;     // the colours one after the other: it keeps them too
            ++scans;
            if (env.cancel && *env.cancel) throw Cancelled{};
        }
    }
    if (!scans) damaged("it holds no pixels");
    if (!env.jpeg) fail(CU_IMAGE_ERR_NO_CODEC, "This Windows has no decoder for JPEG pictures.");

    // Where the pixel (x, y) of the file goes: from + x * right + y * down.
    const bool swap = turn >= 5, flipX = turn == 2 || turn == 3 || turn == 7 || turn == 8, flipY = turn == 3 || turn == 4 || turn == 6 || turn == 7;
    const uint32_t tw = swap ? h : w, th = swap ? w : h;
    const ptrdiff_t dx = (swap ? (ptrdiff_t)tw : 1) * (flipX ? -1 : 1), dy = (swap ? 1 : (ptrdiff_t)tw) * (flipY ? -1 : 1);
    Builder b(out, env);
    b.begin(tw, th, 1, false, { 0, scans, decoder });
    uint32_t* const to = b.add(0) + (flipX ? -dx * (ptrdiff_t)(w - 1) : 0) + (flipY ? -dy * (ptrdiff_t)(h - 1) : 0);
    std::vector<uint32_t> strip((size_t)w * std::min(h, kStripRows));
    Failure why;
    const bool ok = env.jpeg(d, size, w, h, strip.data(), kStripRows, [&](uint32_t y, uint32_t rows) {
        for (uint32_t r = 0; r < rows; ++r) {
            const uint32_t* s = strip.data() + (size_t)w * r;
            uint32_t* o = to + dy * (ptrdiff_t)(y + r);
            if (dx == 1) std::memcpy(o, s, (size_t)w * 4);
            else for (uint32_t x = 0; x < w; ++x, o += dx) *o = s[x];
        }
    }, env.cancel, why);
    if (why.cancelled) throw Cancelled{};
    if (!ok) throw why;
    b.finish();
}

} // namespace

// --- failures -----------------------------------------------------------------------------------------------------------

Failure failure(int code, const char* fmt, ...)
{
    Failure f;
    f.code = code;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(f.reason, sizeof f.reason, fmt, ap);
    va_end(ap);
    return f;
}

Failure noMemory() { return failure(CU_IMAGE_ERR_NO_MEMORY, "Not enough memory for this picture."); }

Failure overModMemory()
{
    return failure(CU_IMAGE_ERR_MOD_MEMORY, "The pictures of this mod together need more than %llu MB.", (unsigned long long)(kMaxModBytes >> 20));
}

// --- sizes --------------------------------------------------------------------------------------------------------------

int levelCount(uint32_t w, uint32_t h)
{
    int n = 1;
    for (uint32_t s = std::max(w, h); s > 32; s = (s + 1) / 2) ++n;
    return n;
}

uint64_t frameBytes(uint32_t w, uint32_t h)
{
    uint64_t px = 0;
    for (int l = levelCount(w, h); l > 0; --l) {
        px += (uint64_t)w * h;
        w = (w + 1) / 2;
        h = (h + 1) / 2;
    }
    return px * 4;
}

void growBox(Box& b, const uint32_t* px, uint32_t w, uint32_t h, uint32_t minAlpha)
{
    const uint32_t min = minAlpha << 24;
    for (uint32_t y = 0; y < h; ++y, px += w) {
        const bool inside = !b.empty() && y >= b.y0 && y < b.y1;
        uint32_t x = 0;
        for (const uint32_t end = inside ? b.x0 : w; x < end && px[x] < min; ++x) {}
        if (!inside) {
            if (x == w) continue;                      // nothing in this row
            if (b.empty()) b = { x, y, x + 1, y + 1 };
            b.y0 = std::min(b.y0, y);
            b.y1 = std::max(b.y1, y + 1);
        }
        b.x0 = std::min(b.x0, x);
        for (uint32_t r = w; r > b.x1; --r) if (px[r - 1] >= min) { b.x1 = r; break; }
    }
}

LevelView levelView(const Picture& p, uint32_t frame, int level)
{
    LevelView v;
    v.px = p.frames[frame].px.get();
    v.w = p.pw;
    v.h = p.ph;
    for (int l = 0; l < level; ++l) {
        v.px += (size_t)v.w * v.h;
        v.w = (v.w + 1) / 2;
        v.h = (v.h + 1) / 2;
    }
    v.srcW = std::ldexp((float)p.pw, -level);
    v.srcH = std::ldexp((float)p.ph, -level);
    return v;
}

int pickLevel(uint32_t w, uint32_t h, float targetW, float targetH, uint32_t maxSide)
{
    const int last = levelCount(w, h) - 1;
    int l = 0;
    while (l < last && std::ldexp((float)w, -(l + 1)) >= 2 * targetW && std::ldexp((float)h, -(l + 1)) >= 2 * targetH) ++l;
    while (l < last && std::ceil(std::ldexp((float)std::max(w, h), -l)) > (float)maxSide) ++l;
    return l;
}

Box inkBox(const Picture& p, uint32_t frame)
{
    Box b;
    growBox(b, p.frames[frame].px.get(), p.pw, p.ph, kFaintAlpha);
    return b;
}

bool scaleBox(const Picture& p, uint32_t frame, const Box& box, uint32_t* out, uint32_t w, uint32_t h) noexcept
{
    const int l = pickLevel(box.w(), box.h(), (float)w, (float)h, UINT32_MAX);
    const LevelView v = levelView(p, frame, l);
    const uint32_t up = (1u << l) - 1;
    const Box part{ box.x0 >> l, box.y0 >> l, std::min(v.w, (box.x1 + up) >> l), std::min(v.h, (box.y1 + up) >> l) };
    try {
        reduce(v.px, v.w, part, out, w, h, nullptr);
        return true;
    } catch (...) {                    // bad_alloc
        return false;
    }
}

bool read(const uint8_t* data, size_t size, const ReadEnv& env, Picture& out, Failure& why) noexcept
{
    out = Picture{};
    why = Failure{};
    try {
        if (size > kMaxFileBytes) fail(CU_IMAGE_ERR_TOO_LARGE, "The file is larger than %llu MB.", (unsigned long long)(kMaxFileBytes >> 20));
        if (size >= 8 && !std::memcmp(data, kPngSig, 8)) readPng(data, size, env, out);
        else if (size >= 6 && (!std::memcmp(data, "GIF87a", 6) || !std::memcmp(data, "GIF89a", 6))) readGif(data, size, env, out);
        else if (size >= 12 && !std::memcmp(data, "RIFF", 4) && !std::memcmp(data + 8, "WEBP", 4)) readWebp(data, size, env, out);
        else if (size >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) readJpeg(data, size, env, out);
        else if (!size) damaged("it is empty");
        else fail(CU_IMAGE_ERR_KIND, "Not a PNG, GIF, WebP or JPEG file.");
        if (out.frames.size() == 1) out.plays = 1;
        return true;
    } catch (const Failure& f) {
        why = f;
    } catch (const Cancelled&) {
        why.cancelled = true;
    } catch (...) {                    // bad_alloc
        why = noMemory();
    }
    out = Picture{};
    return false;
}

} // namespace cucu::image
