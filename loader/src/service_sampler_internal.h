#pragma once
// What the files of the core service cubays.exp.sampler share: the calls into the Sampler Track's plug-in (service_sampler_host.cpp),
// used by the reads and the edits (service_sampler.cpp). Which parameters and which bytes: service_sampler_logic.h. The edit, its Undo
// and the tracks are those of cubays.exp.arrange. UI thread.
#include <functional>
#include <string>
#include <utility>
#include <vector>
#include <cubays/service_sampler.h>
#include "service_arrange_internal.h"
#include "service_sampler_logic.h"

namespace cucu::service::sampler {

using arrange::Project;
using arrange::TrackRef;
using arrange::Verdict;
using arrange::refuse;

bool resolveHost(std::string& why);        // the slots of the plug-in's interface, and what the calls need of Cubase

// The state the plug-in saves: `sound` is all that is heard, `editor` only what its window looks like.
struct State { logic::Bytes sound, editor; };

using Values = std::vector<std::pair<const logic::Control*, double>>;

// The plug-in of one Sampler Track, for the time of one call: Undo and Redo of the track make another one.
// Its id (CuDeviceId) is not used: Cubase forgets it when the track goes and comes back while the Sampler Control shows it.
class Sampler {
public:
    explicit Sampler(CuTrack track);
    ~Sampler();
    Sampler(const Sampler&) = delete;
    Sampler& operator=(const Sampler&) = delete;
    explicit operator bool() const { return iface_ != nullptr; }

    std::string file() const;              // "": no sound
    bool fileMissing() const;
    enum class Loaded { Yes, Refused, NotTaken };
    Loaded load(const std::u16string& path, State& now);    // waits until the sound is in. Not Yes: the old state has to be written back

    bool has(const logic::Control& c) const;
    logic::Range rangeOf(const logic::Control& c) const;
    double get(const logic::Control& c) const;
    double get(uint32_t param) const;      // normalized
    std::string textOf(const logic::Control& c, double value) const;

    bool read(State& out) const;
    bool write(const State& state) const;  // an empty `editor` leaves the window as it is
    bool kept(logic::Bytes& out) const;    // the state for a mod, see logic::keep
    bool fromKept(const void* data, size_t size, State& out) const;     // false: not of this kind of plug-in. Nothing is written
    uint32_t settleMs() const;             // see logic::settleMs
    // Everything goes through the state. As parameters the values would reach the part that plays with the next stretch of audio, the
    // editor at once, and after a sound was loaded the editor hears of it later: two edits in a row would undo each other.
    bool readEnvelope(logic::Envelope& out) const;
    bool writeEnvelope(const logic::Envelope& e) const;                         // everything else stays
    bool set(const Values& values) const;                                       // the same

private:
    struct Stretch { int32_t frames = 0; double rate = 0; };
    Stretch stretch() const;               // of audio, as Cubase gives them to the plug-in
    uint64_t id() const;
    void resync() const;
    void given(const logic::Bytes& sound) const;
    bool rewrite(const std::function<bool(logic::Bytes& document)>& change) const;
    void* dev_ = nullptr;
    void* component_ = nullptr;
    void* controller_ = nullptr;
    void* iface_ = nullptr;
};

} // namespace cucu::service::sampler
