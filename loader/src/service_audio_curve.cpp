// cubays.exp.audio: the volume curve drawn in an event, and the shape of its fades. Both are written as a whole, each with the command
// Cubase itself has for it. A shape is an MInterpolator: points and a way to go through them. Cubase makes a volume curve out of one, too.
#include <algorithm>
#include <cmath>
#include <utility>
#include "cubase.h"
#include "service_abi_logic.h"
#include "service_arrange_edit_internal.h"
#include "service_audio_internal.h"
#include "service_checks.h"
#include "service_curve.h"
#include "symbols.h"

namespace cucu::service::audio {

using arrange::cubaseRefused;

namespace {

struct Slots {
    int32_t add, prepare, count, at, position, setCurve, evaluator, setEnds;
    int32_t shapeIface, frame, points, linearSize, splineSize, fadeIn, fadeOut, fadeCurve, fadeSize, pointSize;
    int32_t curve, curveSize, point, gain, flags;
} S;

constexpr const char* kLinear = ".?AVMLinearInterpolator@Steinberg@@";
constexpr const char* kSpline = ".?AVMFramedSpline@Steinberg@@";
constexpr const char* kDamped = ".?AVMConstrainedSpline@Steinberg@@";
constexpr const char* kList = ".?AVVolumeCurveDataNode@Steinberg@@";
constexpr const char* kPoint = ".?AVVolumeCurveEvent@Steinberg@@";
constexpr SlotNeed<Slots> kNeeds[] = {
    { &Slots::add,       "MInterpolator.vslot.add",      kLinear, 0,    "MInterpolator::add" },
    { &Slots::add,       "MInterpolator.vslot.add",      kSpline, 0,    "MInterpolator::add" },
    { &Slots::add,       "MInterpolator.vslot.add",      kDamped, 0,    "MInterpolator::add" },
    { &Slots::prepare,   "IInterpolator.vslot.prepare",  kLinear, 0x10, "MLinearInterpolator::prepare" },
    { &Slots::prepare,   "IInterpolator.vslot.prepare",  kSpline, 0x10, "MFramedSpline::prepare" },
    { &Slots::prepare,   "IInterpolator.vslot.prepare",  kDamped, 0x10, "MConstrainedSpline::prepare" },
    { &Slots::count,     "MListNode.vslot.count",        kList,   0,    "MListNode::count" },
    { &Slots::at,        "MListNode.vslot.at",           kList,   0,    "MListNode::at" },
    { &Slots::setCurve,  "ICurvePoint.vslot.setCurve",   kPoint,  0x40, "MParamEvent::setCurve" },
    { &Slots::evaluator, "ICurvePoint.vslot.evaluator",  kPoint,  0x40, "CurvePoint::evaluator" },
    { &Slots::setEnds,   "ICurvePoint.vslot.setEndPoint", kPoint, 0x40, "VolumeCurveEvent::setEndPoint" },
};
struct Field { int32_t Slots::*slot; const char* offset; };
constexpr Field kFields[] = {
    { &Slots::position, "MEvent.vslot.position" }, { &Slots::shapeIface, "MInterpolator.iface" }, { &Slots::frame, "MInterpolator.frame" }, { &Slots::points, "MInterpolator.points" },
    { &Slots::pointSize, "MInterpolatorPoint.size" },
    { &Slots::linearSize, "MLinearInterpolator.size" }, { &Slots::splineSize, "MSpline.size" }, { &Slots::fadeIn, "MAudioEvent.fadeIn" }, { &Slots::fadeOut, "MAudioEvent.fadeOut" },
    { &Slots::fadeCurve, "MFade.curve" }, { &Slots::fadeSize, "MFadeCurveCommand.size" }, { &Slots::curve, "MAudioEvent.volumeCurve" }, { &Slots::curveSize, "MVolumeCurveCommand.size" },
    { &Slots::point, "VolumeCurveEvent.curvePoint" }, { &Slots::gain, "VolumeCurvePoint.gain" }, { &Slots::flags, "MEvent.flags" },
};
constexpr uint32_t kPointLocked = 8;                      // in MEvent's flags

// An MInterpolator* has its points behind each other.
struct Point { void* vtable; int32_t references, pad; double x, y; };

arrange::Apart g_curve;

bool resolve(std::string& why)
{
    std::vector<const char*> symbols{ "Cubase::operatorNew", "MLinearInterpolator::ctor", "MFramedSpline::ctor", "MConstrainedSpline::ctor", "VolumeCurveDataNode::fromInterpolator",
                                      "MVolumeCurveCommand::ctor", "MFadeInCurveCommand::ctor", "MFadeOutCurveCommand::ctor", "MEditContext::fromSeconds", "MEditContext::partToProject" };
    for (const SlotNeed<Slots>& n : kNeeds) symbols.push_back(n.fn);
    if (!sym::allResolved(symbols.data(), symbols.size(), why)) { why = "missing symbols: " + why; return false; }
    for (const Field& f : kFields)
        if (!requireOff(f.offset, S.*f.slot, why)) return false;
    if (S.pointSize != sizeof(Point)) { why = "MInterpolatorPoint.size"; return false; }
    return resolveSlots(S, kNeeds, why) && curve::resolve(why);
}

void* memory(int32_t size) { return sym::fn<void*(__fastcall*)(size_t)>("Cubase::operatorNew")(static_cast<size_t>(size)); }

const std::pair<int32_t, const char*> kKinds[] = {
    { CU_AUDIO_SHAPE_LINES, "MLinearInterpolator" }, { CU_AUDIO_SHAPE_SPLINE, "MFramedSpline" }, { CU_AUDIO_SHAPE_DAMPED, "MConstrainedSpline" },
};

Ref newInterpolator(int32_t kind, const std::vector<logic::ShapePoint>& points)
{
    const char* const ctor = kind == CU_AUDIO_SHAPE_SPLINE ? "MFramedSpline::ctor" : kind == CU_AUDIO_SHAPE_DAMPED ? "MConstrainedSpline::ctor" : "MLinearInterpolator::ctor";
    Ref shape(sym::fn<void*(__fastcall*)(void*)>(ctor)(memory(kind == CU_AUDIO_SHAPE_LINES ? S.linearSize : S.splineSize)));
    for (const logic::ShapePoint& p : points) {
        const Point is{ nullptr, 1, 0, p.x, p.y };           // copied
        cb::vcall<int32_t>(shape.p, S.add, &is);
    }
    return shape;
}

void* fadeOf(void* object, int which)
{
    void* const fade = cb::at(arrange::eventOfObject(object), which == CU_AUDIO_FADE_IN ? S.fadeIn : S.fadeOut);
    return fade ? cb::at(fade, S.fadeCurve) : nullptr;
}

// The points of the curve in seconds of the project. `inside`: the context of the event.
std::vector<logic::VolumePoint> curveOf(void* object, const Context& inside)
{
    std::vector<logic::VolumePoint> all;
    void* const list = cb::at(arrange::eventOfObject(object), S.curve);
    const int32_t count = list ? cb::vcall<int32_t>(list, S.count) : 0;
    for (int32_t i = 0; i < count; ++i) {
        void* const event = cb::vcall<void*>(list, S.at, i);
        if (!event) continue;
        char* const point = static_cast<char*>(event) + S.point;
        logic::VolumePoint p;
        p.seconds = sym::fn<double(__fastcall*)(void*, double)>("MEditContext::partToProject")(inside.main(), cb::vcall<double>(event, S.position));
        p.gain = cb::at<double>(point, S.gain);
        const curve::Shape s = curve::shapeOf(point);
        p.step = s.kind == curve::Kind::Step;
        p.curved = s.kind == curve::Kind::Curved;
        if (p.curved) p.x = s.x, p.y = s.y, p.weight = s.weight;
        all.push_back(p);
    }
    return all;
}

// One reference, the caller's; null: Cubase made none.
Ref newCurve(void* object, const Context& inside, const std::vector<logic::VolumePoint>& points)
{
    std::vector<logic::ShapePoint> plain;
    for (const logic::VolumePoint& p : points)
        plain.push_back({ sym::fn<double(__fastcall*)(void*, double)>("MEditContext::fromSeconds")(inside.main(), p.seconds), p.gain });
    const Ref shape = newInterpolator(CU_AUDIO_SHAPE_LINES, plain);
    void* list = nullptr;
    sym::fn<void*(__fastcall*)(void**, void*, void*, uint8_t)>("VolumeCurveDataNode::fromInterpolator")(&list, shape.p, arrange::eventOfObject(object), 0);
    Ref made(list);
    if (!made || cb::vcall<int32_t>(list, S.count) != static_cast<int32_t>(points.size())) return Ref();
    for (size_t i = 0; i < points.size(); ++i) {
        void* const event = cb::vcall<void*>(list, S.at, static_cast<int32_t>(i));
        char* const point = static_cast<char*>(event) + S.point;
        // It locks the first and the last one, as they were in old projects.
        *reinterpret_cast<uint32_t*>(static_cast<char*>(event) + S.flags) &= ~kPointLocked;
        cb::vcall<void>(point, S.setEnds, static_cast<uint8_t>(0));
        const logic::VolumePoint& p = points[i];
        if (p.curved) curve::setShape(point, { curve::Kind::Curved, p.x, p.y, p.weight });
        else if (p.step || curve::shapeOf(point).kind != curve::Kind::Line) curve::setShape(point, { p.step ? curve::Kind::Step : curve::Kind::Line });
    }
    return made;
}

int reading(const char* what, CuAudioEventId event, auto&& read)
{
    return arrange::reading(what, [&](const Project& project) -> int {
        Place at;
        if (Verdict v = g_curve.check(); !v.ok()) return v.status;
        if (Verdict v = findEvent(event, at); !v.ok()) return v.status;
        return kindOf(at.object) == CU_AUDIO_EVENT ? read(project, at) : CU_ARR_WRONG_KIND;
    });
}

} // namespace

void resolveCurves() { g_curve.look(resolve); }

Verdict canShape() { return g_curve.check(); }

Ref newShape(int32_t kind, const CuAudioShapePoint* points, int count)
{
    std::vector<logic::ShapePoint> plain;
    for (int i = 0; i < count; ++i) plain.push_back({ points[i].x, points[i].y });
    Ref shape = newInterpolator(kind, plain);
    const double frame[4] = { 0, 1, 0, 1 };
    std::copy_n(frame, 4, reinterpret_cast<double*>(static_cast<char*>(shape.p) + S.frame));
    cb::vcall<void>(static_cast<char*>(shape.p) + S.shapeIface, S.prepare);
    return shape;
}

int32_t kindOfShape(void* shape)
{
    const std::string cls = cb::className(shape);
    for (const auto& [kind, name] : kKinds)
        if (cls == name) return kind;
    return CU_AUDIO_SHAPE_OTHER;
}

std::vector<logic::ShapePoint> pointsOf(void* shape)
{
    std::vector<logic::ShapePoint> all;
    const double from = cb::at<double>(shape, S.frame), length = cb::at<double>(shape, S.frame + 8) - from;
    const auto* const end = cb::at<const Point*>(shape, S.points + 8);
    if (!(length > 0)) return all;
    for (const auto* p = cb::at<const Point*>(shape, S.points); p != end; ++p) all.push_back({ (p->x - from) / length, p->y });
    return all;
}

int readVolumeCurve(CuAudioEventId event, CuAudioVolumePoint* out, int cap)
{
    if (cap < 0) return CU_ARR_BAD_ARG;
    return reading("volumeCurve", event, [&](const Project& project, const Place& at) -> int {
        const Context inside(project.iface, at.object);
        if (!inside) return CU_ARR_FAILED;
        CubaseTimeMap map(project.iface);
        const std::vector<logic::VolumePoint> points = curveOf(at.object, inside);
        for (size_t i = 0; out && i < points.size() && i < static_cast<size_t>(cap); ++i) {
            const logic::VolumePoint& p = points[i];
            out[i] = { arrange::snapTicks(map.toTicks(p.seconds)) / arrange::kTicks, logic::dbOfGain(p.gain), 0, 0, 0, 0 };
            if (p.step) out[i].flags = CU_AUDIO_POINT_STEP;
            if (p.curved) out[i].flags = CU_AUDIO_POINT_CURVED, out[i].curveX = p.x, out[i].curveY = p.y, out[i].curveWeight = p.weight;
        }
        return static_cast<int>(points.size());
    });
}

int readFadeShape(CuAudioEventId event, int which, int* kind, CuAudioShapePoint* out, int cap)
{
    if (cap < 0 || (which != CU_AUDIO_FADE_IN && which != CU_AUDIO_FADE_OUT)) return CU_ARR_BAD_ARG;
    return reading("fadeShape", event, [&](const Project&, const Place& at) -> int {
        void* const shape = fadeOf(at.object, which);
        const std::vector<logic::ShapePoint> points = shape ? pointsOf(shape) : std::vector<logic::ShapePoint>{};
        if (kind) *kind = shape ? kindOfShape(shape) : CU_AUDIO_SHAPE_OTHER;
        for (size_t i = 0; out && i < points.size() && i < static_cast<size_t>(cap); ++i) out[i] = { points[i].x, points[i].y };
        return static_cast<int>(points.size());
    });
}

int editVolumeCurve(const CuHost* self, CuAudioEventId event, const CuAudioVolumePoint* points, int count)
{
    return arrange::editing(self, [&](const Project& project, arrange::Edits::Edit&) -> Verdict {
        Place at;
        if (Verdict v = g_curve.check(); !v.ok()) return v;
        if (Verdict v = logic::checkVolume(points, count); !v.ok()) return v;
        if (Verdict v = findSoundEvent(event, at); !v.ok()) return v;
        const Context c(project.iface, at.track.object), inside(project.iface, at.object);
        if (!c || !inside) return cubaseRefused("open the event");
        CubaseTimeMap map(project.iface);
        std::vector<logic::VolumePoint> wanted;
        for (int i = 0; i < count; ++i) wanted.push_back(logic::pointOf(points[i], map.toSeconds(points[i].ppq * arrange::kTicks)));
        if (count && (wanted.front().seconds < startSeconds(at.object, c) - logic::kSameSeconds || wanted.back().seconds > endSeconds(at.object, c) + logic::kSameSeconds))
            return refuse(CU_ARR_OUT_OF_RANGE, -1, "a point lies outside of the event");

        const Ref curve = count ? newCurve(at.object, inside, wanted) : Ref();
        if (count && !curve) return cubaseRefused("make the volume curve");
        EventEdit step(project.iface, c);
        if (!step) return cubaseRefused("set the volume curve");
        step.add(sym::fn<void*(__fastcall*)(void*, void*, void*, void*)>("MVolumeCurveCommand::ctor")(memory(S.curveSize), arrange::eventOfObject(at.object), c.list(), curve.p));
        step.commit();
        return logic::sameVolume(curveOf(at.object, inside), wanted) ? Verdict{} : cubaseRefused("set the volume curve");
    });
}

int editFadeShape(const CuHost* self, CuAudioEventId event, int which, int kind, const CuAudioShapePoint* points, int count)
{
    return arrange::editing(self, [&](const Project& project, arrange::Edits::Edit&) -> Verdict {
        Place at;
        if (Verdict v = g_curve.check(); !v.ok()) return v;
        if (which != CU_AUDIO_FADE_IN && which != CU_AUDIO_FADE_OUT) return refuse(CU_ARR_BAD_ARG, -1, "which is CU_AUDIO_FADE_IN or CU_AUDIO_FADE_OUT");
        if (Verdict v = logic::checkShape(kind, points, count); !v.ok()) return v;
        if (Verdict v = findSoundEvent(event, at); !v.ok()) return v;
        void* const now = fadeOf(at.object, which);
        if (!now || !(cb::at<double>(now, S.frame + 8) > cb::at<double>(now, S.frame))) return refuse(CU_ARR_OUT_OF_RANGE, -1, "the event has no fade there");
        const Context c(project.iface, at.track.object);
        if (!c) return cubaseRefused("open the track");
        Ref shape = newShape(kind, points, count);                    // Cubase stretches it from its own frame to the one of the shape before
        const std::vector<logic::ShapePoint> wanted = pointsOf(shape.p);
        EventEdit step(project.iface, c);
        if (!step) return cubaseRefused("set the shape of the fade");
        const char* const ctor = which == CU_AUDIO_FADE_IN ? "MFadeInCurveCommand::ctor" : "MFadeOutCurveCommand::ctor";
        void* const room = memory(S.fadeSize);
        step.add(sym::fn<void*(__fastcall*)(void*, void*, void*, void*)>(ctor)(room, arrange::eventOfObject(at.object), c.list(), std::exchange(shape.p, nullptr)));   // takes the reference
        step.commit();
        void* const is = fadeOf(at.object, which);
        return is && kindOfShape(is) == kind && logic::sameShape(pointsOf(is), wanted) ? Verdict{} : cubaseRefused("set the shape of the fade");
    });
}

} // namespace cucu::service::audio
