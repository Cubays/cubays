#pragma once
// The calls into Cubase behind what the owner points at (cubays.exp.view: selectedRange, editorRange, editorParts).
// service_view_pointing_host.cpp. UI thread. Runs unguarded.
#include <string>
#include <vector>

namespace cucu::service::view {

bool resolvePointing(std::string& why);

// The event displays of the active project's window: two when the Track List is divided. And the rows of one, PTrackListEntry*.
std::vector<void*> trackLists();
std::vector<void*> listRows(void* view);

// The range on screen, in seconds. false: there is none. All: IProjectObject*.
// In the project window, and the tracks of the project it covers, from the top.
bool windowRange(void* project, double& start, double& end, std::vector<void*>& covered);
// In the Key Editor. `parts`: the MIDI parts the open one edits, the active one first, also when there is no range; empty: none is open.
bool keyEditorRange(void* project, double& start, double& end, std::vector<void*>& parts);
// Those of the Key Editor with this event display, in the same order; empty: no such editor is open.
std::vector<void*> keyEditorParts(void* project, const void* view);

} // namespace cucu::service::view
