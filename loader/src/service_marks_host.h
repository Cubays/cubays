#pragma once
// What "cubays.exp.marks" asks of Cubase (service_marks_host.cpp): where an event and a row of the Track List are drawn, a frame
// there, and a repaint. UI thread. Events and rows apart: what one of them lacks leaves the other. A call that faults is
// caught and ends that kind for the session: broken() stays true for it.
#include <string>
#include <vector>
#include <cubays/cubays.h>

namespace cucu::service::marks {

enum class Kind { Event, Track };

// The colour of the frame for this event (MEvent*, only its address), 0: none. Asked in every paint, after Cubase has drawn the
// event or the row.
using ColorOf = CuColor (*)(const void* event);

bool resolve(Kind kind, std::string& why);             // checks everything that kind needs, hooks nothing
bool install(Kind kind, ColorOf colorOf);              // once; false: the hook is not in, the log says why
bool broken(Kind kind);

// Has these drawn again: all events that are in sight, or the rows of these tracks (MTrackEvent*, only their addresses).
void repaintEvents();
void repaintRows(const std::vector<const void*>& events);
void repaintAll(Kind kind);

void onProjectChanged();                               // from model.cpp, service_marks.cpp has it

} // namespace cucu::service::marks
