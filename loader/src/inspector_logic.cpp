#include "inspector_logic.h"
#include <cmath>
#include <cstring>
#include <cubays/cubays.h>

namespace cucu::inspector {

namespace {

struct TypeName { uint32_t bit; const char* name; };
constexpr TypeName kTypes[] = {
    { CU_TRACK_AUDIO, "Audio" },     { CU_TRACK_INSTRUMENT, "Instrument" }, { CU_TRACK_MIDI, "Midi" },
    { CU_TRACK_SAMPLER, "Sampler" }, { CU_TRACK_DRUM, "Drum" },             { CU_TRACK_GROUP, "Group" },
    { CU_TRACK_FX, "Effect" },       { CU_TRACK_VCA, "VCA" },               { CU_TRACK_FOLDER, "Folder" },
};
static_assert(kAllTrackTypes == (CU_TRACK_OTHER << 1) - 1, "kAllTrackTypes covers CuTrackType");

} // namespace

bool validId(const char* id)
{
    if (!id) return false;
    size_t n = strlen(id);
    if (n == 0 || n > 64) return false;
    for (size_t i = 0; i < n; ++i) {
        char c = id[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

int bodyHeight(float h)
{
    if (!(h > 0.f)) return kDefaultHeight;           // also NaN
    if (h >= (float)kMaxHeight) return kMaxHeight;
    int v = (int)std::lround(h);
    return v < kMinHeight ? kMinHeight : v;
}

int attachHeight(int h)
{
    int v = (h / 8) * 8;
    return v < 8 ? 8 : v;
}

const char* trackTypeName(uint32_t bit)
{
    for (const auto& t : kTypes) if (t.bit == bit) return t.name;
    return nullptr;
}

std::string trackTypeCondition(uint32_t mask)
{
    mask &= kAllTrackTypes;
    if (mask == 0 || mask == kAllTrackTypes) return {};
    std::string out;
    bool other = (mask & CU_TRACK_OTHER) != 0;
    for (const auto& t : kTypes) {
        bool in = (mask & t.bit) != 0;
        if (in == other) continue;        // OR the types in; with OTHER, AND NOT the types out
        if (!out.empty()) out += other ? " AND " : " OR ";
        if (other) out += "NOT ";
        out += "trackController/trackType:";
        out += t.name;
    }
    return out;
}

} // namespace cucu::inspector
