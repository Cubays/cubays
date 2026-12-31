#pragma once
// The search for byte signatures: all of the symbol map's in one walk over the code (symbols.cpp), or a single one
// (hooks::scan). No Cubase: the core selftest (loader/selftest/symbols_scan_selftest.cpp) checks both.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace cucu::sym::logic {

struct Found {
    size_t         count = 0;           // matches, overlapping ones too
    const uint8_t* first = nullptr;     // the lowest match; null without one
};

// A signature is written "48 8B ?? ?? E8", '?' or '??' = any byte; an empty one is never found. Both search [begin, end) and
// keep nothing afterwards. Memory that cannot be read faults.
Found findOne(const uint8_t* begin, const uint8_t* end, const std::string& sig);
// Result[i] belongs to sigs[i].
std::vector<Found> findAll(const uint8_t* begin, const uint8_t* end, const std::vector<std::string>& sigs);

} // namespace cucu::sym::logic
