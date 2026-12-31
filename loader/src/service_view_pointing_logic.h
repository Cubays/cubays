#pragma once
// What the owner points at (cubays.exp.view), without Cubase: which tracks a range covers, which window, which parts of a Key
// Editor. loader/selftest/service_view_selftest.cpp.
#include <cstdint>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace cucu::service::view::logic {

// ------------------------------------------------------------------ the project window
// One row of the Track List: a track, or one of its lanes or automation tracks, which stand below it.
struct TrackRow {
    void* event = nullptr;
    bool  covered = false;
};
struct TrackPlace {
    void* event = nullptr;
    void* folder = nullptr;                                 // an event before it in the list, null: in none
};

// False: it lies on none of them. Cubase keeps the times of a range when he selects no track any more.
inline bool addCovered(const std::vector<TrackRow>& rows, const std::vector<TrackPlace>& tracks, std::unordered_set<void*>& covered)
{
    std::unordered_set<void*> known;
    for (const TrackPlace& t : tracks) known.insert(t.event);
    void* track = nullptr;
    bool any = false;
    for (const TrackRow& row : rows) {
        any |= row.covered;
        if (known.contains(row.event)) track = row.event;   // else it belongs to the track above it
        if (row.covered && track) covered.insert(track);
    }
    return any;
}
// With a folder goes all that is in it, at any depth, as with Cubase's own Delete Range (0x2EC7560). In the order of `tracks`.
inline std::vector<void*> tracksCovered(const std::vector<TrackPlace>& tracks, std::unordered_set<void*> covered)
{
    std::vector<void*> all;
    for (const TrackPlace& t : tracks)
        if (covered.contains(t.event) || (t.folder && covered.contains(t.folder))) {
            covered.insert(t.event);
            all.push_back(t.event);
        }
    return all;
}

// ------------------------------------------------------------------ the Key Editors
// A Key Editor in a window of its own has the same class of controller as a project window. Whose part it edits tells the
// other projects apart.
inline bool mayHoldEditor(bool projectWindow, std::string_view controller) { return projectWindow || !controller.empty(); }

struct EditedPart {
    void* part = nullptr;
    void* track = nullptr;
};
// `shown`: the parts it shows, the active one first. The ones an edit in it changes, by Cubase's own rule (0x2DA2E00).
inline std::vector<void*> partsInScope(const std::vector<EditedPart>& shown, int32_t scope)
{
    constexpr int32_t kActivePart = 1, kActiveTrack = 2;
    std::vector<void*> parts;
    for (const EditedPart& p : shown) {
        if (scope == kActivePart && !parts.empty()) break;
        if (scope != kActiveTrack || p.track == shown.front().track) parts.push_back(p.part);
    }
    return parts;
}

struct Editor {
    std::vector<void*> parts;                               // only the ones of the active project
    bool range = false;
};
// The first one with a range, else the first one; -1: none of the active project.
inline int editorToTell(const std::vector<Editor>& all)
{
    int first = -1;
    for (size_t i = 0; i < all.size(); ++i) {
        if (all[i].parts.empty()) continue;
        if (all[i].range) return static_cast<int>(i);
        if (first < 0) first = static_cast<int>(i);
    }
    return first;
}

} // namespace cucu::service::view::logic
