#pragma once
// Pure part of the symbol map (symbols.cpp): the map's entries and how a maps\*.json override merges into the
// built-in one. No Cubase: the core selftest (loader/selftest/service_selftest.cpp) runs it offline.
#include <cstdint>
#include <map>
#include <string>

namespace cucu::sym::logic {

enum class Kind { Func, Call, Global };

struct Def {
    uint32_t    rva = 0;
    std::string sig;
    int         adjust = 0;     // offset from match to insn/function
    Kind        kind = Kind::Func;
    int         dispAt = 3;     // Global: disp32 offset in insn
    int         len = 7;        // Global: insn length
};

struct Map {
    std::string build;          // file version prefix this map was made from
    std::map<std::string, Def> symbols;
    std::map<std::string, int32_t> offsets;
};

// The same Cubase build: equal, or the shorter names a whole version (major.minor.patch) and the longer a build of it
// ("16.0.5" and "16.0.5.174"). Never for an empty string; "16" or "16.0" against "16.0.5" is not the same build
// (load() would not call such a map exact either).
bool sameBuild(const std::string& a, const std::string& b);

struct MergeResult {
    bool otherBuild = false;    // the override declared a build that is not the base's
    size_t droppedRvas = 0;     // base symbols the override did not list: kept signature-only (no RVA)
    size_t droppedOffsets = 0;  // base offsets the override did not list: removed
};

// Merges `over` (one maps\*.json, its "build" empty when the file has none) into `base`. An override that declares
// another build keeps nothing of the base that was read from the base's build: a symbol it does not list keeps its
// signature without its RVA (it resolves by signature or not at all, and never counts as moved), an offset or vtable
// slot it does not list is removed (its feature turns off instead of reading a stale field). Its own entries then
// replace or add as before, and its build becomes the map's.
MergeResult mergeOverride(Map& base, const Map& over);

} // namespace cucu::sym::logic
