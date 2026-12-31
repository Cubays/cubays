#pragma once
// Pure parts of the per-track model (model.cpp): what kind a track is, whether a watched track still lives, what
// changed between two track lists, and the per-mod watch counts. No Cubase, no Windows calls: the core selftest
// (loader/selftest) runs them offline.
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace cucu::tracks {

// A track's kind, from its classes. Mapped to one CuTrackType bit at the API.
enum class Kind { Audio, Instrument, Midi, Sampler, Drum, Group, Fx, Vca, Folder, Other };
const char* kindName(Kind k);

// `eventClass`: the track event's class ("MAudioTrackEvent"); `deviceClass`: its device node's ("VSTFxChannel"),
// "" for none. Group / FX / VCA tracks share one event class and are told apart by their channel: one without a
// channel (switched off) keeps `last`, the kind it had when it had one (Other when never seen with one).
Kind classify(std::string_view eventClass, std::string_view deviceClass, Kind last = Kind::Other);

// A row of the Track List that is no track but shows a part of the track above it: an automation lane, or a lane of a
// Track Version or of a track's takes. Tempo, signature, marker and the other special tracks are tracks.
bool isLane(std::string_view eventClass);

// A watched track after a refresh.
enum class Life {
    Listed,     // in the Track List walk: alive (with or without a channel: Disable Track keeps it listed)
    Unlisted,   // not listed but alive: hidden, or a child of a collapsed folder (its channel is alive and held)
    Gone,       // not listed, and no live channel it still holds: deleted (kept for undo), or not provably alive
};
// `channelAlive`: the channel's listener has not reported its end; `trackHoldsChannel`: the track's device-node field
// still points at that channel. A track event that is not listed is never read, so only these two decide.
Life lifeOf(bool listed, bool hasChannel, bool channelAlive, bool trackHoldsChannel);

// The state of one track the core reports (trackInfo / trackName).
struct Info {
    std::string name;
    uint32_t color = 0;
    bool hasColor = false;
    bool enabled = false;      // has a device node (Disable Track takes it away)
    bool hasInserts = false;   // its channel has insert slots
    bool selected = false;
    Kind kind = Kind::Other;
};
// A change mods hear about as CU_EVENT_TRACKS_CHANGED: everything but the selection (CU_EVENT_ACTIVE_TRACK_CHANGED).
bool infoChanged(const Info& a, const Info& b);

// What a new list of track handles changed against the old one (project order).
struct ListDiff {
    int added = 0;     // in `next` only
    int removed = 0;   // in `prev` only
    int moved = 0;     // in both, at another place relative to the others (prev and next without added / removed)
    bool any() const { return added || removed || moved; }
};
ListDiff diffLists(const std::vector<uintptr_t>& prev, const std::vector<uintptr_t>& next);

// trackWatch counts: per track handle, per mod. A track is watched while any mod's count is above 0.
class WatchCounts {
public:
    int  add(uintptr_t track, const std::string& owner);      // the mod's count after the call
    int  remove(uintptr_t track, const std::string& owner);   // the mod's count after the call; -1 if it held none
    std::vector<uintptr_t> dropOwner(const std::string& owner);   // the tracks no mod watches any more after it
    bool watched(uintptr_t track) const { return counts_.count(track) != 0; }
    int  count(uintptr_t track, const std::string& owner) const;
    std::vector<uintptr_t> tracks() const;
    void clear() { counts_.clear(); }
    bool empty() const { return counts_.empty(); }
private:
    std::map<uintptr_t, std::map<std::string, int>> counts_;
};

// ---------------------------------------------------------------- track Quick Controls (qc.cpp, model.cpp)
// What CU_EVENT_TRACK_QC_CHANGED compares between two refreshes: which parameter each slot drives (its value object,
// identity only) and Cubase's learn. Values are not part of it.
struct QcState {
    bool read = false;              // the track's QC node was reached
    uintptr_t dest[8] = {};         // each slot's destination, 0 = empty
    bool learning = false;
    int learnSlot = -1;             // the slot learn assigns (only while learning)
};
bool qcStateChanged(const QcState& a, const QcState& b);

// A slot's value on Cubase's integer scale (the QuickControl value's min..max) from 0..1 and back; clamped.
int32_t qcToInt(double normalized, int32_t min, int32_t max);
double  qcToNormalized(int32_t v, int32_t min, int32_t max);

// The Inspector's QC header values (CuHost.trackQcHeader): a whitelist of names, each readable and / or writable. A name not
// listed, or the wrong direction, is refused; `value` is what a write may carry (the switches are 0 / 1, resetToDefault only 1).
enum class QcHeaderVerdict { Ok, UnknownName, ReadOnly, WriteOnly, BadValue };
QcHeaderVerdict qcHeaderCheck(const char* name, bool set, int32_t value);

// Cubase's track QC learn as mods switched it on (trackQcLearn): per track and mod, on the channel the track had then
// (`channel`: the model's channel id, a re-created channel is another one). Cubase has one learn per channel: it is
// switched off when the last session on that channel ends (provided the channel lives, which the model knows).
class QcLearns {
public:
    void start(uintptr_t track, uintptr_t channel, const std::string& owner);   // again for the same track: its channel now
    // Every session of `owner` ends (mod unload): the channels to switch off.
    std::vector<uintptr_t> dropOwner(const std::string& owner);
    // Cubase's learn on `channel` went off (Esc, the Inspector, the channel ended): its sessions end, nothing to switch.
    int dropChannel(uintptr_t channel);   // sessions dropped
    // Sessions whose track no longer has that channel live (`holds(track, channel)` false: not active nor watched any
    // more, switched off, deleted, the project changed) end: the channels to switch off.
    template <class Holds> std::vector<uintptr_t> prune(Holds holds)
    {
        std::vector<uintptr_t> ended;
        for (auto it = s_.begin(); it != s_.end();) {
            if (holds(it->track, it->channel)) { ++it; continue; }
            ended.push_back(it->channel);
            it = s_.erase(it);
        }
        return offOf(ended);
    }
    bool on(uintptr_t channel) const;   // a session is on that channel
    bool empty() const { return s_.empty(); }
    size_t size() const { return s_.size(); }
    void clear() { s_.clear(); }
private:
    struct S { uintptr_t track; uintptr_t channel; std::string owner; };
    std::vector<uintptr_t> offOf(const std::vector<uintptr_t>& ended) const;   // the ended channels no session is left on, once each
    std::vector<S> s_;
};

} // namespace cucu::tracks
