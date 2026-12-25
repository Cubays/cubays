#pragma once
// Pure half of trackListAll (service_arrange_tree.cpp): which tracks have a row in the project window, and which ones an
// instrument stack plays. No Cubase; exercised by loader/selftest/service_arrange_content_selftest.cpp.
#include <cstddef>
#include <vector>

namespace cucu::service::arrange::logic {

constexpr int kStackLayers = 8;          // Cubase gives a stack no more (0x27BC6B0)

// A track as it was read, a folder before what is in it.
struct TreeTrack {
    int  folder = -1;                    // index of the one it lies in, -1: the top level
    bool stack = false;
    bool closed = false;                 // a folder or stack
    bool hidden = false;
    bool banned = false;                 // Cubase never shows it: no track of the user's
    bool instrument = false;             // of the class a stack plays
    bool io = false;                     // the Input/Output folder; the answer: also what is in it
    bool upper = false;                  // has a row in the upper part of a divided Track List; the answer: also what is in it
    // answers
    bool listed = false;                 // has a row now
    int  layer = 0;                      // 1..kStackLayers in the stack it lies in, 0: that one does not play it
};

inline void answer(std::vector<TreeTrack>& all)
{
    std::vector<int> layers(all.size());
    for (TreeTrack& t : all) {
        const TreeTrack* in = t.folder < 0 ? nullptr : &all[static_cast<size_t>(t.folder)];
        t.listed = !t.hidden && !t.banned && (!in || (in->listed && !in->closed));
        if (in) t.io = in->io, t.upper = in->upper;
        if (in && in->stack && t.instrument && layers[static_cast<size_t>(t.folder)] < kStackLayers)
            t.layer = ++layers[static_cast<size_t>(t.folder)];
    }
}

} // namespace cucu::service::arrange::logic
