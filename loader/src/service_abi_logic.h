#pragma once
// Pure helpers for the conventions the core services share (service_plugins.cpp, service_mixer_history.cpp): the
// structSize of a struct a mod passes in or gets back, and UTF-8 text written into a fixed buffer. No Cubase, no
// Windows calls; exercised by loader/selftest/service_plugins_selftest.cpp.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace cucu::service::abi {

// A struct a mod passes to a service, or gets back from one, starts with `uint32_t structSize` (docs/MODS.md,
// "Services"). The mod sets it to the sizeof of the struct it was built with. The service reads or writes only the
// first min(structSize, its own sizeof(T)) bytes, so a struct can grow at its end in a later 1.x release without
// breaking a built mod: a field the mod's struct lacks reads as zero, a field the service lacks is not written.
// `minV1` is the size the struct had in the first version of the service: a smaller structSize (and 0) is refused.

// True when `p` is not null and announces at least `minV1` bytes.
template <class T>
inline bool sizeOk(const T* p, size_t minV1)
{
    return p != nullptr && p->structSize >= minV1;
}

// A struct the mod fills and the service reads: copies the mod's first min(structSize, sizeof(T)) bytes into a
// zeroed `dst`; dst.structSize becomes the number of bytes taken. False (dst untouched) when `in` fails sizeOk.
template <class T>
inline bool copyIn(const T* in, size_t minV1, T& dst)
{
    if (!sizeOk(in, minV1)) return false;
    const size_t n = std::min<size_t>(in->structSize, sizeof(T));
    dst = T{};
    std::memcpy(&dst, in, n);
    dst.structSize = static_cast<uint32_t>(n);
    return true;
}

// A struct the service fills and the mod reads (`out` passed sizeOk): writes the first min(out->structSize,
// sizeof(T)) bytes of `full`. The rest of the mod's struct and its structSize stay as they were.
template <class T>
inline void copyOut(T* out, const T& full)
{
    const uint32_t announced = out->structSize;
    T tmp = full;
    tmp.structSize = announced;
    std::memcpy(out, &tmp, std::min<size_t>(announced, sizeof(T)));
}

// How many bytes of `len` bytes of UTF-8 to keep so that at most `cap` remain and no code point is cut: all of it when
// it fits, else the longest prefix of at most `cap` bytes that ends on a code point boundary.
inline size_t utf8CutLength(const char* s, size_t len, size_t cap)
{
    if (len <= cap) return len;
    size_t n = cap;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0u) == 0x80u) --n;   // s[n] is the first byte dropped
    return n;
}

// Writes `src` as a NUL-terminated string into dst[0, dstCap), cut at a code point boundary when it does not fit.
// Returns the bytes written without the NUL; dstCap == 0 writes nothing.
inline size_t copyUtf8Z(char* dst, size_t dstCap, const std::string& src)
{
    if (!dst || dstCap == 0) return 0;
    const size_t n = utf8CutLength(src.data(), src.size(), dstCap - 1);
    std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
    return n;
}

// The answer of a function that gives text to a mod: the bytes written, or without a buffer the bytes of all of it.
inline int textOut(const std::string& s, char* buf, int cap)
{
    if (!buf || cap <= 0) return static_cast<int>(s.size());
    return static_cast<int>(copyUtf8Z(buf, static_cast<size_t>(cap), s));
}

} // namespace cucu::service::abi
