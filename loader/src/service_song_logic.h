#pragma once
// Pure part of the core service cubays.exp.song: the limits of tempo and time signature, the requests to Cubase's project
// plug-in and their answers (JSON), which solo buttons a render of chosen tracks presses, and the one work that runs. No
// Cubase, no Windows calls; exercised by loader/selftest/service_song_selftest.cpp.
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cwchar>
#include <functional>
#include <string>
#include <string_view>
#include <string_view>
#include <utility>
#include <vector>
#include <cubays/service_song.h>
#include "json.h"
#include "tracks_logic.h"

namespace cucu::service::song {

inline bool tempoOk(double bpm) { return bpm >= 30 && bpm <= 300; }                      // false for NaN too
inline bool signatureOk(int num, int den)
{
    return num >= 1 && num <= 32 && den >= 1 && den <= 32 && (den & (den - 1)) == 0;
}
inline bool rangeOk(double start, double end, double projectEnd) { return start >= 0 && end > start && end <= projectEnd; }
// The locators as Cubase has them: the user can turn them round or put both on one position.
inline bool locatorsOk(double left, double right, double projectEnd)
{
    return left >= 0 && left <= projectEnd && right >= 0 && right <= projectEnd;
}

// ------------------------------------------------------------------ what was found in Cubase
// What only setTempo and setSignature need. Without it they answer CU_SONG_FAILED and everything else goes on.
struct Writing {
    std::string missing = "not looked for yet";    // empty: all is there
    int status() const { return missing.empty() ? CU_SONG_OK : CU_SONG_FAILED; }
};
// `needed(why)`: what the whole service needs; false: there is no service. `forWriting(why)`: the rest.
template <class Needed, class ForWriting> bool resolveParts(Needed&& needed, ForWriting&& forWriting, std::string& why, Writing& writing)
{
    if (!needed(why)) return false;
    std::string missing;
    if (forWriting(missing)) writing.missing.clear();
    else writing.missing = missing.empty() ? "unknown reason" : missing;
    return true;
}

// Whether a file lies in a folder, at any depth; both absolute and without "..". Upper and lower case are the same.
inline bool liesIn(const std::wstring& file, std::wstring folder)
{
    while (!folder.empty() && folder.back() == L'\\') folder.pop_back();
    return !folder.empty() && file.size() > folder.size() + 1 && file[folder.size()] == L'\\' &&
           _wcsnicmp(file.c_str(), folder.c_str(), folder.size()) == 0;
}

// ------------------------------------------------------------------ requests
inline std::string number(double v)
{
    // Never with an exponent, seconds to a thousandth of a sample, and a dot whatever the C locale is: a plug-in may change it.
    char b[40];
    return std::string(b, std::to_chars(b, b + sizeof b, v, std::chars_format::fixed, 12).ptr);
}

// Every request names the version of the format, a date; without one Cubase answers with no text at all that it failed.
inline std::string requestHead(const char* command)
{
    return std::string("{\"command\":\"") + command + "\",\"payload_version\":\"2026.10.01\",";
}
inline std::string renderRequest(double start, double seconds)
{
    return requestHead("ExportMix") + "\"file_type\":\"WAV\",\"range\":{\"mode\":\"Seconds\",\"start_time\":" + number(start) +
           ",\"duration\":" + number(seconds) + "}}";
}
// "Success" says that Cubase came to the end of it, not that it worked: also a render the user cancelled answers it.
struct Answer { bool success = false; std::string file; };
inline Answer readAnswer(const std::string& text)
{
    json::Value v;
    std::string err;
    if (!json::parse(text, v, err) || v.kind != json::Value::Obj) return {};
    return { v["response_status"].str() == "Success", v["file_path"].str() };
}

// Hands the answer to a request on through `post`, once. When it goes and there was none, whoever waits hears that it failed.
class Reply {
public:
    using Done = std::function<void(bool ok, const std::string& text)>;
    using Post = void (*)(std::function<void()>);
    Reply(Done done, Post post) : done_(std::move(done)), post_(post) {}
    Reply(const Reply&) = delete;
    ~Reply() { give(false, {}); }
    explicit operator bool() const { return static_cast<bool>(done_); }      // none was given yet
    void give(bool ok, std::string text)
    {
        if (done_) post_([done = std::exchange(done_, nullptr), ok, text = std::move(text)] { done(ok, text); });
    }
    void cancel() { done_ = nullptr; }                                      // nobody waits
private:
    Done done_;
    const Post post_;
};

// Whether a request is lost: Cubase drops the render it has begun when another project becomes active, and neither answers
// nor lets go of whoever waits. It is only said once Cubase has been free for a while: a project that opens takes its time.
class Lost {
public:
    static constexpr uint64_t kFreeMs = 3000;
    bool operator()(bool sameProject, bool free, uint64_t now)
    {
        if (sameProject || !free) since_ = 0;
        else if (!since_) since_ = now;
        return since_ && now - since_ >= kFreeMs;
    }
private:
    uint64_t since_ = 0;
};

// Cubase works requests off one after the other and never comes to the end of one it has dropped, so the next would wait for
// ever. Only an answer to the dropped one, however late, says that it goes on.
class Queue {
public:
    void dropped() { stuck_ = true; }
    void answered() { stuck_ = false; }
    int  status() const { return stuck_ ? CU_SONG_NEEDS_RESTART : CU_SONG_OK; }
private:
    bool stuck_ = false;
};

// ------------------------------------------------------------------ the moment of a request (service_song_quiet.cpp)
// A button, key, pen or finger that goes down, by message number (winuser.h). Never one that goes up: what went down before must
// be let go.
inline bool isPress(uint32_t message)
{
    switch (message) {
    case 0x0201: case 0x0203: case 0x0204: case 0x0206: case 0x0207: case 0x0209: case 0x020B: case 0x020D:   // mouse buttons, second click
    case 0x00A1: case 0x00A3: case 0x00A4: case 0x00A6: case 0x00A7: case 0x00A9: case 0x00AB: case 0x00AD:   // on a title bar or border
    case 0x0100: case 0x0104:                                            // WM_KEYDOWN, WM_SYSKEYDOWN
    case 0x0242: case 0x0246: return true;                               // WM_NCPOINTERDOWN, WM_POINTERDOWN
    default: return false;
    }
}

// Whether a key goes to Cubase itself, where it can be a shortcut. `classes`: of the window with the focus and of what it lies in,
// from the inside out. Not one in a text field, a window of a mod or of a plug-in: that is typing.
inline bool keyForCubase(const std::vector<std::wstring>& classes)
{
    const auto from = [](const std::wstring& name, std::wstring_view start) { return name.compare(0, start.size(), start) == 0; };
    if (classes.empty() || !(from(classes[0], L"Steinberg") || from(classes[0], L"SMTG"))) return false;
    return std::none_of(classes.begin(), classes.end(), [&](const std::wstring& name) { return from(name, L"Cubays"); });
}

// Presses are dropped while `on`. It ends by itself, also when nobody ends it.
class Pause {
public:
    static constexpr uint64_t kMaxMs = 2000;
    void begin(uint64_t now) { until_ = now + kMaxMs; }
    void end() { until_ = 0; }
    bool on(uint64_t now) const { return now < until_; }
private:
    uint64_t until_ = 0;
};

// The way to a request: wait until the user has nothing in hand, pause the input, and leave Cubase the time to come out with a
// project switch that was clicked just before (it begins one a moment after the click).
class Approach {
public:
    enum Step { Wait, Hold, Go, Busy };
    static constexpr uint64_t kHandMs = 2000, kQuietMs = 300;
    explicit Approach(uint64_t now) : limit_(now + kHandMs) {}
    Step step(bool inHand, uint64_t now)
    {
        if (go_) return now >= go_ ? Go : Wait;
        if (inHand) return now >= limit_ ? Busy : Wait;
        go_ = now + kQuietMs;
        return Hold;
    }
private:
    const uint64_t limit_;
    uint64_t go_ = 0;
};

// What became of a render. `same`: its project is still the active one. Cubase renders the project that is active when it
// comes to the request, so after a switch the file may be of the wrong one. `there`: the file the answer names exists.
inline int renderStatus(bool same, bool answered, const Answer& answer, bool there)
{
    if (!same) return CU_SONG_PROJECT_CHANGED;
    if (!answered || !answer.success || answer.file.empty()) return CU_SONG_FAILED;
    return there ? CU_SONG_OK : CU_SONG_NOT_RENDERED;
}

// ------------------------------------------------------------------ solo
// A channel as it was before the render. `wanted`: named, and not muted by the user.
struct SoloWas { bool on = false; bool wanted = false; };
struct SoloStep { size_t channel; bool on; };
// Every solo goes off before the wanted ones come on: a channel that follows a soloed one (the FX it sends to) shows it at
// once, and would be switched off for good when the wanted one was on already. A step is taken only when the button is not
// there yet.
inline std::vector<SoloStep> soloForRender(const std::vector<SoloWas>& was)
{
    std::vector<SoloStep> steps;
    for (size_t i = 0; i < was.size(); ++i) steps.push_back({ i, false });
    for (size_t i = 0; i < was.size(); ++i) if (was[i].wanted) steps.push_back({ i, true });
    return steps;
}
// Back: the ones that were pressed for the render first, and what followed them goes with them; then the rest as it was.
inline std::vector<SoloStep> soloBack(const std::vector<SoloWas>& was)
{
    std::vector<SoloStep> steps;
    for (size_t i = 0; i < was.size(); ++i) if (was[i].wanted) steps.push_back({ i, was[i].on });
    for (size_t i = 0; i < was.size(); ++i) if (!was[i].wanted) steps.push_back({ i, was[i].on });
    return steps;
}

// A track of the project while the solos of a render are on.
struct TrackNow { CuTrack handle = nullptr; tracks::Kind kind = tracks::Kind::Other; bool solo = false; };
// The ones that are heard although nobody named them. What a named track feeds (groups, FX) belongs to its sound.
inline std::vector<CuTrack> othersHeard(const std::vector<TrackNow>& all, const std::vector<CuTrack>& named)
{
    std::vector<CuTrack> others;
    for (const TrackNow& t : all) {
        const bool source = t.kind == tracks::Kind::Audio || t.kind == tracks::Kind::Instrument || t.kind == tracks::Kind::Sampler || t.kind == tracks::Kind::Drum;
        if (t.solo && source && std::find(named.begin(), named.end(), t.handle) == named.end()) others.push_back(t.handle);
    }
    return others;
}

// ------------------------------------------------------------------ the work that runs
struct Work {
    uint32_t     id = 0;                  // 0: none runs
    std::string  mod;
    void*        module = nullptr;        // of the build of the mod that asked
    CuSongDoneFn done = nullptr;          // null: nobody waits for it any more
    void*        ctx = nullptr;
};
// `mod` is unloaded. Its work goes on to the end and is cleaned up, but the callback may lie in a DLL that is gone by then;
// a new build of the mod at the same address looks like the old one, so it has to be dropped here.
inline void forgetCallback(Work& work, const std::string& mod)
{
    if (work.mod != mod) return;
    work.done = nullptr;
    work.ctx = nullptr;
}

} // namespace cucu::service::song
