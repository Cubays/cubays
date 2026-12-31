#pragma once
// cubays.exp.modifiers: which values Cubase takes for its MIDI Modifiers, and in which order they have to be written. No Cubase;
// loader/selftest/service_modifiers_selftest.cpp.
#include <cmath>
#include <cstdint>
#include <vector>
#include <cubays/service_modifiers.h>

namespace cucu::service::modifiers::logic {

struct Limits {
    int32_t min, max;
    bool has(int32_t v) const { return v >= min && v <= max; }
};
constexpr Limits kTranspose{ -127, 127 };
constexpr Limits kVelocityShift{ -126, 126 };
constexpr Limits kTenths{ 10, 10000 };                      // of a percent

struct Triple { int32_t target = 0, min = 0, max = 0; };
inline bool operator==(const Triple& a, const Triple& b) { return a.target == b.target && a.min == b.min && a.max == b.max; }
inline Triple tripleOf(const CuModifiersRandom& r) { return { r.target, r.min, r.max }; }
inline Triple tripleOf(const CuModifiersRange& r) { return { r.target, r.min, r.max }; }

inline Limits randomLimits(int32_t target)
{
    return target == CU_MODIFIERS_RANDOM_POSITION || target == CU_MODIFIERS_RANDOM_LENGTH ? Limits{ -500, 500 } : Limits{ -120, 120 };
}
inline Limits rangeLimits(int32_t target)
{
    return target == CU_MODIFIERS_RANGE_NOTE_LIMIT || target == CU_MODIFIERS_RANGE_NOTE_FILTER ? Limits{ 0, 127 } : Limits{ 1, 127 };
}
// What both ends are right after Cubase has got another target.
inline int32_t freshEnd(bool random, int32_t target) { return random ? 0 : rangeLimits(target).min; }

// With the target off the two ends mean nothing.
inline bool tripleOk(bool random, const Triple& t)
{
    if (t.target < 0 || t.target > 4) return false;
    const Limits l = random ? randomLimits(t.target) : rangeLimits(t.target);
    return !t.target || (l.has(t.min) && l.has(t.max) && t.min <= t.max);
}
inline bool sameTriple(const Triple& a, const Triple& b) { return a.target == b.target && (!a.target || a == b); }

// Cubase keeps the lower end at or below the upper one with every single value, and forgets both with a new target.
enum class End { Target, Min, Max };
struct Step { End what; int32_t value; };
inline std::vector<Step> stepsTo(bool random, Triple now, const Triple& want)
{
    std::vector<Step> steps;
    if (want.target != now.target) {
        steps.push_back({ End::Target, want.target });
        now.min = now.max = freshEnd(random, want.target);
    }
    if (!want.target) return steps;
    const bool upFirst = want.max >= now.min;
    if (upFirst && want.max != now.max) steps.push_back({ End::Max, want.max });
    if (want.min != now.min) steps.push_back({ End::Min, want.min });
    if (!upFirst && want.max != now.max) steps.push_back({ End::Max, want.max });
    return steps;
}

inline int32_t tenthsOf(double percent) { return static_cast<int32_t>(std::lround(percent * 10)); }
inline bool percentOk(double percent) { return std::isfinite(percent) && percent > 0 && percent < 1e6 && kTenths.has(tenthsOf(percent)); }
// Cubase cuts a percentage off behind the first decimal, in single precision: the smallest number that stays this one.
inline float percentFor(int32_t tenths)
{
    float f = static_cast<float>(tenths) / 10.0f;
    while (std::floor(f * 10.0f) < static_cast<float>(tenths)) f = std::nextafter(f, 1e9f);
    return f;
}
inline double percentOf(int32_t numerator, int32_t denominator) { return denominator > 0 ? 100.0 * numerator / denominator : 0; }

// The values `want` names, against what Cubase takes. A layer of a stack has three of them, and what its ranges are for is fixed.
inline int check(const CuModifiers& want, bool layer)
{
    if (!want.fields || (want.fields & ~static_cast<uint32_t>(CU_MODIFIERS_ALL))) return CU_MODIFIERS_BAD_ARG;
    if (layer && (want.fields & ~static_cast<uint32_t>(CU_MODIFIERS_OF_LAYER))) return CU_MODIFIERS_WRONG_KIND;
    const auto asks = [&](uint32_t field) { return (want.fields & field) != 0; };
    if (asks(CU_MODIFIERS_ON) && want.on != 0 && want.on != 1) return CU_MODIFIERS_BAD_ARG;
    const bool ok = (!asks(CU_MODIFIERS_TRANSPOSE) || kTranspose.has(want.transpose)) && (!asks(CU_MODIFIERS_VEL_SHIFT) || kVelocityShift.has(want.velocityShift)) &&
                    (!asks(CU_MODIFIERS_VEL_COMP) || percentOk(want.velocityPercent)) && (!asks(CU_MODIFIERS_LEN_COMP) || percentOk(want.lengthPercent)) &&
                    (!asks(CU_MODIFIERS_RANDOM_1) || tripleOk(true, tripleOf(want.random[0]))) && (!asks(CU_MODIFIERS_RANDOM_2) || tripleOk(true, tripleOf(want.random[1]))) &&
                    (!asks(CU_MODIFIERS_RANGE_1) || tripleOk(false, tripleOf(want.range[0]))) && (!asks(CU_MODIFIERS_RANGE_2) || tripleOk(false, tripleOf(want.range[1])));
    if (!ok) return CU_MODIFIERS_OUT_OF_RANGE;
    const bool fixed = !layer || ((!asks(CU_MODIFIERS_RANGE_1) || want.range[0].target == CU_MODIFIERS_RANGE_NOTE_FILTER) &&
                                  (!asks(CU_MODIFIERS_RANGE_2) || want.range[1].target == CU_MODIFIERS_RANGE_VELOCITY_FILTER));
    return fixed ? CU_MODIFIERS_OK : CU_MODIFIERS_OUT_OF_RANGE;
}

// A layer of a stack: not as in a new one.
inline bool layerChanges(const CuModifiers& m)
{
    const Limits keys = rangeLimits(CU_MODIFIERS_RANGE_NOTE_FILTER), velocities = rangeLimits(CU_MODIFIERS_RANGE_VELOCITY_FILTER);
    return m.transpose || m.range[0].min != keys.min || m.range[0].max != keys.max || m.range[1].min != velocities.min || m.range[1].max != velocities.max;
}

// Which of the values `want` names are another in `now`.
inline uint32_t differing(const CuModifiers& want, const CuModifiers& now)
{
    uint32_t d = 0;
    const auto look = [&](uint32_t field, bool same) { if ((want.fields & field) && !same) d |= field; };
    look(CU_MODIFIERS_ON, want.on == now.on);
    look(CU_MODIFIERS_TRANSPOSE, want.transpose == now.transpose);
    look(CU_MODIFIERS_VEL_SHIFT, want.velocityShift == now.velocityShift);
    // An old project can hold a ratio between two tenths.
    look(CU_MODIFIERS_VEL_COMP, std::abs(tenthsOf(want.velocityPercent) / 10.0 - now.velocityPercent) < 0.001);
    look(CU_MODIFIERS_LEN_COMP, std::abs(tenthsOf(want.lengthPercent) / 10.0 - now.lengthPercent) < 0.001);
    for (int i = 0; i < 2; ++i) {
        look(CU_MODIFIERS_RANDOM_1 << i, sameTriple(tripleOf(want.random[i]), tripleOf(now.random[i])));
        look(CU_MODIFIERS_RANGE_1 << i, sameTriple(tripleOf(want.range[i]), tripleOf(now.range[i])));
    }
    return d;
}

} // namespace cucu::service::modifiers::logic
