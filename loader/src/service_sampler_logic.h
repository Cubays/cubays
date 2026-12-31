#pragma once
// Pure part of cubays.exp.sampler: which parameter of the Sampler Track's plug-in a control is, what may be written to it, and the
// amplitude envelope inside of the state the plug-in saves. No Cubase, no Windows calls; exercised by
// loader/selftest/service_sampler_selftest.cpp.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>
#include <cubays/service_sampler.h>
#include "service_arrange_logic.h"

namespace cucu::service::sampler::logic {

using arrange::logic::Verdict;
using arrange::logic::refuse;

using Bytes = std::vector<uint8_t>;

// ------------------------------------------------------------------ controls
struct Control {
    int32_t     control;       // CuSamplerControl
    int32_t     unit;          // CuSamplerUnit
    uint32_t    param;         // the plug-in's
    const char* title;         // and its title there: another one under this number is another parameter
};
constexpr Control kControls[] = {
    { CU_SAMPLER_ROOT_KEY,       CU_SAMPLER_KEY,       2,   "Root Key" },
    { CU_SAMPLER_FIXED_PITCH,    CU_SAMPLER_SWITCH,    9,   "Fixed Pitch" },
    { CU_SAMPLER_OCTAVE,         CU_SAMPLER_OCTAVES,   15,  "Pitch Octave" },
    { CU_SAMPLER_COARSE,         CU_SAMPLER_SEMITONES, 10,  "Pitch Coarse" },
    { CU_SAMPLER_FINE,           CU_SAMPLER_CENTS,     11,  "Pitch Fine" },
    { CU_SAMPLER_START,          CU_SAMPLER_PERCENT,   21,  "Sample Start" },
    { CU_SAMPLER_END,            CU_SAMPLER_PERCENT,   22,  "Sample End" },
    { CU_SAMPLER_PLAY_MODE,      CU_SAMPLER_CHOICE,    20,  "Sample Trigger Mode" },
    { CU_SAMPLER_LOOP_MODE,      CU_SAMPLER_CHOICE,    30,  "Sample Loop Mode" },
    { CU_SAMPLER_LOOP_START,     CU_SAMPLER_PERCENT,   31,  "Sample Loop Start" },
    { CU_SAMPLER_LOOP_END,       CU_SAMPLER_PERCENT,   32,  "Sample Loop End" },
    { CU_SAMPLER_LOOP_CROSSFADE, CU_SAMPLER_PERCENT,   33,  "Sample Loop Crossfade" },
    { CU_SAMPLER_FADE_IN,        CU_SAMPLER_MS,        40,  "Sample Fade In" },
    { CU_SAMPLER_FADE_OUT,       CU_SAMPLER_MS,        42,  "Sample Fade Out" },
    { CU_SAMPLER_GAIN,           CU_SAMPLER_DB,        57,  "Sample Gain" },
    { CU_SAMPLER_VOLUME,         CU_SAMPLER_DB,        80,  "Level" },
    { CU_SAMPLER_PAN,            CU_SAMPLER_PERCENT,   81,  "Pan" },
    { CU_SAMPLER_MONO,           CU_SAMPLER_SWITCH,    5,   "Mono" },
    { CU_SAMPLER_VOICES,         CU_SAMPLER_COUNT,     8,   "Polyphony" },
    { CU_SAMPLER_ENVELOPE_MODE,  CU_SAMPLER_CHOICE,    95,  "Amp Env Mode" },
    { CU_SAMPLER_FILTER_ON,      CU_SAMPLER_SWITCH,    67,  "Filter Bypass" },   // titled the wrong way round: On, and the filter works
    { CU_SAMPLER_FILTER_TYPE,    CU_SAMPLER_CHOICE,    60,  "Filter Type" },
    { CU_SAMPLER_FILTER_SHAPE,   CU_SAMPLER_CHOICE,    61,  "Filter Shape" },
    { CU_SAMPLER_FILTER_CUTOFF,  CU_SAMPLER_HZ,        62,  "Filter Cutoff" },
    { CU_SAMPLER_FILTER_RESO,    CU_SAMPLER_PERCENT,   63,  "Filter Resonance" },
    { CU_SAMPLER_KEY_LOW,        CU_SAMPLER_KEY,       201, "Key Lo" },
    { CU_SAMPLER_KEY_HIGH,       CU_SAMPLER_KEY,       200, "Key High" },
};

inline const Control* controlOf(int32_t control)
{
    for (const Control& c : kControls) if (c.control == control) return &c;
    return nullptr;
}

// Values that come one by one: a half key or a half switch is nothing.
inline bool stepped(int32_t unit)
{
    return unit == CU_SAMPLER_KEY || unit == CU_SAMPLER_SWITCH || unit == CU_SAMPLER_CHOICE || unit == CU_SAMPLER_COUNT || unit == CU_SAMPLER_OCTAVES;
}

struct Range { double min = 0, max = 0; };
inline Verdict checkValue(const Control& c, const Range& range, double value, int item)
{
    if (!std::isfinite(value)) return refuse(CU_ARR_BAD_ARG, item, "%s: not a number", c.title);
    if (value < range.min || value > range.max) return refuse(CU_ARR_OUT_OF_RANGE, item, "%s: %g is not between %g and %g", c.title, value, range.min, range.max);
    if (stepped(c.unit) && value != std::floor(value)) return refuse(CU_ARR_BAD_ARG, item, "%s: %g is not a whole number", c.title, value);
    return {};
}

// The plug-in reckons in 32 bits: 6.999999 is 7.
inline double tidy(double v)
{
    const double r = std::round(v * 1e4) / 1e4;
    return r == 0 ? 0.0 : r;
}

// Whether the plug-in has what it was given; it rounds some values.
inline bool same(const Control& c, double now, double wanted)
{
    return std::fabs(now - wanted) <= (stepped(c.unit) ? 0.01 : std::max(0.01, std::fabs(wanted) * 1e-3));
}

// ------------------------------------------------------------------ the envelope
// A point: what is played from it on for `seconds`, to the next one. The points up to `sustain` run after the note begins, the
// others after it ends.
struct Point { float seconds = 0, level = 0, curve = 0, spare = 0; };
struct Envelope {
    uint32_t           sustain = 0;
    std::vector<Point> points;
};
constexpr size_t kMaxPoints = 1024;

inline bool readEnvelope(const Bytes& blob, Envelope& out)
{
    if (blob.size() < 4 + 2 * sizeof(Point) || (blob.size() - 4) % sizeof(Point)) return false;
    Envelope e;
    e.points.resize((blob.size() - 4) / sizeof(Point));
    if (e.points.size() > kMaxPoints) return false;
    std::memcpy(&e.sustain, blob.data(), 4);
    std::memcpy(e.points.data(), blob.data() + 4, blob.size() - 4);
    for (const Point& p : e.points) if (!(p.seconds >= 0 && p.seconds < 1e6f && p.level >= 0 && p.level <= 1)) return false;
    if (e.sustain >= e.points.size()) return false;
    out = std::move(e);
    return true;
}

inline Bytes writeEnvelope(const Envelope& e)
{
    Bytes blob(4 + e.points.size() * sizeof(Point));
    std::memcpy(blob.data(), &e.sustain, 4);
    std::memcpy(blob.data() + 4, e.points.data(), e.points.size() * sizeof(Point));
    return blob;
}

struct Adsr { double attack = 0, decay = 0, sustain = 1, release = 0; bool exact = true; };

// `exact` false: drawn with more points or bends than four numbers say. Then attack goes up to the loudest point.
inline Adsr adsrOf(const Envelope& e)
{
    Adsr a;
    size_t top = 0;
    for (size_t i = 1; i <= e.sustain; ++i) if (e.points[i].level > e.points[top].level) top = i;
    double before = 0, all = 0;
    for (size_t i = 0; i < e.sustain; ++i) { if (i == top) before = all; all += e.points[i].seconds; }
    if (top == e.sustain) before = all;
    a.attack = tidy(before);
    a.decay = tidy(all - before);
    a.sustain = tidy(e.points[e.sustain].level);
    double after = 0;
    for (size_t i = e.sustain; i + 1 < e.points.size(); ++i) after += e.points[i].seconds;
    a.release = tidy(after);
    a.exact = e.points.size() == 4 && e.sustain == 2 && e.points[0].level == 0 && e.points[1].level == 1 && e.points[3].level == 0 &&
              std::all_of(e.points.begin(), e.points.end(), [](const Point& p) { return p.curve == 0; });
    return a;
}

inline Envelope envelopeOf(const Adsr& a)
{
    const auto f = [](double v) { return static_cast<float>(v); };
    return { 2, { { f(a.attack), 0 }, { f(a.decay), 1 }, { f(a.release), f(a.sustain) }, { 0, 0 } } };
}

inline Verdict checkAdsr(const Adsr& a)
{
    for (double seconds : { a.attack, a.decay, a.release })
        if (!(seconds >= 0 && seconds <= CU_SAMPLER_ENVELOPE_MAX)) return refuse(CU_ARR_OUT_OF_RANGE, -1, "attack, decay and release are from 0 to %g seconds", CU_SAMPLER_ENVELOPE_MAX);
    return a.sustain >= 0 && a.sustain <= 1 ? Verdict{} : refuse(CU_ARR_OUT_OF_RANGE, -1, "sustain is from 0 to 1");
}

// ------------------------------------------------------------------ the state the plug-in saves
// 12 bytes, the length of what follows, and that deflated (zlib): a list of names with values, some of them lists again. Only what
// leads to one value is read; anything that does not look as it did ends the reading.
constexpr size_t kStateHead = 16;
constexpr size_t kMaxDocument = 64u << 20;

inline uint32_t number(const Bytes& b, size_t at) { uint32_t v = 0; std::memcpy(&v, b.data() + at, 4); return v; }

// The deflated part of a state; false: it is no such state.
inline bool deflatedPart(const Bytes& state, size_t& at, size_t& length)
{
    if (state.size() <= kStateHead || number(state, kStateHead - 4) != state.size() - kStateHead) return false;
    at = kStateHead;
    length = state.size() - kStateHead;
    return true;
}

inline Bytes stateWith(const Bytes& state, const Bytes& deflated)
{
    Bytes out(state.begin(), state.begin() + kStateHead);
    const uint32_t length = static_cast<uint32_t>(deflated.size());
    std::memcpy(out.data() + kStateHead - 4, &length, 4);
    out.insert(out.end(), deflated.begin(), deflated.end());
    return out;
}

// What a mod gets for a whole state: a mark, which plug-in it is of (16 bytes), and the state. The first 12 bytes of a state are the
// same in every one of the same version of the plug-in.
constexpr uint8_t kKeptMark[] = { 'C', 'u', 'S', 'm', 1, 0, 0, 0 };
constexpr size_t kKeptHead = sizeof kKeptMark + 16;

inline Bytes keep(const uint8_t (&plugin)[16], const Bytes& state)
{
    Bytes out(kKeptMark, kKeptMark + sizeof kKeptMark);
    out.insert(out.end(), plugin, plugin + 16);
    out.insert(out.end(), state.begin(), state.end());
    return out;
}

// The state in it, if a plug-in of this kind that has the state `now` takes it.
inline bool kept(const uint8_t* data, size_t size, const uint8_t (&plugin)[16], const Bytes& now, Bytes& state)
{
    size_t at = 0, length = 0;
    if (!data || size <= kKeptHead + kStateHead || size > kMaxDocument || now.size() <= kStateHead) return false;
    if (std::memcmp(data, kKeptMark, sizeof kKeptMark) != 0 || std::memcmp(data + sizeof kKeptMark, plugin, 16) != 0) return false;
    state.assign(data + kKeptHead, data + size);
    return deflatedPart(state, at, length) && std::memcmp(state.data(), now.data(), kStateHead - 4) == 0;
}

// One stretch of audio of `frames`, as the plug-in was given the last one: 0 when that is not known.
inline double stretchMs(int32_t frames, double rate) { return frames > 0 && rate >= 8000 && rate <= 1e6 ? 1000.0 * frames / rate : 0; }

// How long the part that plays may need to take a new state in: two stretches, and never less than 100 ms.
inline uint32_t settleMs(int32_t frames, double rate) { return static_cast<uint32_t>(std::ceil(std::clamp(2 * stretchMs(frames, rate), 100.0, 1000.0))); }

// Between two looks at a state on its way: more than one stretch, so that two looks never fall into the same one.
inline uint32_t lookMs(int32_t frames, double rate) { return static_cast<uint32_t>(std::ceil(std::clamp(stretchMs(frames, rate), 5.0, 1000.0))) + 2; }
// How long to look. Mostly it is in after two or three looks. When it is not, Cubase has paused its audio, as it does for a moment after a
// track was made or deleted, and it seems to go on only when the UI thread is free: seen 6 times in 55, the pause was as long as the wait.
inline uint32_t giveUpMs(int32_t frames, double rate) { return std::clamp(8 * lookMs(frames, rate), 400u, 2000u); }

// Where the bytes of the value `name` in the list `list` are.
struct Place { size_t length = 0, at = 0, size = 0; bool text = false; };       // the number in front of them, and they

class Document {
public:
    explicit Document(const Bytes& bytes) : b_(bytes) {}
    bool find(std::string_view list, std::string_view name, Place& out)
    {
        std::string root;
        uint32_t count = 0;
        uint16_t type = 0, sub = 0;
        if (!take(count) || count != 1 || !text(root) || !half(type) || type != kObject || !half(sub) || sub != kList || !take(count)) return false;
        return walk(count, "", list, name, out, 0);
    }

private:
    // What a value is: an object says in a second number which.
    static constexpr uint16_t kInteger = 1, kObject = 2, kReal = 4, kText = 8, kList = 6, kBlob = 7;
    static constexpr int kMaxDepth = 8;
    bool has(size_t n) const { return at_ <= b_.size() && n <= b_.size() - at_; }
    bool take(uint32_t& v) { if (!has(4)) return false; v = number(b_, at_); at_ += 4; return true; }
    bool half(uint16_t& v) { if (!has(2)) return false; std::memcpy(&v, b_.data() + at_, 2); at_ += 2; return true; }
    bool text(std::string& out)
    {
        uint32_t n = 0;
        if (!take(n) || n == 0 || !has(n)) return false;
        out.assign(reinterpret_cast<const char*>(b_.data() + at_), n - 1);
        at_ += n;
        return true;
    }
    // True: found. False with stopped_: something in it is not what it was.
    bool walk(uint32_t count, std::string_view in, std::string_view list, std::string_view name, Place& out, int depth)
    {
        if (depth > kMaxDepth) return stop();
        for (uint32_t i = 0; i < count; ++i) {
            std::string key;
            uint16_t type = 0, sub = 0;
            uint32_t n = 0;
            if (!text(key) || !half(type) || (type == kObject && !half(sub))) return stop();
            if (type == kObject && sub == kList) {
                if (!take(n)) return stop();
                if (walk(n, key, list, name, out, depth + 1)) return true;
                if (stopped_) return false;
            } else if (type == kText || (type == kObject && sub == kBlob)) {
                const size_t front = at_;
                if (!take(n) || !has(n)) return stop();
                if (in == list && key == name) { out = { front, at_, n, type == kText }; return true; }
                at_ += n;
            } else if (type == kInteger || type == kReal) {
                if (!has(8)) return stop();
                at_ += 8;
            } else {
                return stop();
            }
        }
        return false;
    }
    bool stop() { stopped_ = true; return false; }
    const Bytes& b_;
    size_t at_ = 0;
    bool   stopped_ = false;
};

constexpr const char* kParams = "params";
constexpr const char* kAmpPoints = "3F2";          // "Amp Env Points", its number in hexadecimal digits

constexpr const char* kPath = "3E8";               // the sound's file, UTF-16
constexpr const char* kEnd = "16";                 // "Sample End", percent as a text

inline bool pathIn(const Bytes& document, std::u16string& path)
{
    Place p;
    if (!Document(document).find(kParams, kPath, p) || p.text) return false;
    path.assign(p.size / 2, u'\0');
    if (!path.empty()) std::memcpy(path.data(), document.data() + p.at, path.size() * 2);
    path.resize(std::min(path.find(u'\0'), path.size()));
    return true;
}

// A sound on its way into the part that plays. It says its state while it still takes the sound in: the path can be the new one and the
// rest not yet, the end of the sound for one is 0. So it is in when the path and the end are right and two looks, one stretch of audio
// apart (lookMs), are the same. The end is 100 % also with "Lock Parameter Settings" on, which keeps other values (seen).
class Arrival {
public:
    // `path` as the plug-in itself says it after the load, not the text it was given: it writes "/" as "\", and may change more.
    explicit Arrival(std::u16string path) : path_(std::move(path)) {}
    bool look(const Bytes& document)
    {
        std::u16string path;
        Place end;
        const bool right = pathIn(document, path) && !path.empty() && path == path_ && Document(document).find(kParams, kEnd, end) && end.text &&
                           std::string_view(reinterpret_cast<const char*>(document.data() + end.at), end.size) == std::string_view("100", 4);
        const bool again = right && document == last_;
        last_ = right ? document : Bytes();
        return again;
    }
private:
    const std::u16string path_;
    Bytes last_;
};

// The states given to plug-ins a moment ago. Each stands for the plug-in's own answer, which can be half the old state until it has
// taken the new one in. `plugin` is only compared; `id` tells a plug-in that was made at the place of one that has gone from it.
class Given {
public:
    void put(const void* plugin, uint64_t id, uint64_t now, uint32_t ms, Bytes state)
    {
        std::erase_if(all_, [&](const One& o) { return o.plugin == plugin || o.until <= now; });
        all_.push_back({ plugin, id, now + ms, std::move(state) });
    }
    const Bytes* find(const void* plugin, uint64_t id, uint64_t now)
    {
        std::erase_if(all_, [&](const One& o) { return o.until <= now || (o.plugin == plugin && o.id != id); });
        const auto o = std::find_if(all_.begin(), all_.end(), [&](const One& x) { return x.plugin == plugin; });
        return o == all_.end() ? nullptr : &o->state;
    }
    size_t size() const { return all_.size(); }
private:
    struct One { const void* plugin; uint64_t id, until; Bytes state; };
    std::vector<One> all_;
};

inline void putAt(Bytes& document, const Place& p, const Bytes& value)
{
    const uint32_t n = static_cast<uint32_t>(value.size());
    std::memcpy(document.data() + p.length, &n, 4);
    document.erase(document.begin() + p.at, document.begin() + p.at + p.size);
    document.insert(document.begin() + p.at, value.begin(), value.end());
}

inline bool envelopeIn(const Bytes& document, Bytes& blob)
{
    Place p;
    if (!Document(document).find(kParams, kAmpPoints, p) || p.text) return false;
    blob.assign(document.begin() + p.at, document.begin() + p.at + p.size);
    return true;
}

inline bool putEnvelope(Bytes& document, const Bytes& blob)
{
    Place p;
    if (!Document(document).find(kParams, kAmpPoints, p) || p.text) return false;
    putAt(document, p, blob);
    return true;
}

// A control is there as a text: a number with 6 digits, or for the ones that go in steps what Cubase shows (`shown`), and behind the
// NUL a mark that it is UTF-8.
inline bool putControl(Bytes& document, const Control& c, double value, const std::string& shown)
{
    constexpr uint8_t kMark[] = { 0, 0xEF, 0xBB, 0xBF };   // cubase-number-ok: a NUL and the UTF-8 byte order mark
    char name[12], digits[32];
    std::snprintf(name, sizeof name, "%X", c.param);
    std::snprintf(digits, sizeof digits, "%g", value);
    Place p;
    if (!Document(document).find(kParams, name, p) || !p.text) return false;
    const bool marked = p.size >= sizeof kMark && std::equal(kMark, kMark + sizeof kMark, document.begin() + p.at + p.size - sizeof kMark);
    if (marked && shown.empty()) return false;
    const std::string text = marked ? shown : digits;
    Bytes bytes(text.begin(), text.end());
    bytes.insert(bytes.end(), kMark, kMark + (marked ? sizeof kMark : 1));
    putAt(document, p, bytes);
    return true;
}

} // namespace cucu::service::sampler::logic
