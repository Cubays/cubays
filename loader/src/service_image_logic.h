#pragma once
// Pure part of the core service "cubays.exp.image" (service_image.cpp): reads the bytes of a picture file into complete
// frames, each with its smaller copies, within fixed limits. PNG, animated PNG and GIF are read here: the Windows decoders
// (measured on Windows 11 26300) give the first frame of an animated PNG only, leave GIF frames uncombined, and answer a
// file cut off in the middle with success and blank rows. WebP and JPEG go to the Windows decoders through WebpFn and
// JpegFn, their structure is checked here. No Cubase, no Windows calls; exercised by
// loader/selftest/service_image_selftest.cpp. Any thread.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace cucu::image {

// Limits, documented in docs/MODS.md ("cubays.exp.image").
inline constexpr uint64_t kMaxFileBytes = 128ull << 20;
inline constexpr uint32_t kMaxSide = 8192;                      // Direct2D takes 16384 at best
inline constexpr uint32_t kMaxFrames = 1000;
inline constexpr uint64_t kMaxFramePixels = 750000000;          // of all frames together: how long one file keeps the worker
inline constexpr uint64_t kMaxPictureBytes = 512ull << 20;      // decoded, smaller copies and working buffers included
inline constexpr uint64_t kMaxModBytes = 1024ull << 20;         // all pictures of one mod
inline constexpr size_t   kMaxModPictures = 256;
inline constexpr uint32_t kMinFrameMs = 11;                     // a shorter frame counts as 100 ms, as browsers do
inline constexpr uint32_t kVisibleAlpha = 24;                   // of 255: from here on a pixel counts as visible

// Allocates nothing: it also has to say that there is no memory.
struct Failure {
    int code = 0;                      // CuImageError
    bool cancelled = false;            // given up on request: no error
    char reason[160] = "";
};
Failure failure(int code, const char* fmt, ...);
Failure noMemory();
Failure overModMemory();

// Columns x0 .. x1 - 1, rows y0 .. y1 - 1; x1 <= x0: nothing.
struct Box {
    uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool empty() const { return x1 <= x0; }
    uint32_t w() const { return empty() ? 0 : x1 - x0; }
    uint32_t h() const { return empty() ? 0 : y1 - y0; }
};
// `b` grows until it holds every pixel of at least `minAlpha`.
void growBox(Box& b, const uint32_t* px, uint32_t w, uint32_t h, uint32_t minAlpha);

// Pixels everywhere: premultiplied BGRA (0xAARRGGBB as a number), rows without padding.
struct Frame {
    std::unique_ptr<uint32_t[]> px;    // level 0 (Picture::pw x ph), then each level half the one before, back to back
    uint32_t ms = 0;                   // 0 for a still picture
};

struct Picture {
    uint32_t w = 0, h = 0;             // the file's own size
    Box visible;                       // over all frames
    Box kept;                          // the part of the w x h pixels the frames hold, as pw x ph pixels: all of it one
    uint32_t pw = 0, ph = 0;           // to one, or with ReadEnv::shownW / shownH less
    std::vector<Frame> frames;
    uint32_t plays = 1;                // how often the file wants to be played; 0: for ever
    uint64_t bytes = 0;
};

// One size of a frame. An odd side is rounded up, so the picture covers srcW x srcH of the w x h pixels.
struct LevelView {
    const uint32_t* px = nullptr;
    uint32_t w = 0, h = 0;
    float srcW = 0, srcH = 0;
};
int levelCount(uint32_t w, uint32_t h);
uint64_t frameBytes(uint32_t w, uint32_t h);
LevelView levelView(const Picture& p, uint32_t frame, int level);
// For a frame of w x h (Picture::pw x ph): the smallest level that is at least twice as large as the target (in device
// pixels), else level 0. Measured against an averaged reference: with one times as large, sizes just below a level come
// out soft and jump at the next one. No side of it is longer than maxSide, what the render target takes.
int pickLevel(uint32_t w, uint32_t h, float targetW, float targetH, uint32_t maxSide);

// For a picture that is not drawn by Direct2D (service_backdrop.cpp). The part of a frame that is not empty, in its
// pw x ph pixels; and such a part as w x h pixels, sharp, smaller or larger. False: no memory.
Box inkBox(const Picture& p, uint32_t frame);
bool scaleBox(const Picture& p, uint32_t frame, const Box& box, uint32_t* out, uint32_t w, uint32_t h) noexcept;

// Decodes a checked WebP file: `target(i)` gives the w * h pixels of frame i, in order; each frame is complete when it
// is asked for the next one. Null from target: no more are wanted, that is a success. False with `why` set on a failure;
// false with why.cancelled when *cancel became true.
using WebpFn = bool (*)(const uint8_t* data, size_t size, uint32_t w, uint32_t h, uint32_t frames,
                        const std::function<uint32_t*(uint32_t)>& target, const std::atomic<bool>* cancel, Failure& why);
// Decodes a JPEG file into rows of w opaque pixels, `rows` at a time from the top (the last time fewer): fills `strip`,
// then calls got(first row, number of rows). False as above.
using JpegFn = bool (*)(const uint8_t* data, size_t size, uint32_t w, uint32_t h, uint32_t* strip, uint32_t rows,
                        const std::function<void(uint32_t, uint32_t)>& got, const std::atomic<bool>* cancel, Failure& why);

struct ReadEnv {
    const std::atomic<bool>* cancel = nullptr;
    // How large the visible part will be shown at most, in device pixels; 0: no limit that way. Both 0: every pixel is
    // kept. Else only what that needs: see Builder in service_image_logic.cpp.
    uint32_t shownW = 0, shownH = 0;
    // Asked before anything large is allocated: may this picture take `bytes` more? The sum is its peak. Null: yes.
    std::function<bool(uint64_t bytes)> reserve;
    WebpFn webp = nullptr;
    JpegFn jpeg = nullptr;
};

// The whole file in memory -> `out`. False: `why` says it, `out` is empty.
bool read(const uint8_t* data, size_t size, const ReadEnv& env, Picture& out, Failure& why) noexcept;

} // namespace cucu::image
