#pragma once
// Pure rules of "cubays.exp.pattern" (service_pattern.cpp): which steps start a note, what the numbers Cubase keeps of a step and
// of a lane say in the units of the API. No Cubase; loader/selftest/service_pattern_selftest.cpp.
#include <cstdint>
#include <cubays/service_pattern.h>

namespace cucu::service::pattern::logic {

constexpr double kTicksPerQuarter = 480.0;

// A tie holds its length in every step it goes over, and each step its place in it. Without one: 0 or 1.
struct Tie { int32_t length = 0, place = 0; };
constexpr bool startsNote(bool active, Tie tie) { return active && (tie.length < 2 || tie.place == 0); }
constexpr int32_t stepsOf(Tie tie) { return tie.length < 2 ? 1 : tie.length; }

// An offset is kept as -1..1 of a quarter of a step.
constexpr double offsetPpq(double kept, double stepPpq) { return kept * stepPpq * 0.25; }
// 0.5 is no variance.
constexpr double variance(double kept) { return kept * 2 - 1; }
constexpr int32_t repeats(int32_t kept) { return kept < 1 ? 1 : kept; }

// Where the name of a drum lane comes from.
enum class NameFrom : int32_t { Auto = 0, DrumMap = 1, Pitch = 2, Pad = 3, User = 4 };
constexpr NameFrom nameFrom(int32_t kept, bool hasDrumMap)
{
    if (kept == static_cast<int32_t>(NameFrom::Auto)) return hasDrumMap ? NameFrom::DrumMap : NameFrom::Pitch;
    return kept >= 1 && kept <= 4 ? static_cast<NameFrom>(kept) : NameFrom::Pitch;
}

constexpr uint32_t laneFlags(bool muted, bool solo, bool silent, bool fits)
{
    return (muted ? CU_PAT_LANE_MUTED : 0u) | (solo ? CU_PAT_LANE_SOLO : 0u) | (silent ? CU_PAT_LANE_SILENT : 0u) | (fits ? CU_PAT_LANE_FITS : 0u);
}

// The number of a pattern, a lane .. is one of `count`.
constexpr bool within(int32_t index, int32_t count) { return index >= 0 && index < count; }

} // namespace cucu::service::pattern::logic
