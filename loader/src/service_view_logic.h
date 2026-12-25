#pragma once
// What the core service "cubays.exp.view" keeps and checks without Cubase: the selections mods keep, a range of time, when selecting arms.
// loader/selftest/service_view_selftest.cpp.
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include <cubays/service_view.h>

namespace cucu::service::view::logic {

inline constexpr size_t kRangeV1 = 24;

// Cubase shows no less than this; more than the project end is its own affair.
constexpr double kShortestPpq = 1.0 / 64;
inline bool rangeOk(double startPpq, double endPpq)
{
    return std::isfinite(startPpq) && std::isfinite(endPpq) && startPpq >= 0 && endPpq - startPpq >= kShortestPpq;
}

// selectTracksAsClicked leaves the arming to Cubase, but not while it records: the new track would be armed and the one being
// recorded disarmed.
inline bool armingFollows(bool asClicked, bool recording) { return asClicked && !recording; }

struct Selection {
    uint64_t              project = 0;
    std::vector<CuTrack>  tracks;
    std::vector<uint64_t> events, notes;      // ids of cubays.exp.arrange, which end with their project
};

// The last few of each mod. Numbers are never given twice.
class Kept {
public:
    static constexpr size_t kPerMod = 8;
    uint64_t add(const std::string& mod, Selection s)
    {
        auto& all = byMod_[mod];
        if (all.size() == kPerMod) all.erase(all.begin());
        all.emplace_back(next_, std::move(s));
        return next_++;
    }
    const Selection* find(const std::string& mod, uint64_t number) const
    {
        const auto it = byMod_.find(mod);
        if (it == byMod_.end()) return nullptr;
        for (const auto& [n, s] : it->second) if (n == number) return &s;
        return nullptr;
    }
    void forget(const std::string& mod) { byMod_.erase(mod); }
private:
    std::map<std::string, std::vector<std::pair<uint64_t, Selection>>> byMod_;
    uint64_t next_ = 1;
};

} // namespace cucu::service::view::logic
