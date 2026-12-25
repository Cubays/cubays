// The curve objects of Cubase's points (service_curve.h). A point holds one object: MEventCurveSimple for a step or a line,
// MParamEventCurveRationalBezier with its three numbers for a curve. What it does is told by the evaluator in it.
#include <windows.h>
#include <iterator>
#include <pluginterfaces/base/funknown.h>
#include "service_chain_internal.h"
#include "service_checks.h"
#include "service_curve.h"

namespace cucu::service::curve {

namespace {

constexpr const char* kBezier = "MParamEventCurveRationalBezier";

// Cubase's numbers, of an evaluator and for MParamEventCurve::make.
constexpr int32_t kLine = 0, kStep = 2;

struct Anchors {
    int32_t setCurve, evaluator, type;
    int32_t curve, x, y, weight, size;
    int32_t automationPoint, midiPoint;
};
Anchors a{};

struct Offset { int32_t Anchors::*to; const char* name; };
constexpr Offset kOffsets[] = {
    { &Anchors::setCurve, "ICurvePoint.vslot.setCurve" }, { &Anchors::evaluator, "ICurvePoint.vslot.evaluator" },
    { &Anchors::type, "CurveEvaluator.vslot.type" }, { &Anchors::curve, "ICurvePoint.curve" },
    { &Anchors::x, "RationalBezier.x" }, { &Anchors::y, "RationalBezier.y" }, { &Anchors::weight, "RationalBezier.weight" },
    { &Anchors::size, "RationalBezier.size" },
    { &Anchors::automationPoint, "MParamEvent.curvePoint" }, { &Anchors::midiPoint, "MMidiEvent.curvePoint" },
};

bool check(std::string& why)
{
    const char* symbols[] = { "Cubase::operatorNew", "MParamEvent::setCurve", "CurvePoint::evaluator", "MParamEventCurve::make",
                              "MParamEventCurveRationalBezier::ctor" };
    std::string missing;
    if (!sym::allResolved(symbols, std::size(symbols), missing)) { why = "missing symbols: " + missing; return false; }
    for (const Offset& o : kOffsets)
        if (!requireOff(o.name, a.*o.to, why)) return false;

    std::vector<chain_internal::SlotNeed> slots{
        { ".?AVMParamEventCurveRationalBezier@Steinberg@@", 0, 0, nullptr },
        { ".?AUSegmentOperator@StepCurve@Curves@Lego@Steinberg@@", 0, a.type, nullptr },
        { ".?AUSegmentOperator@LinearCurve@Curves@Lego@Steinberg@@", 0, a.type, nullptr },
    };
    auto point = [&](const char* cls, int32_t at) {
        slots.push_back({ cls, at, a.setCurve, "MParamEvent::setCurve" });
        slots.push_back({ cls, at, a.evaluator, "CurvePoint::evaluator" });
    };
    point(".?AVMParamEvent@Steinberg@@", a.automationPoint);
    for (const char* cls : { ".?AVMMidiController@Steinberg@@", ".?AVMMidiPitchBend@Steinberg@@", ".?AVMMidiAfterTouch@Steinberg@@",
                             ".?AVMMidiPolyPressure@Steinberg@@", ".?AVMMidiProgramChange@Steinberg@@" }) point(cls, a.midiPoint);
    return chain_internal::checkSlots(slots, why);
}

// Made on Cubase's heap: Cubase frees it. With one reference.
void* makeCurve(const Shape& s)
{
    if (s.kind != Kind::Curved) {
        void* curve = nullptr;
        sym::fn<void*(__fastcall*)(void**, int32_t)>("MParamEventCurve::make")(&curve, s.kind == Kind::Step ? kStep : kLine);
        return curve;
    }
    float numbers[3] = { s.x, s.y, s.weight };
    void* room = sym::fn<void*(__fastcall*)(size_t)>("Cubase::operatorNew")(static_cast<size_t>(a.size));
    return sym::fn<void*(__fastcall*)(void*, float*)>("MParamEventCurveRationalBezier::ctor")(room, numbers);
}

} // namespace

bool resolve(std::string& why)
{
    static std::string missing;
    static const bool ok = check(missing);
    if (!ok) why = missing;
    return ok;
}

Shape shapeOf(void* point)
{
    void* curve = cb::at(point, a.curve);
    if (!curve) return {};
    void* evaluator = cb::vcall<void*>(point, a.evaluator);
    const int32_t type = evaluator ? cb::vcall<int32_t>(evaluator, a.type) : kStep;
    if (type == kStep) return { Kind::Step };
    if (type == kLine || cb::className(curve) != kBezier) return { Kind::Line };
    return { Kind::Curved, cb::at<float>(curve, a.x), cb::at<float>(curve, a.y), cb::at<float>(curve, a.weight) };
}

void setShape(void* point, const Shape& shape)
{
    void* curve = makeCurve(shape);
    if (!curve) return;
    cb::vcall<void>(point, a.setCurve, static_cast<void*>(&curve));      // the point takes a reference of its own
    static_cast<Steinberg::FUnknown*>(curve)->release();
}

} // namespace cucu::service::curve
