#pragma once
// What the files of the core service cubays.exp.time share: Cubase's own work on a stretch of the song (service_time_host.cpp), used
// by the functions a mod calls (service_time.cpp). Contexts, the time map, the edit object and the rules for a refusal are those of
// cubays.exp.arrange (service_arrange_internal.h). UI thread.
#include <string>
#include <unordered_set>
#include <vector>
#include "service_arrange_internal.h"
#include "service_time_logic.h"

namespace cucu::service::time {

using arrange::CubaseTimeMap;
using arrange::Project;
using arrange::ProjectEdit;
using arrange::Ref;
using arrange::Verdict;
using arrange::refuse;

// ------------------------------------------------------------------ Cubase (service_time_host.cpp)
// Nothing here catches a fault: these are writes (runtime.h). Times are seconds.

bool resolveHost(std::string& why);       // every function behind a slot is the one that was read; false: no service

// Which tracks a call is about.
struct Scope {
    std::vector<void*> tracks;            // IProjectObject*, no folders among them; empty: the whole song
    bool linearOnly = false;              // of the whole song only the tracks with linear time base, by seconds, the global tracks stay
    bool wholeSong() const { return tracks.empty(); }
};

// The steps that put time in or take it out. False: something that is locked is in the way, or being recorded, and Cubase stopped
// there: the edit has to be dropped, it holds only a part of the steps.
bool addInsert(ProjectEdit& step, void* project, const Scope& scope, double start, double length);
bool addRemove(ProjectEdit& step, void* project, const Scope& scope, double start, double length);

// A stretch as Cubase copies it: with the tempo and the signatures when it is the whole song, else track by track.
class Stretch {
public:
    Stretch() = default;
    ~Stretch();
    Stretch(const Stretch&) = delete;
    Stretch& operator=(const Stretch&) = delete;
    bool take(void* project, const Scope& scope, double start, double end);
    bool layOver(ProjectEdit& step, void* project, double at);     // on the same tracks; once
private:
    struct Part { void* track; void* content; };                   // MTransferTrack*, owned by the matrix
    void* matrix_ = nullptr;                                       // MTransferMatrix*, one reference
    bool  whole_ = false;
    std::vector<Part> parts_;
};

void addLength(ProjectEdit& step, void* project, double seconds);  // the length of the project

} // namespace cucu::service::time
