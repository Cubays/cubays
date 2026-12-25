// cubays.exp.pattern: the calls into Cubase. A track has one PatternEditorModel with all its patterns; it is made when the
// Pattern Editor is opened for the track the first time or a pattern event gets onto it. What the lanes of a drum track are (their
// pitch, name, mute, solo) is in the model once for all patterns, their steps are in each pattern.
#include <windows.h>
#include "cubase.h"
#include "log.h"
#include "service_abi_logic.h"
#include "service_checks.h"
#include "service_pattern_internal.h"
#include "symbols.h"

namespace cucu::service::pattern {

namespace {

struct Offsets {
    int32_t model, mode, name, swing, steps, resolution, direction;
    int32_t laneSwing, laneOffset, laneResolution, laneDirection;
    int32_t velocity, variance, offset, probability, repeats, gate, tieLength, tiePlace;
    int32_t nameSource, userName, solo, mute, curveMeta, autoName, ccNumber, ccName;
    int32_t soundName, gmSize, gmName, padName, resolutionFit;
} S;

struct Field { int32_t Offsets::*at; const char* offset; bool zero = false; };
constexpr Field kFields[] = {
    { &Offsets::model, "PatternEditorModelSequencer.model" }, { &Offsets::mode, "PatternEditorModel.mode" },
    { &Offsets::name, "Pattern.name" }, { &Offsets::swing, "Pattern.swing" }, { &Offsets::steps, "Pattern.nrOfSteps" },
    { &Offsets::resolution, "Pattern.stepResolution" }, { &Offsets::direction, "Pattern.direction" },
    { &Offsets::laneSwing, "StepLane.swing" }, { &Offsets::laneOffset, "StepLane.offset" },
    { &Offsets::laneResolution, "StepLane.stepResolution" }, { &Offsets::laneDirection, "StepLane.direction" },
    { &Offsets::velocity, "PatternStep.velocity" }, { &Offsets::variance, "PatternStep.velocityVariance" },
    { &Offsets::offset, "PatternStep.offset" }, { &Offsets::probability, "PatternStep.probability" },
    { &Offsets::repeats, "PatternStep.repeats" }, { &Offsets::gate, "PatternStep.gate" },
    { &Offsets::tieLength, "PatternStep.tieLength" }, { &Offsets::tiePlace, "PatternStep.tieIndex" },
    { &Offsets::nameSource, "PatternLaneMeta.nameSource" }, { &Offsets::userName, "PatternLaneMeta.name" },
    { &Offsets::solo, "PatternLaneMeta.solo" }, { &Offsets::mute, "PatternLaneMeta.mute" }, { &Offsets::curveMeta, "AutoCCLane.meta" },
    { &Offsets::autoName, "PatternAutoMeta.name" }, { &Offsets::ccNumber, "PatternCcMeta.number", true }, { &Offsets::ccName, "PatternCcMeta.name" },
    { &Offsets::soundName, "PDrumMapEntry.name" }, { &Offsets::gmSize, "GmDrum.size" }, { &Offsets::gmName, "GmDrum.name" },
    { &Offsets::padName, "IVstDrumMachine.vslot.padName" }, { &Offsets::resolutionFit, "Pattern.stepResolution.fit" },
};

constexpr const char* kSymbols[] = {
    "MMidiTrackEvent::patternSequencer", "MPatternEvent::patternNr", "PatternEditorModel::getPatternCount", "PatternEditorModel::getPatternByNr",
    "PatternEditorModel::getActivePattern", "PatternEditorModel::getLanePitch", "PatternEditorModel::isLaneSilent", "PatternEditorModel::getLaneMeta",
    "PatternEditorModel::getAutoMeta", "PatternEditorModel::getCCMeta", "PatternEditorModel::getAutoLaneBoundStepLane", "Pattern::getLaneCount",
    "Pattern::getStepLane", "Pattern::getLaneNrOfSteps", "Pattern::getLaneStepDuration", "Pattern::getStep", "Pattern::stepResToPPQ",
    "Pattern::getAutoLaneCount", "Pattern::getAutoLane", "Pattern::getCCLaneCount", "Pattern::getCCLane", "Pattern::velDoubleToInt",
    "Step::isActive", "AutoCCLane::getStep", "MMidiTrack::drumMap", "PDrumMap::entryOf", "IVstDrumMachine::of", "gGmDrums",
};
constexpr int32_t kGmDrums = 128;         // cubase-number-ok: one for each pitch
constexpr size_t kPadName = 128;          // cubase-number-ok: Steinberg::Vst::String128

using Get = void*(__fastcall*)(void*);
using GetAt = void*(__fastcall*)(void*, int32_t);
using Count = int32_t(__fastcall*)(void*);
template <class F> F fn(const char* symbol) { return sym::fn<F>(symbol); }
std::string textAt(void* object, int32_t offset) { return cb::fstringText(static_cast<char*>(object) + offset); }

std::string gmName(int32_t pitch)
{
    char* table = static_cast<char*>(sym::fn<void*>("gGmDrums"));
    for (int32_t i = 0; i < kGmDrums; ++i) {
        char* one = table + static_cast<size_t>(i) * S.gmSize;
        if (cb::at<int16_t>(one, 0) != pitch) continue;
        const wchar_t* name = cb::at<const wchar_t*>(one, S.gmName);
        return name ? narrow(name) : std::string();
    }
    return {};
}

// As the Pattern Editor names a drum lane; empty: by its pitch.
std::string laneName(const TrackRef& track, void* meta, int32_t pitch)
{
    void* own = arrange::trackOf(track.event);
    void* map = own && cb::isTypeOfCached(own, "MMidiTrack") ? fn<Get>("MMidiTrack::drumMap")(own) : nullptr;
    switch (logic::nameFrom(cb::at<int32_t>(meta, S.nameSource), map != nullptr)) {
    case logic::NameFrom::User:
        return textAt(meta, S.userName);
    case logic::NameFrom::DrumMap: {
        if (!map) return gmName(pitch);
        void* sound = fn<void*(__fastcall*)(void*, int32_t, int32_t)>("PDrumMap::entryOf")(map, pitch, 0);
        return sound ? textAt(sound, S.soundName) : std::string();
    }
    case logic::NameFrom::Pad: {
        void* machine = fn<Get>("IVstDrumMachine::of")(track.event);
        wchar_t name[kPadName]{};
        if (machine) cb::vcall<int32_t>(machine, S.padName, pitch, static_cast<wchar_t*>(name));
        name[kPadName - 1] = 0;
        return narrow(name);
    }
    default:
        return {};
    }
}

// How many steps of a lane for automation or a controller there are, and how many have a value of their own. The lane begins with
// a std::vector of its steps.
void countSteps(void* lane, CuPatCurve& out)
{
    const auto& bytes = *static_cast<const std::vector<char>*>(lane);
    const auto stepAt = fn<GetAt>("AutoCCLane::getStep");
    const auto isActive = fn<uint8_t(__fastcall*)(void*)>("Step::isActive");
    if (bytes.empty()) return;
    for (void* step = stepAt(lane, 0); step < bytes.data() + bytes.size(); step = stepAt(lane, ++out.steps))
        out.used += isActive(step) != 0;
}

double stepPpqOf(void* pattern, int32_t lane)
{
    return fn<double(__fastcall*)(void*, int32_t)>("Pattern::getLaneStepDuration")(pattern, lane) / logic::kTicksPerQuarter;
}

} // namespace

bool resolveHost(std::string& why)
{
    std::string missing;
    if (!sym::allResolved(kSymbols, std::size(kSymbols), missing)) { why = "missing symbols: " + missing; return false; }
    for (const Field& f : kFields)
        if (!requireOff(f.offset, S.*f.at, why, f.zero)) return false;
    return true;
}

bool isPatternEvent(void* object) { return cb::className(arrange::eventOfObject(object)) == "MPatternEvent"; }
int32_t patternOf(void* object) { return fn<Count>("MPatternEvent::patternNr")(arrange::eventOfObject(object)); }

void* modelOf(const TrackRef& track)
{
    void* own = arrange::trackOf(track.event);
    if (!own || !cb::isTypeOfCached(own, "MMidiTrack")) return nullptr;
    void* sequencer = fn<Get>("MMidiTrackEvent::patternSequencer")(track.event);
    return sequencer ? cb::at<void*>(sequencer, S.model) : nullptr;
}

int32_t modeOf(void* model) { return cb::at<int32_t>(model, S.mode); }
int32_t patternCount(void* model) { return fn<Count>("PatternEditorModel::getPatternCount")(model); }
void* patternAt(void* model, int32_t number) { return fn<GetAt>("PatternEditorModel::getPatternByNr")(model, number); }
int32_t laneCount(void* pattern) { return fn<Count>("Pattern::getLaneCount")(pattern); }

int32_t activePattern(void* model)
{
    void* active = fn<Get>("PatternEditorModel::getActivePattern")(model);
    for (int32_t i = 0; i < patternCount(model); ++i)
        if (patternAt(model, i) == active) return i;
    return 0;
}

void readPattern(void* pattern, CuPatInfo& out)
{
    out.steps = cb::at<int32_t>(pattern, S.steps);
    out.stepPpq = fn<double(__fastcall*)(int32_t)>("Pattern::stepResToPPQ")(cb::at<int32_t>(pattern, S.resolution)) / logic::kTicksPerQuarter;
    out.swing = cb::at<double>(pattern, S.swing);
    out.direction = cb::at<int32_t>(pattern, S.direction);
    out.lanes = laneCount(pattern);
    out.curves = fn<Count>("Pattern::getAutoLaneCount")(pattern) + fn<Count>("Pattern::getCCLaneCount")(pattern);
    abi::copyUtf8Z(out.nameUtf8, sizeof out.nameUtf8, textAt(pattern, S.name));
}

void readLane(const TrackRef& track, void* model, int32_t number, int32_t lane, CuPatLane& out)
{
    void* pattern = patternAt(model, number);
    void* own = fn<GetAt>("Pattern::getStepLane")(pattern, lane);
    void* meta = modeOf(model) == CU_PAT_DRUM ? fn<GetAt>("PatternEditorModel::getLaneMeta")(model, lane) : nullptr;
    out.pitch = fn<int32_t(__fastcall*)(void*, int32_t, int32_t)>("PatternEditorModel::getLanePitch")(model, number, lane);
    out.flags = logic::laneFlags(meta && cb::at<uint8_t>(meta, S.mute), meta && cb::at<uint8_t>(meta, S.solo),
                                 fn<uint8_t(__fastcall*)(void*, int32_t)>("PatternEditorModel::isLaneSilent")(model, lane) != 0,
                                 cb::at<int32_t>(own, S.laneResolution) == S.resolutionFit);
    out.steps = fn<int32_t(__fastcall*)(void*, int32_t)>("Pattern::getLaneNrOfSteps")(pattern, lane);
    out.stepPpq = stepPpqOf(pattern, lane);
    out.swing = cb::at<double>(own, S.laneSwing);
    out.offsetPpq = logic::offsetPpq(cb::at<double>(own, S.laneOffset), out.stepPpq);
    out.direction = cb::at<int32_t>(own, S.laneDirection);
    out.sounding = static_cast<int32_t>(stepsIn(pattern, lane).size());
    if (meta) abi::copyUtf8Z(out.nameUtf8, sizeof out.nameUtf8, laneName(track, meta, out.pitch));
}

std::vector<CuPatStep> stepsIn(void* pattern, int32_t lane)
{
    const auto stepAt = fn<void*(__fastcall*)(void*, int32_t, int32_t)>("Pattern::getStep");
    const auto isActive = fn<uint8_t(__fastcall*)(void*)>("Step::isActive");
    const auto velocity = fn<int32_t(__fastcall*)(const double*)>("Pattern::velDoubleToInt");
    const int32_t steps = fn<int32_t(__fastcall*)(void*, int32_t)>("Pattern::getLaneNrOfSteps")(pattern, lane);
    const double stepPpq = stepPpqOf(pattern, lane);
    std::vector<CuPatStep> out;
    for (int32_t i = 0; i < steps; ++i) {
        void* step = stepAt(pattern, lane, i);
        const logic::Tie tie{ cb::at<int32_t>(step, S.tieLength), cb::at<int32_t>(step, S.tiePlace) };
        if (!logic::startsNote(isActive(step) != 0, tie)) continue;
        CuPatStep one{};
        one.step = i;
        one.length = logic::stepsOf(tie);
        const double kept = cb::at<double>(step, S.velocity);
        one.velocity = velocity(&kept);
        one.repeats = logic::repeats(cb::at<int32_t>(step, S.repeats));
        one.velocityVariance = logic::variance(cb::at<double>(step, S.variance));
        one.probability = cb::at<double>(step, S.probability);
        one.gate = cb::at<double>(step, S.gate);
        one.offsetPpq = logic::offsetPpq(cb::at<double>(step, S.offset), stepPpq);
        out.push_back(one);
    }
    return out;
}

std::vector<CuPatCurve> curvesIn(void* model, int32_t number)
{
    void* pattern = patternAt(model, number);
    std::vector<CuPatCurve> out;
    const int32_t automation = fn<Count>("Pattern::getAutoLaneCount")(pattern);
    for (int32_t i = 0; i < automation; ++i) {
        void* lane = fn<GetAt>("Pattern::getAutoLane")(pattern, i);
        const int32_t about = cb::at<int32_t>(lane, S.curveMeta);
        void* meta = fn<GetAt>("PatternEditorModel::getAutoMeta")(model, about);
        CuPatCurve one{};
        one.kind = CU_PAT_AUTOMATION;
        one.lane = fn<int32_t(__fastcall*)(void*, int32_t, int32_t)>("PatternEditorModel::getAutoLaneBoundStepLane")(model, number, about);
        countSteps(lane, one);
        abi::copyUtf8Z(one.nameUtf8, sizeof one.nameUtf8, textAt(meta, S.autoName));
        out.push_back(one);
    }
    const int32_t controllers = fn<Count>("Pattern::getCCLaneCount")(pattern);
    for (int32_t i = 0; i < controllers; ++i) {
        void* lane = fn<GetAt>("Pattern::getCCLane")(pattern, i);
        void* meta = fn<GetAt>("PatternEditorModel::getCCMeta")(model, cb::at<int32_t>(lane, S.curveMeta));
        CuPatCurve one{};
        one.kind = CU_PAT_CC;
        one.number = cb::at<int32_t>(meta, S.ccNumber);
        one.lane = -1;
        countSteps(lane, one);
        abi::copyUtf8Z(one.nameUtf8, sizeof one.nameUtf8, textAt(meta, S.ccName));
        out.push_back(one);
    }
    return out;
}

} // namespace cucu::service::pattern
