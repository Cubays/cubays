#pragma once
// Pure part of the track Inspector sections (inspector.cpp): ids, the body height, the track-type condition. No Cubase,
// no Windows calls: the core selftest (loader/selftest) runs it offline.
#include <cstdint>
#include <string>

namespace cucu::inspector {

inline constexpr int kDefaultHeight = 64;      // DIPs, desc.height <= 0
inline constexpr int kMinHeight = 8;
inline constexpr int kMaxHeight = 2000;
inline constexpr int kAttachWidth = 176;       // the canvas's width until it is attached (below the Inspector's 178 minimum)

// [A-Za-z0-9._-], 1..64 characters: the id is a path segment and the key Cubase saves the section's state under.
bool validId(const char* id);

// desc.height / inspectorSectionSetHeight in DIPs -> the body height (rounded, kDefaultHeight for <= 0 or NaN,
// clamped to kMinHeight..kMaxHeight).
int bodyHeight(float h);

// The canvas's height until it is attached: `h` down to a multiple of 8 (at least 8). The UPlugView asks for the
// canvas's size, scaled to pixels and back, when it attaches, and Cubase gives any difference to the main window;
// a multiple of 8 DIPs round-trips at every 12.5 % scale step.
int attachHeight(int h);

// Cubase's trackType: names (inspector-track.xml) for one CuTrackType bit; nullptr for CU_TRACK_OTHER / unknown.
const char* trackTypeName(uint32_t bit);
inline constexpr uint32_t kAllTrackTypes = (1u << 10) - 1;   // CU_TRACK_AUDIO .. CU_TRACK_OTHER

// The item condition for a CuTrackType mask, evaluated by Cubase against the Inspector's controller:
// "" (no condition: every track) for 0 or every type; the types ORed ("trackController/trackType:Audio OR ...");
// with CU_TRACK_OTHER the types left out, each negated and ANDed ("NOT trackController/trackType:Midi AND ...").
std::string trackTypeCondition(uint32_t mask);

} // namespace cucu::inspector
