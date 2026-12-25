#pragma once
// Pure half of partPrint and trackPrint (service_arrange_content.cpp): one number for all that Cubase would save of an object.
// No Cubase; exercised by loader/selftest/service_arrange_content_selftest.cpp.
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include "service_arrange_content_logic.h"

namespace cucu::service::arrange::logic {

class Print {
public:
    // One more object. Values count with their path and their place in a list; in which order Cubase writes them does not.
    // False: `xml` is not whole, and the number says nothing any more.
    bool add(std::string_view xml)
    {
        const std::string at = std::to_string(objects_++);
        return XmlValues::walk(xml, [&](const std::string& path, std::string_view value) {
            if (!counts(path)) return;
            uint64_t h = hash(hash(hash(kStart, at), path), "=");
            sum_ += last(path) == "Flags" ? hash(h, std::to_string(std::strtoull(std::string(value).c_str(), nullptr, 10) & ~1ull)) : hash(h, value);
        }, /*numbered=*/true);
    }
    uint64_t value() const { return hash(sum_ + objects_, "") | 1; }        // never 0

private:
    static constexpr uint64_t kStart = 14695981039346656037ull;
    static uint64_t hash(uint64_t h, std::string_view s)                    // FNV-1a, with a last mix for the sum
    {
        for (unsigned char c : s) h = (h ^ c) * 1099511628211ull;
        h ^= h >> 32;
        return h * 0x9E3779B97F4A7C15ull;
    }
    static std::string_view last(std::string_view path) { return path.substr(path.rfind('/') + 1); }
    // Not what changes although nobody worked on the object: the project's tempo and signatures, running numbers, what an editor
    // shows (lanes, the zoom of the Sample Editor), the id of a sound file that its clip gets a second time at the first save (it
    // is in AssetOID already). Of "Flags" the lowest bit, selected.
    static bool counts(std::string_view path)
    {
        for (std::string_view in : { "/Domain/", "/Additional Attributes/CLVi", "/Additional Attributes/CoLa", "/Additional Attributes/InPl", "/Additional Attributes/InPL",
                                     "/Additional Attributes/AUID", "/Additional Attributes/SampleEditorModelData" })
            if (path.find(in) != std::string_view::npos) return false;
        return last(path) != "RuntimeID";
    }

    uint64_t sum_ = 0, objects_ = 0;
};

} // namespace cucu::service::arrange::logic
