#pragma once
// Pure part of the coming core service cubays.exp.automation: the value of a lane at a position as Cubase calculates it,
// the checks of a request, the plan that replaces the points of a range and keeps the curve outside, and the comparison
// with what was read back. No Cubase, no Windows calls, no other service; exercised by
// loader/selftest/service_automation_selftest.cpp.
//
// Positions are in the unit of the lane's own list (ticks on a musical track, 480 a quarter note; seconds on a linear
// one). Values are 0..1.
#include <cstddef>
#include <limits>
#include <optional>
#include <vector>

namespace cucu::service::automation::logic {

constexpr double kJump = 0.0005;        // two points no further apart than this, in the list's unit: a jump to Cubase
constexpr double kSameTicks = 0.01;     // of a tick: positions this near are the same
constexpr double kSameValue = 1e-6;     // values read back this near are the ones written
constexpr double kFlatValue = 1e-7;     // values this near are one value (Cubase keeps them as floats)
constexpr size_t kMaxPoints = 20000;    // in one request

struct Point {
    double pos = 0;
    double value = 0;
    bool   ends = false;                // "curve ends here": no value from here to the next point
    bool   curved = false;              // the segment to the next point is a rational Bezier; else a line
    float  x = 0.5f, y = 0.5f;          // its control point: along the positions and from this value to the next, 0..1
    float  weight = 1.0f;               // of the control point
};

struct Lane {
    std::vector<Point> points;          // every point of the lane, by position
    bool   stepped = false;             // a switch or a list: each value holds to the next point, curves play no part
    bool   openEnds = false;            // Virgin Territory is on
    bool   curvesWritable = true;       // this build can write curved segments
    double value = 0;                   // the present value: what an empty lane stands for
    double tick = 1;                    // one tick in the list's unit, above 0
    double end = std::numeric_limits<double>::infinity();   // where the project ends
};

// ------------------------------------------------------------------ values
// Nothing: no value there (after an end flag; an empty lane with Virgin Territory on; `pos` is not a number).
std::optional<double> valueAt(const Lane& lane, double pos);

// ------------------------------------------------------------------ curves
// A curved segment in its unit square: from (0,0) to (1,1) with the control point (x, y) and its weight.
struct CurveShape {
    double x = 0.5, y = 0.5, weight = 1;
};
// The two segments it falls into where `share` (above 0, below 1) of its positions lie behind, each in its own unit
// square and again with the weight 1 at both ends: together they are the undivided curve.
struct CurveHalves {
    double     atX = 0, atY = 0;        // the cut, in the unit square of the whole
    CurveShape left, right;
};
CurveHalves splitCurve(const CurveShape& whole, double share);

// ------------------------------------------------------------------ requests
// What holds after the range.
enum class After {
    Keep,      // the curve as it was, or the present value of an empty lane
    Hold,      // the last new value, up to the next point; without a new point the same as Keep
    Nothing    // nothing is looked after: the points of the range go, exactly the given ones are written (Put back)
};

enum class Refusal {
    None,
    NotANumber,        // a border, a position, a value or a curve number is not finite
    BadRange,          // below 0, reversed, or beyond the end of the project
    TooManyPoints,
    ValueOutOfRange,   // not in 0..1
    BadCurve,          // the control point not in 0..1, or the weight not above 0
    NotRising,         // the positions do not rise (After::Nothing: they fall; two at one position are a jump)
    PointOutsideRange,
    NoCurves,          // a curved segment is asked for and this build cannot write one
    CutsCurve          // keeping the curve outside means dividing a curved segment, and this build cannot write curves
};
struct Verdict {
    Refusal why = Refusal::None;
    int     item = -1;                  // the new point it is about, for CutsCurve the lane's point whose segment it is;
                                        // -1: the request
    bool ok() const { return why == Refusal::None; }
};
Verdict checkRequest(const Lane& lane, double from, double to, const std::vector<Point>& points, After after = After::Keep);

// ------------------------------------------------------------------ the plan
// What to write so that [from, to] holds the new points and the curve outside is what it was (After::Keep; Hold changes
// it up to the next point, Nothing does not care). "Outside" ends one tick away from the range: up to there the curve
// goes over from the old values to the new ones.
struct Plan {
    Verdict            verdict;               // refused: everything else is empty
    std::vector<int>   remove;                // indices into Lane::points, ascending: remove these first
    std::vector<Point> insert;                // then insert these, in this order
    int                rewritten = -1;        // the point left of the range whose curve is divided: it is in `remove`
                                              // and insert[0] is its new form; -1: none
    bool               firstOfEmptyLane = false;   // insert[0] is the first point of a lane that had none
};
Plan planReplace(const Lane& lane, double from, double to, const std::vector<Point>& points, After after);

// ------------------------------------------------------------------ reading back
// The points of the lane once `plan` is carried out.
std::vector<Point> applyPlan(const std::vector<Point>& points, const Plan& plan);

enum class Mismatch { None, Count, Position, Value, EndFlag, Curve };
struct Difference {
    Mismatch what = Mismatch::None;
    int      index = -1;                      // the first point that differs; -1: none, or the count
    bool same() const { return what == Mismatch::None; }
};
// Positions within 1/100 tick, values and curve numbers within kSameValue.
Difference compareReadBack(const std::vector<Point>& planned, const std::vector<Point>& read, double tick);

} // namespace cucu::service::automation::logic
