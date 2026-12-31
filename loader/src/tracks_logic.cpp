#include "tracks_logic.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <unordered_map>
#include <unordered_set>

namespace cucu::tracks {

const char* kindName(Kind k)
{
    switch (k) {
    case Kind::Audio: return "audio";
    case Kind::Instrument: return "instrument";
    case Kind::Midi: return "midi";
    case Kind::Sampler: return "sampler";
    case Kind::Drum: return "drum";
    case Kind::Group: return "group";
    case Kind::Fx: return "fx";
    case Kind::Vca: return "vca";
    case Kind::Folder: return "folder";
    case Kind::Other: return "other";
    }
    return "other";
}

Kind classify(std::string_view eventClass, std::string_view deviceClass, Kind last)
{
    if (eventClass == "MAudioTrackEvent") return Kind::Audio;
    if (eventClass == "MInstrumentTrackEvent") return Kind::Instrument;
    if (eventClass == "MSamplerTrackEvent") return Kind::Sampler;
    if (eventClass == "MDrumTrackEvent") return Kind::Drum;   // Drum track (Drum Machine), seen live
    if (eventClass == "MMidiTrackEvent") return Kind::Midi;
    if (eventClass == "MFolderTrack") return Kind::Folder;
    if (eventClass == "MDeviceTrackEvent") {
        if (deviceClass == "VSTFxChannel") return Kind::Fx;
        if (deviceClass == "VSTGroupChannel") return Kind::Group;
        if (deviceClass == "VSTVCAChannel") return Kind::Vca;
        if (deviceClass.empty() && (last == Kind::Fx || last == Kind::Group || last == Kind::Vca)) return last;
    }
    return Kind::Other;
}

bool isLane(std::string_view eventClass) { return eventClass == "MAutomationTrackEvent" || eventClass == "MLaneTrackEvent"; }

Life lifeOf(bool listed, bool hasChannel, bool channelAlive, bool trackHoldsChannel)
{
    if (listed) return Life::Listed;
    if (hasChannel && channelAlive && trackHoldsChannel) return Life::Unlisted;
    return Life::Gone;
}

bool infoChanged(const Info& a, const Info& b)
{
    return a.name != b.name || a.hasColor != b.hasColor || (a.hasColor && a.color != b.color) ||
           a.enabled != b.enabled || a.hasInserts != b.hasInserts || a.kind != b.kind;
}

ListDiff diffLists(const std::vector<uintptr_t>& prev, const std::vector<uintptr_t>& next)
{
    ListDiff d;
    std::unordered_set<uintptr_t> inPrev(prev.begin(), prev.end()), inNext(next.begin(), next.end());
    for (uintptr_t h : next) if (!inPrev.count(h)) ++d.added;
    for (uintptr_t h : prev) if (!inNext.count(h)) ++d.removed;
    // The common tracks in prev's order, as positions in next: what is not on their longest increasing run moved.
    std::unordered_map<uintptr_t, size_t> posInNext;
    for (size_t i = 0; i < next.size(); ++i) posInNext.emplace(next[i], i);
    std::vector<size_t> seq;
    for (uintptr_t h : prev)
        if (auto it = posInNext.find(h); it != posInNext.end()) seq.push_back(it->second);
    std::vector<size_t> tails;   // tails[k]: smallest last position of an increasing run of length k + 1
    for (size_t p : seq) {
        auto it = std::lower_bound(tails.begin(), tails.end(), p);
        if (it == tails.end()) tails.push_back(p);
        else *it = p;
    }
    d.moved = (int)(seq.size() - tails.size());
    return d;
}

int WatchCounts::add(uintptr_t track, const std::string& owner)
{
    return ++counts_[track][owner];
}

int WatchCounts::remove(uintptr_t track, const std::string& owner)
{
    auto t = counts_.find(track);
    if (t == counts_.end()) return -1;
    auto o = t->second.find(owner);
    if (o == t->second.end()) return -1;
    int left = --o->second;
    if (left <= 0) {
        t->second.erase(o);
        if (t->second.empty()) counts_.erase(t);
        left = 0;
    }
    return left;
}

std::vector<uintptr_t> WatchCounts::dropOwner(const std::string& owner)
{
    std::vector<uintptr_t> unwatched;
    for (auto t = counts_.begin(); t != counts_.end();) {
        t->second.erase(owner);
        if (t->second.empty()) { unwatched.push_back(t->first); t = counts_.erase(t); }
        else ++t;
    }
    return unwatched;
}

int WatchCounts::count(uintptr_t track, const std::string& owner) const
{
    auto t = counts_.find(track);
    if (t == counts_.end()) return 0;
    auto o = t->second.find(owner);
    return o == t->second.end() ? 0 : o->second;
}

std::vector<uintptr_t> WatchCounts::tracks() const
{
    std::vector<uintptr_t> out;
    out.reserve(counts_.size());
    for (const auto& [t, owners] : counts_) out.push_back(t);
    return out;
}

bool qcStateChanged(const QcState& a, const QcState& b)
{
    if (a.read != b.read || a.learning != b.learning || (a.learning && a.learnSlot != b.learnSlot)) return true;
    for (size_t i = 0; i < std::size(a.dest); ++i)
        if (a.dest[i] != b.dest[i]) return true;
    return false;
}

int32_t qcToInt(double normalized, int32_t min, int32_t max)
{
    if (max <= min) return min;
    if (!(normalized > 0.0)) return min;          // also NaN
    if (normalized >= 1.0) return max;
    double v = (double)min + normalized * ((double)max - (double)min);
    return (int32_t)std::clamp<double>(std::floor(v + 0.5), (double)min, (double)max);
}

double qcToNormalized(int32_t v, int32_t min, int32_t max)
{
    if (max <= min) return 0.0;
    return std::clamp(((double)v - (double)min) / ((double)max - (double)min), 0.0, 1.0);
}

QcHeaderVerdict qcHeaderCheck(const char* name, bool set, int32_t value)
{
    enum { R = 1, W = 2 };
    struct Entry { const char* name; int access; };
    static const Entry kNames[] = {
        { "QCActive", R | W }, { "QCReadAll", R | W }, { "QCWriteAll", R | W },
        { "resetToDefault", W },
        { "active", R }, { "supportSetDefaultFactoryQC", R },
    };
    if (!name) return QcHeaderVerdict::UnknownName;
    for (const Entry& e : kNames) {
        if (std::strcmp(e.name, name) != 0) continue;
        if (set && !(e.access & W)) return QcHeaderVerdict::ReadOnly;
        if (!set && !(e.access & R)) return QcHeaderVerdict::WriteOnly;
        if (set && value != 1 && (value != 0 || std::strcmp(name, "resetToDefault") == 0)) return QcHeaderVerdict::BadValue;
        return QcHeaderVerdict::Ok;
    }
    return QcHeaderVerdict::UnknownName;
}

void QcLearns::start(uintptr_t track, uintptr_t channel, const std::string& owner)
{
    for (S& s : s_)
        if (s.track == track && s.owner == owner) { s.channel = channel; return; }
    s_.push_back({ track, channel, owner });
}

std::vector<uintptr_t> QcLearns::dropOwner(const std::string& owner)
{
    std::vector<uintptr_t> ended;
    for (auto it = s_.begin(); it != s_.end();) {
        if (it->owner != owner) { ++it; continue; }
        ended.push_back(it->channel);
        it = s_.erase(it);
    }
    return offOf(ended);
}

int QcLearns::dropChannel(uintptr_t channel)
{
    size_t n = s_.size();
    s_.erase(std::remove_if(s_.begin(), s_.end(), [&](const S& s) { return s.channel == channel; }), s_.end());
    return (int)(n - s_.size());
}

bool QcLearns::on(uintptr_t channel) const
{
    return std::any_of(s_.begin(), s_.end(), [&](const S& s) { return s.channel == channel; });
}

std::vector<uintptr_t> QcLearns::offOf(const std::vector<uintptr_t>& ended) const
{
    std::vector<uintptr_t> off;
    for (uintptr_t c : ended)
        if (!on(c) && std::find(off.begin(), off.end(), c) == off.end()) off.push_back(c);
    return off;
}

} // namespace cucu::tracks
