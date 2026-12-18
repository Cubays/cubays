#include "symbols_logic.h"

namespace cucu::sym::logic {

bool sameBuild(const std::string& a, const std::string& b)
{
    if (a.empty() || b.empty()) return false;          // no build named: never the same as anything
    if (a == b) return true;
    const std::string& s = a.size() < b.size() ? a : b;
    const std::string& l = a.size() < b.size() ? b : a;
    // The shorter must name a whole version (major.minor.patch): "16" or "16.0" is a family, not a build.
    size_t dots = 0;
    for (char c : s) dots += c == '.';
    return dots >= 2 && l.compare(0, s.size(), s) == 0 && l[s.size()] == '.';
}

MergeResult mergeOverride(Map& base, const Map& over)
{
    MergeResult r;
    if (!over.build.empty() && !sameBuild(over.build, base.build)) {
        r.otherBuild = true;
        for (auto& [name, d] : base.symbols) {
            if (over.symbols.count(name) || !d.rva) continue;
            d.rva = 0;
            ++r.droppedRvas;
        }
        for (auto it = base.offsets.begin(); it != base.offsets.end();) {
            if (over.offsets.count(it->first)) { ++it; continue; }
            it = base.offsets.erase(it);
            ++r.droppedOffsets;
        }
    }
    if (!over.build.empty()) base.build = over.build;
    for (const auto& [name, d] : over.symbols) base.symbols[name] = d;
    for (const auto& [name, v] : over.offsets) base.offsets[name] = v;
    return r;
}

} // namespace cucu::sym::logic
