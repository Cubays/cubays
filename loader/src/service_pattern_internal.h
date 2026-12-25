#pragma once
// What the files of the core service cubays.exp.pattern share: the calls into Cubase (service_pattern_host.cpp). Tracks, ids and
// the time map are those of cubays.exp.arrange. UI thread.
#include <cstdint>
#include <string>
#include <vector>
#include <cubays/service_pattern.h>
#include "service_arrange_internal.h"
#include "service_pattern_logic.h"

namespace cucu::service::pattern {

using arrange::TrackRef;

// Nothing here catches a fault: the caller wraps it (arrange::reading). "Model": the PatternEditorModel of a track with all its
// patterns, "pattern": one Pattern of it, both borrowed. A number of a pattern, lane or curve has to be one there is.
bool  resolveHost(std::string& why);      // every function and offset was found; false: no service
bool  isPatternEvent(void* object);
int32_t patternOf(void* object);          // the number of the one it plays
void* modelOf(const TrackRef& track);     // null: none was made yet
int32_t modeOf(void* model);
int32_t patternCount(void* model);
int32_t activePattern(void* model);
void* patternAt(void* model, int32_t number);
void  readPattern(void* pattern, CuPatInfo& out);                          // all but structSize; so do the others
int32_t laneCount(void* pattern);
void  readLane(const TrackRef& track, void* model, int32_t number, int32_t lane, CuPatLane& out);
std::vector<CuPatStep> stepsIn(void* pattern, int32_t lane);
std::vector<CuPatCurve> curvesIn(void* model, int32_t number);

} // namespace cucu::service::pattern
