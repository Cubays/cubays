#pragma once
// How a point goes on to the next one. Cubase has one class for it in every list of points: automation points and the
// controller events of MIDI parts have the same interface (ICurvePoint), with the same curve objects behind it. Used by
// cubays.exp.automation and cubays.exp.arrange. UI thread.
#include <string>

namespace cucu::service::curve {

enum class Kind { Step, Line, Curved };

struct Shape {
    Kind  kind = Kind::Step;
    float x = 0.5f, y = 0.5f;          // Curved: the control point of a rational Bezier, along the positions and from this value to
                                       // the next one, 0..1
    float weight = 1.0f;               // of the control point
};

// Compares every slot and field used with this build of Cubase, once. False: nothing below may be called.
bool resolve(std::string& why);

// `point`: an ICurvePoint*.
Shape shapeOf(void* point);
// For a point that is in no project yet. Cubase keeps about 160 KB for every different curve until it quits.
void setShape(void* point, const Shape& shape);

} // namespace cucu::service::curve
