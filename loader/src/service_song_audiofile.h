#pragma once
// Pure part of cubays.exp.song: what the header of a WAV (RIFF, RF64) or AIFF / AIFC file says about its sound. No Windows
// calls; exercised by loader/selftest/service_song_selftest.cpp.
#include <cmath>
#include <cstdint>
#include <cstring>

namespace cucu::service::song {

struct AudioInfo {
    int32_t rate = 0, channels = 0, bits = 0;
    int64_t frames = 0;
    double seconds() const { return rate > 0 ? static_cast<double>(frames) / rate : 0; }
};

namespace audiofile {

inline uint64_t number(const uint8_t* p, int bytes, bool big)
{
    uint64_t v = 0;
    for (int i = 0; i < bytes; ++i) v = v << 8 | p[big ? i : bytes - 1 - i];
    return v;
}

// The 80-bit float AIFF keeps its sample rate in.
inline double extended(const uint8_t* p)
{
    const int exponent = static_cast<int>(number(p, 2, true) & 0x7FFF) - 16383 - 63;
    return std::ldexp(static_cast<double>(number(p + 2, 8, true)), exponent);
}

// A file has a few dozen. Space that was set aside and never written reads as one empty chunk after the other.
constexpr int kMaxChunks = 1024;

} // namespace audiofile

// `read(position, buffer, bytes)`: true when all of them were there. `size`: of the file. False: not such a file, or a
// damaged one. Sound data that is announced longer than the file (a recording that was cut off) counts as far as it is there.
template <class Read> bool readAudioHeader(Read&& read, uint64_t size, AudioInfo& out)
{
    using namespace audiofile;
    uint8_t head[12];
    if (size < sizeof head || !read(uint64_t{ 0 }, head, sizeof head)) return false;
    auto is = [](const uint8_t* p, const char* tag) { return std::memcmp(p, tag, 4) == 0; };
    const bool wave = (is(head, "RIFF") || is(head, "RF64")) && is(head + 8, "WAVE");
    const bool aiff = is(head, "FORM") && (is(head + 8, "AIFF") || is(head + 8, "AIFC"));
    if (!wave && !aiff) return false;

    AudioInfo info;
    uint64_t data64 = 0, soundBytes = 0, blockAlign = 0;
    bool described = false, sound = false;
    int chunks = 0;
    for (uint64_t at = 12; at + 8 <= size && !(described && sound) && ++chunks <= kMaxChunks;) {
        uint8_t chunk[8], body[40]{};
        if (!read(at, chunk, sizeof chunk)) return false;
        uint64_t length = number(chunk + 4, 4, aiff);
        const uint64_t start = at + 8, there = size - start;
        auto take = [&](uint64_t bytes) { return length >= bytes && there >= bytes && read(start, body, static_cast<size_t>(bytes)); };
        if (wave && is(chunk, "ds64") && take(16)) {
            data64 = number(body + 8, 8, false);
        } else if (wave && is(chunk, "fmt ")) {
            if (!take(16)) return false;
            info.channels = static_cast<int32_t>(number(body + 2, 2, false));
            info.rate = static_cast<int32_t>(number(body + 4, 4, false));
            blockAlign = number(body + 12, 2, false);
            info.bits = static_cast<int32_t>(number(body + 14, 2, false));
            described = true;
        } else if (wave && is(chunk, "data")) {
            if (length == 0xFFFFFFFF && data64) length = data64;
            soundBytes = length < there ? length : there;
            sound = true;
        } else if (aiff && is(chunk, "COMM")) {
            if (!take(18)) return false;
            info.channels = static_cast<int32_t>(number(body, 2, true));
            info.frames = static_cast<int64_t>(number(body + 2, 4, true));
            info.bits = static_cast<int32_t>(number(body + 6, 2, true));
            info.rate = static_cast<int32_t>(std::lround(extended(body + 8)));
            described = sound = true;
        }
        if (length > there) break;
        at = start + length + (length & 1);
    }
    if (!described || !sound || info.rate <= 0 || info.channels <= 0) return false;
    if (wave) info.frames = blockAlign ? static_cast<int64_t>(soundBytes / blockAlign) : 0;
    if (info.frames <= 0) return false;
    out = info;
    return true;
}

} // namespace cucu::service::song
