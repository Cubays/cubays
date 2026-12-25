#pragma once
// What the files of the core service cubays.exp.automation share: the calls into Cubase (service_automation_host.cpp), used by
// the functions that read (service_automation.cpp) and the one that writes (service_automation_edit.cpp). Curves as numbers and
// what a write does to them: service_automation_logic.h. The edit a write belongs to is one of cubays.exp.arrange, whose time
// map, edit object and rules for a refusal are used here too (service_arrange_internal.h). UI thread.
#include <cstdint>
#include <string>
#include <vector>
#include <cubays/service_automation.h>
#include "service_arrange_internal.h"
#include "service_automation_logic.h"

namespace cucu::service::automation {

using arrange::Project;
using arrange::Ref;
using arrange::Verdict;
using arrange::refuse;

// ------------------------------------------------------------------ Cubase (service_automation_host.cpp)
// Nothing here catches a fault: a read is wrapped by its caller, a write must not be (runtime.h).

bool resolveHost(std::string& why);       // every function behind a slot is the one that was read; false: no service
bool curvesWritable();                    // curved segments can be made on this build

// What a CuAutoTarget names now. A curve belongs to the device that has the value and to the number of the value there.
struct Target {
    void*   value = nullptr;              // Binding::Value*
    void*   owner = nullptr;              // PDeviceNode*
    int32_t tag = 0;
    void*   channel = nullptr;            // the device of the track: the mixer channel, for a rack instrument the instrument
    void*   track = nullptr;              // MTrackEvent* whose lanes hold its curve; null: none
    int32_t kind = 0;                     // CuAutoKind
};
Verdict findTarget(const CuAutoTarget& want, Target& out);
// The other way, for a lane: false when this service has no name for it.
bool nameOf(const Target& onTrack, void* lane, CuAutoTarget& out);
Verdict findChannel(CuTrack track, Target& onTrack);        // channel and track only

bool   automatable(const Target& t);      // Cubase's own answer
double presentValue(const Target& t);     // 0..1; its setting while a modulator moves it
bool   decibels(const Target& t);         // its value is a fader of an audio channel or a send
double normOfDb(const Target& t, double db);
double dbOfNorm(const Target& t, double norm);

struct Switches { bool read = false, write = false; };
Switches switchesOf(const Target& t);
void     setRead(const Target& t, bool on);
void     setWrite(const Target& t, bool on);

// Lanes: MAutomationTrackEvent*, borrowed. Good until the next edit or UI turn.
std::vector<void*> lanesOf(void* track);
void* laneOf(const Target& t);            // null: Cubase has none yet
void* makeLane(const Target& t);          // laneOf, made when there is none. No history entry. Null: Cubase refused
int32_t pointCount(void* lane);
bool  steppedLane(void* lane);
bool  steppedValue(const Target& t);      // what its lane will be
bool  beingWritten(void* lane);           // a pass of Cubase's own recording of this curve runs
bool  mutedLane(void* lane);
bool  lockedByUser(void* event);          // one of the lock attributes, on a lane or a track
uint32_t combinedWith(void* lane);        // CU_AUTO_COMBINED_*
bool  openEnds();                         // Virgin Territory

// Between quarter notes and the unit in which a lane keeps its positions: ticks, or seconds with linear time base.
class Positions {
public:
    Positions(void* project, const Target& t);
    double toLane(double ppq);
    double toPpq(double lane);
    double toSeconds(double lane);
    double tick(double at);                   // the length of one tick there, the shorter one where the tempo jumps
private:
    arrange::CubaseTimeMap map_;
    bool seconds_;
};

// The points of the lane in order; `objects`: Cubase's object of each (IProjectObject*), borrowed.
std::vector<logic::Point> readPoints(void* lane, std::vector<void*>* objects = nullptr);

// One edit of the points of a lane, all of it done at commit. `first` of insert: the lane is empty, and Cubase keeps the present value
// to put it back when the edit is undone.
class PointEdit {
public:
    PointEdit(void* project, void* lane);
    explicit operator bool() const { return edit_ && context_; }
    bool remove(void* object) { return edit_.remove(context_.p, object); }
    bool insert(Positions& at, const logic::Point& p, bool first);
    void commit() { edit_.commit(project_); }
private:
    void* project_;
    void* lane_;
    Ref   context_;
    arrange::ProjectEdit edit_;
};

// ------------------------------------------------------------------ shared by reads and writes (service_automation.cpp)
struct Curve {
    Target target;
    void*  lane = nullptr;                // null: none yet
    logic::Lane is;                       // as numbers, empty without a lane
    std::vector<void*> objects;           // one for each point
};
void readCurve(const Project& project, Curve& c);           // for c.target and c.lane as they are now
Verdict checkWritable(const Curve& c);

// ------------------------------------------------------------------ service_automation_edit.cpp
int editPointsReplace(const CuHost* self, const CuAutoTarget* target, double fromPpq, double toPpq, const CuAutoPoint* points, int count,
                      int after, CuAutoWritten* out);
int editSetSwitches(const CuHost* self, const CuAutoTarget* target, int readOn, int writeOn);

} // namespace cucu::service::automation
