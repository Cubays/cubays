#pragma once
// Every vtable of an image by the RTTI name of its class, made in one walk over .rdata; hooks::vtableOf and vtablesOf look
// their names up in it. No Cubase and no Windows calls; loader/selftest/rtti_index_selftest.cpp.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <tuple>
#include <vector>

namespace cucu::hooks {

struct RttiImage {
    const uint8_t* mem = nullptr;       // where it can be read; stays mapped, the index points into it
    uint64_t va = 0;                    // the base its pointers are made for: `mem` in a loaded image
    size_t size = 0, rdataBegin = 0, rdataEnd = 0;   // the last two are RVAs
};

class RttiIndex {
public:
    explicit RttiIndex(const RttiImage& img)
    {
        // A vtable begins behind the pointer to its CompleteObjectLocator (x64: signature 1, offset, cdOffset, type descriptor,
        // class descriptor, itself; the last five are RVAs), and the locator names the type descriptor { vtable, spare, name[] }.
        const auto u32 = [&](size_t rva) { uint32_t v; std::memcpy(&v, img.mem + rva, 4); return v; };
        for (size_t q = (img.rdataBegin + 7) & ~size_t{ 7 }; q + 8 <= img.rdataEnd; q += 8) {
            uint64_t p;
            std::memcpy(&p, img.mem + q, 8);
            const uint64_t col = p - img.va;
            if (col < img.rdataBegin || col + 24 > img.rdataEnd || (col & 3) || u32(col) != 1 || u32(col + 20) != col) continue;
            const uint64_t name = uint64_t{ u32(col + 12) } + 16;
            if (name + 3 > img.size || img.mem[name] != '.' || img.mem[name + 1] != '?') continue;
            const auto* text = reinterpret_cast<const char*>(img.mem + name);
            const size_t length = strnlen(text, img.size - name);
            if (length == img.size - name) continue;                                  // it does not end in the image
            all_.push_back({ { text, length }, uint32_t(name), u32(col + 4), uint32_t(col), uint32_t(q + 8) });
        }
        std::sort(all_.begin(), all_.end(), [](const Entry& a, const Entry& b) {
            return std::tie(a.name, a.type, a.offset, a.col, a.vtable) < std::tie(b.name, b.type, b.offset, b.col, b.vtable);
        });
    }

    // RVA of the vtable of the sub-object at `offset`, 0: none. Of several the first in the image, as of several types of one name.
    uint32_t vtable(std::string_view name, uint32_t offset) const
    {
        auto it = std::lower_bound(all_.begin(), all_.end(), name, [](const Entry& e, std::string_view n) { return e.name < n; });
        if (it == all_.end() || it->name != name) return 0;
        for (const uint32_t type = it->type; it != all_.end() && it->type == type && it->offset <= offset; ++it)
            if (it->offset == offset) return it->vtable;
        return 0;
    }

    struct Entry { std::string_view name; uint32_t type, offset, col, vtable; };      // RVAs
    const std::vector<Entry>& all() const { return all_; }

private:
    std::vector<Entry> all_;
};

} // namespace cucu::hooks
