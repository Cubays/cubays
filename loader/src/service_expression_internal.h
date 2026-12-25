#pragma once
// What the files of the core service cubays.exp.expression share: the calls into Cubase for Note Expression
// (service_expression_host.cpp) and for expression maps and articulations (service_expression_maps_host.cpp), and the editing
// functions of the table. Which curves may be written and what a direction over a range changes: service_expression_logic.h.
// Ids, contexts, the time map, the edit object and the rules for a refusal are those of cubays.exp.arrange. UI thread.
#include <cstdint>
#include <string>
#include <vector>
#include <cubays/service_expression.h>
#include "service_arrange_edit_internal.h"
#include "service_expression_logic.h"

namespace cucu::service::expression {

using arrange::CubaseTimeMap;
using arrange::PartRef;
using arrange::Project;
using arrange::Ref;
using arrange::TrackRef;
using arrange::Verdict;
using arrange::refuse;

// ------------------------------------------------------------------ Cubase (service_expression_host.cpp)
// Nothing here catches a fault: a read is wrapped by its caller, a write must not be (runtime.h). "Note": MMidiNote*, "event":
// MEvent*, both borrowed.
bool  resolveHost(std::string& why);      // every function behind a slot is the one that was read; false: no service
void* memory(int32_t size);               // of Cubase's own operator new, for what one of its constructors fills
void* midiTrackOf(const TrackRef& track); // its MMidiTrack, null: another kind

// What the notes and events of a part are read and edited with.
class List {
public:
    List(void* project, void* partObject);
    explicit operator bool() const { return bool(iface_); }
    void*  iface() const { return iface_.p; }
    void*  node() const;                                     // MListNode*, as a command takes it
    bool   inSeconds() const;                                // the time base of its positions
    double positionAt(double seconds) const;                 // in the project -> in its own unit
private:
    void* main() const;
    Ref iface_;
};

// Cubase's own commands, all done at commit.
class Commands {
public:
    explicit operator bool() const { return bool(edit_); }
    arrange::ProjectEdit& edit() { return edit_; }
    void add(void* command);                                 // takes it over
    void insert(void* event, void* node);                    // takes the reference of the event
    void remove(void* event, void* node);
    void commit(void* project) { edit_.commit(project); }
private:
    arrange::ProjectEdit edit_;
};

std::vector<CuExprInfo> offered(void* midiTrack);            // the instrument's own list
// What holds the points of a note, null: it has none yet.
void* pointsOf(void* note);                                  // MListNode*
bool  hasOtherData(void* note);                               // it has articulations, but none of the kind Cubase draws curves in
void  makePoints(Commands& commands, void* note);            // it has a list after the commit
void  removePoints(Commands& commands, void* note, const List& list);   // the list too
bool  inSeconds(void* node);
struct PointEvent { void* event; CuExprKey key; double position, value; };   // position: from the start of the note, in the unit of the list
std::vector<PointEvent> readPoints(void* points);            // in its order
void* newPoint(const CuExprKey& key, double position, double value, uint8_t channel);   // one reference
double releaseOf(void* note);                                // in the unit of the part's list
void  setRelease(Commands& commands, void* note, const List& list, double length);

// ------------------------------------------------------------------ expression maps (service_expression_maps_host.cpp)
// "Map": ExpressionMap*, "visual": USlotVisuals* (one articulation of it), "attribute": what is on an event; all borrowed.
bool  resolveMaps(std::string& why);
std::vector<void*> mapsOf();                                // of the active project
std::string nameOfMap(void* map);
int32_t slotCount(void* map);
void  addRef(void* map);                                     // arrange::release takes it back
Ref   mapFromFile(const std::u16string& path);               // in no project yet; null: no map
void* sameMap(void* map);                                    // the one of the active project, null: it does not have it
void  addMap(Commands& commands, void* map);                 // to the active project
void* mapOfTrack(void* midiTrack);                           // null: none
void  setMapOfTrack(void* midiTrack, void* mapOrNull);       // at once, not in the Edit History

struct Articulation { void* visual = nullptr; int32_t number = 0, group = 0; bool direction = false; std::string name, text; };
std::vector<Articulation> articulationsOf(void* map);
std::string groupName(void* map, int32_t group);
void  readSlot(void* map, int32_t index, CuExprSlot& out);   // all but structSize

struct Mark { void* attribute; const Articulation* of; };
std::vector<Mark> marksOn(void* event, const std::vector<Articulation>& all, bool isNote);   // `of` points into `all`
void  addMark(Commands& commands, void* note, const List& list, const Articulation& what);
void  removeMark(Commands& commands, void* note, const List& list, void* attribute);
void  replaceMark(Commands& commands, void* note, const List& list, void* attribute, const Articulation& what);

struct DirectionEvent { void* object; logic::Direction is; };
std::vector<DirectionEvent> directionsIn(CubaseTimeMap& map, void* partObject, const List& list, const std::vector<Articulation>& all);   // by position
// `what` null: the end of `group`. One reference; `position` in the unit of the list.
void* newDirection(const Articulation* what, int32_t group, double position);

// ------------------------------------------------------------------ service_expression_edit.cpp
int editCurveSet(const CuHost* self, CuArrPartId part, CuArrNoteId note, const CuExprKey* key, const CuExprPoint* points, int count);
int editCurvesDelete(const CuHost* self, CuArrPartId part, CuArrNoteId note);
int editReleaseSet(const CuHost* self, CuArrPartId part, CuArrNoteId note, double releasePpq);

// ------------------------------------------------------------------ service_expression_maps.cpp
void describeMap(void* map, CuExprMap& out);
Verdict findMap(const char* utf8, void*& out);                         // by its name
Verdict findMapOf(const TrackRef& track, void*& out);                  // the one the track uses
std::vector<logic::OtherPart> otherParts(void* project, CubaseTimeMap& map, const PartRef& part, const std::vector<Articulation>& all);   // of its track
int editMapLoad(const CuHost* self, const char* pathUtf8, CuExprMap* out);
int editMapSet(const CuHost* self, CuTrack track, const char* mapUtf8);
int editArticulationSet(const CuHost* self, CuArrPartId part, const CuArrNoteId* notes, int count, int32_t number);
int editArticulationClear(const CuHost* self, CuArrPartId part, const CuArrNoteId* notes, int count, int32_t group);
int editDirectionSet(const CuHost* self, CuArrPartId part, int32_t number, double fromPpq, double toPpq);
int editDirectionClear(const CuHost* self, CuArrPartId part, int32_t group, double fromPpq, double toPpq);

} // namespace cucu::service::expression
