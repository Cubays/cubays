#pragma once
// Pure offline-testable logic of core service "cubays.exp.mixer" (service_mixer.cpp, service_mixer_values.cpp): units,
// ranges, text both ways, the solo facts, whether automation lets a value stay, and the checks and the order of one
// `set`. No Cubase or Windows calls; exercised by loader/selftest/service_mixer_selftest.cpp.
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <cubays/service_mixer.h>

namespace cucu::service::mixer::logic {

// The sizes the structs had in 1.3.0, their first version.
inline constexpr size_t kChannelInfoV1 = 24;
inline constexpr size_t kValueV1       = 80;
inline constexpr size_t kEditV1        = 40;
inline constexpr size_t kResultV1      = 40;
inline constexpr size_t kAutomationV1  = 24;
inline constexpr size_t kSoloStateV1   = 32;
static_assert(sizeof(CuMixChannelInfo) >= kChannelInfoV1, "CuMixChannelInfo shrank");
static_assert(sizeof(CuMixValue) >= kValueV1, "CuMixValue shrank");
static_assert(sizeof(CuMixEdit) >= kEditV1, "CuMixEdit shrank");
static_assert(sizeof(CuMixResult) >= kResultV1, "CuMixResult shrank");
static_assert(sizeof(CuMixAutomation) >= kAutomationV1, "CuMixAutomation shrank");
static_assert(sizeof(CuMixSoloState) >= kSoloStateV1, "CuMixSoloState shrank");

inline constexpr uint32_t kAllValues = CU_MIX_VOLUME | CU_MIX_PAN | CU_MIX_MUTE | CU_MIX_SOLO;
inline constexpr uint32_t kOrder[] = { CU_MIX_VOLUME, CU_MIX_PAN, CU_MIX_MUTE, CU_MIX_SOLO };

inline bool oneValue(uint32_t which) { return which && !(which & (which - 1)) && !(which & ~kAllValues); }

// How one value of one channel is counted.
enum class Scale { Db, Pan, MidiVolume, MidiPan, Switch };

inline Scale scaleOf(uint32_t which, bool midi)
{
    if (which == CU_MIX_VOLUME) return midi ? Scale::MidiVolume : Scale::Db;
    if (which == CU_MIX_PAN) return midi ? Scale::MidiPan : Scale::Pan;
    return Scale::Switch;
}

inline int32_t unitOf(Scale s)
{
    return s == Scale::Db ? CU_MIX_UNIT_DB : s == Scale::Pan ? CU_MIX_UNIT_PAN
         : s == Scale::Switch ? CU_MIX_UNIT_SWITCH : CU_MIX_UNIT_MIDI;
}

// The quietest level that is not silence: Cubase shows -oo for a gain below 0.000001.
inline constexpr double kQuietestDb = -120.0;
// Below -90 dB the fader law is up to this far off, and just under -90 there are levels no position of the fader has.
inline constexpr double kLawOffDb = 0.03;
// The level to write for `db` below -90 when the law makes `lawDb` of it; -120 stays on this side of silence.
inline double aimAt(double db, double lawDb)
{
    const double aim = db + (db - lawDb);
    return aim < kQuietestDb + 0.001 ? kQuietestDb + 0.001 : aim;
}

struct Range { double min, max; };
// `maxDb`: the top of this fader (Preferences).
inline Range rangeOf(Scale s, double maxDb)
{
    switch (s) {
    case Scale::Db:         return { CU_MIX_SILENCE_DB, maxDb };
    case Scale::Pan:        return { -100, 100 };
    case Scale::MidiVolume: return { -1, 127 };
    case Scale::MidiPan:    return { -64, 63 };
    default:                return { 0, 1 };
    }
}

inline bool whole(double v) { return v == std::floor(v); }

inline bool settable(Scale s, double v, double maxDb)
{
    if (!std::isfinite(v)) return false;
    const Range r = rangeOf(s, maxDb);
    if (v < r.min || v > r.max) return false;
    if (s == Scale::Db) return v == CU_MIX_SILENCE_DB || v >= kQuietestDb;
    return s == Scale::Pan || whole(v);
}

inline bool isOff(Scale s, double v) { return (s == Scale::MidiVolume && v == -1) || (s == Scale::MidiPan && v == -64); }

// ---- numbers as they are read: 0.0001 dB, 0.01 pan ----
inline double roundTo(double v, double perUnit)
{
    const double r = std::round(v * perUnit) / perUnit;
    return r == 0 ? 0 : r;   // no -0
}
inline double dbOfGain(double gain) { return gain < 1e-6 ? CU_MIX_SILENCE_DB : roundTo(20.0 * std::log10(gain), 10000); }
inline double gainOfDb(double db) { return db <= CU_MIX_SILENCE_DB ? 0.0 : std::pow(10.0, db / 20.0); }
// The top of a fader is given rounded down, so that it is a value the fader takes.
inline double topDb(double db) { return std::floor(db * 10000) / 10000; }
inline double panOfNorm(double n) { return roundTo((n - 0.5) * 200.0, 100); }
inline double normOfPan(double pan) { return 0.5 + pan / 200.0; }
inline double normOfWhole(Scale s, double v) { const Range r = rangeOf(s, 0); return (v - r.min) / (r.max - r.min); }
inline double wholeOfNorm(Scale s, double n) { const Range r = rangeOf(s, 0); return std::round(r.min + n * (r.max - r.min)); }

// A value reads as asked for: within what a read is rounded to (plus the float Cubase keeps it in).
inline bool same(Scale s, double asked, double read)
{
    if (s == Scale::Db && (asked == CU_MIX_SILENCE_DB || read == CU_MIX_SILENCE_DB)) return asked == read;
    const double tol = s == Scale::Db ? (asked < -90 ? kLawOffDb : 0.0002) : s == Scale::Pan ? 0.0101 : 0;
    return std::fabs(asked - read) <= tol;
}

// ---- text ----
inline std::string format(Scale s, double v)
{
    char b[32];
    switch (s) {
    case Scale::Db:
        if (gainOfDb(v) < 1e-6) return "-oo";
        std::snprintf(b, sizeof b, v < -10 ? "%.1f" : "%.2f", v);   // one digit less below -10, as Cubase
        return b;
    case Scale::Pan: {
        const int n = (int)std::lround(std::fabs(v));
        if (n == 0) return "C";
        if (n >= 100) return v < 0 ? "L" : "R";
        std::snprintf(b, sizeof b, "%c%d", v < 0 ? 'L' : 'R', n);
        return b;
    }
    case Scale::Switch: return v != 0 ? "On" : "Off";
    default:
        if (isOff(s, v)) return "Off";
        std::snprintf(b, sizeof b, "%d", (int)v);
        return b;
    }
}

// Digits with at most one decimal point or comma, a sign before them when `sign`; the whole text. No exponent, no hex.
inline bool parseNumber(const std::string& t, bool sign, double& out)
{
    size_t i = 0;
    bool neg = false;
    if (sign && i < t.size() && (t[i] == '-' || t[i] == '+')) neg = t[i++] == '-';
    double v = 0, unit = 0.1;
    int digits = 0;
    bool point = false;
    for (; i < t.size(); ++i) {
        const char c = t[i];
        if (c >= '0' && c <= '9') {
            if (++digits > 15) return false;
            if (point) { v += (c - '0') * unit; unit /= 10; }
            else v = v * 10 + (c - '0');
        } else if ((c == '.' || c == ',') && !point) {
            point = true;
        } else {
            return false;
        }
    }
    if (!digits) return false;
    v = roundTo(v, 1e6);   // the sum of tenths is not the nearest double
    out = neg && v != 0 ? -v : v;
    return true;
}

// What a person types, lower case and without the spaces around and before a unit; false: not such a value. The range
// is not checked here.
inline bool parse(Scale s, const char* text, double& out)
{
    std::string t;
    for (const char* p = text; *p; ++p) {
        if (t.size() > 40) return false;
        t += *p >= 'A' && *p <= 'Z' ? (char)(*p + 32) : *p == '\t' ? ' ' : *p;
    }
    auto trim = [&t] {
        while (!t.empty() && t.back() == ' ') t.pop_back();
        t.erase(0, t.find_first_not_of(' ') == std::string::npos ? t.size() : t.find_first_not_of(' '));
    };
    trim();
    for (size_t at; (at = t.find("\xE2\x88\x92")) != std::string::npos;) t.replace(at, 3, "-");   // the minus sign U+2212
    if (t.empty()) return false;
    switch (s) {
    case Scale::Db:
        if (t.size() > 2 && t.compare(t.size() - 2, 2, "db") == 0) { t.resize(t.size() - 2); trim(); }
        if (t == "-oo" || t == "-inf" || t == "-\xE2\x88\x9E") { out = CU_MIX_SILENCE_DB; return true; }
        return parseNumber(t, true, out);
    case Scale::Pan: {
        if (t == "c") { out = 0; return true; }
        if (t[0] != 'l' && t[0] != 'r') return parseNumber(t, true, out);
        const bool left = t[0] == 'l';
        t.erase(0, 1);
        trim();
        double v = 100;   // "L" alone is what Cubase shows for hard left
        if (!t.empty() && !parseNumber(t, false, v)) return false;
        out = left && v != 0 ? -v : v;
        return true;
    }
    case Scale::Switch:
        if (t == "on" || t == "1") { out = 1; return true; }
        if (t == "off" || t == "0") { out = 0; return true; }
        return false;
    default:
        if (t == "off") { out = rangeOf(s, 0).min; return true; }
        return parseNumber(t, true, out);
    }
}

// ---- mute and solo ----
// The flags Cubase keeps per channel (PSoloHandler): kMuted is the mute that counts now, kOwn the one kept aside while
// something is soloed.
struct SoloBits { bool soloed, muted, own, defeated; };

// `exempt`: Cubase keeps this channel out of solo altogether (it is heard through, or a VCA fader). `mutesOthers`: its
// mute is written on to other channels, where a solo does set the mute aside.
inline CuMixSoloState soloFacts(int soloedChannels, SoloBits b, bool exempt, bool mutesOthers = false)
{
    CuMixSoloState s{};
    const bool active = soloedChannels > 0;
    const bool aside = active && !exempt && !b.defeated;   // the solo writes this channel's mute; its own is kept aside
    s.soloedChannels = soloedChannels;
    s.soloed = b.soloed;
    s.mutedNow = b.muted;
    s.ownMute = aside ? b.own : b.muted;
    s.mutedBySolo = s.mutedNow && !s.ownMute;
    s.soloDefeated = b.defeated || exempt;
    s.muteSettable = !aside && !(active && mutesOthers);
    return s;
}

// ---- automation ----
// `points` -1: the lane could not be read.
inline int32_t holds(bool readEnabled, int32_t points) { return !readEnabled ? 1 : points < 0 ? -1 : points == 0 ? 1 : 0; }

// ---- one set ----
// What `set` finds before it writes anything.
struct Facts {
    bool           midi = false;
    uint32_t       has = 0;               // the values this channel has
    double         maxDb = 0;
    uint32_t       busy = 0;              // values the user holds right now
    uint32_t       leads = 0;             // values that take channels along even with CU_MIX_ONLY_THIS
    bool           otherPanner = false;   // its panner has more than one handle
    bool           linkHeld = false;      // a control with linked channels is being held, on any channel
    CuMixSoloState solo{};
};

inline int missing(uint32_t which, bool otherPanner)
{
    return which == CU_MIX_PAN && otherPanner ? CU_MIX_OTHER_PANNER : CU_MIX_NO_VALUE;
}

inline double asked(const CuMixEdit& e, uint32_t which)
{
    return which == CU_MIX_VOLUME ? e.volume : which == CU_MIX_PAN ? e.pan : which == CU_MIX_MUTE ? e.mute : e.solo;
}

// This channel's solo ends in the same call, and with it maybe the last one: whether a mute can be set then is only known
// after it (muteStep).
inline bool endsSolo(const CuMixEdit& e, const CuMixSoloState& s) { return (e.which & CU_MIX_SOLO) && !e.solo && s.soloed; }

// The mute of a `set`, looked at right before it would be written: never while a solo is on, where it would be lost, or
// solo the channel.
inline bool muteStep(int32_t mute, const CuMixSoloState& now) { return now.muteSettable && now.ownMute != mute; }

// CU_MIX_OK, or the status that refuses the whole call and the value it is for (0: the call itself is wrong).
inline int check(const CuMixEdit& e, const Facts& f, uint32_t& refused)
{
    refused = 0;
    if (!e.which || (e.which & ~kAllValues) || (e.flags & ~(uint32_t)CU_MIX_ONLY_THIS)) return CU_MIX_BAD_ARG;
    for (uint32_t w : kOrder) {
        if (!(e.which & w)) continue;
        refused = w;
        if (!(f.has & w)) return missing(w, f.otherPanner);
        if (!settable(scaleOf(w, f.midi), asked(e, w), f.maxDb)) return CU_MIX_OUT_OF_RANGE;
        if (f.busy & w) return CU_MIX_BUSY;
        if ((e.flags & CU_MIX_ONLY_THIS) && (f.leads & w)) return CU_MIX_LINKED;
        if (w == CU_MIX_MUTE && !f.solo.muteSettable && !endsSolo(e, f.solo) &&
            !(f.solo.mutedNow == e.mute && f.solo.ownMute == e.mute))
            return CU_MIX_SOLO_ACTIVE;
    }
    refused = 0;
    // Suspending the links would make Cubase forget the linked values of a control that is held: they would never be let go.
    return (e.flags & CU_MIX_ONLY_THIS) && f.linkHeld ? CU_MIX_BUSY : CU_MIX_OK;
}

// The order of the writes: a solo that ends goes first (the mute after it is then the owner's own), one that begins last.
struct Plan { uint32_t step[4]; int count = 0; };
inline Plan plan(const CuMixEdit& e)
{
    Plan p{};
    if ((e.which & CU_MIX_SOLO) && !e.solo) p.step[p.count++] = CU_MIX_SOLO;
    for (uint32_t w : { (uint32_t)CU_MIX_VOLUME, (uint32_t)CU_MIX_PAN, (uint32_t)CU_MIX_MUTE })
        if (e.which & w) p.step[p.count++] = w;
    if ((e.which & CU_MIX_SOLO) && e.solo) p.step[p.count++] = CU_MIX_SOLO;
    return p;
}

// ---- which project an id was given for ----
class Origins {
public:
    void note(uint64_t id, const void* project)
    {
        if (seen_.size() >= kMax) seen_.clear();   // only CU_MIX_OTHER_PROJECT is lost: such an id answers CU_MIX_GONE
        seen_[id] = project;
    }
    // The answer for an id that is not a channel of `active` (null: no project).
    int missing(uint64_t id, const void* active) const
    {
        auto it = seen_.find(id);
        return it != seen_.end() && it->second != active ? CU_MIX_OTHER_PROJECT : CU_MIX_GONE;
    }
    size_t size() const { return seen_.size(); }
    static constexpr size_t kMax = 4096;

private:
    std::map<uint64_t, const void*> seen_;
};

} // namespace cucu::service::mixer::logic
