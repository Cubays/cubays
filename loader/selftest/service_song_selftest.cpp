// Offline selftest for core service "cubays.exp.song" v1 pure logic (service_song_logic.h, service_song_audiofile.h): the
// limits of tempo and signature, the requests as JSON and their answers, the solo buttons around a render, whose callback
// a work has, WAV and AIFF headers, where a rendered file goes. No Cubase.
#include <clocale>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <string>
#include <vector>
#include "service_song_audiofile.h"
#include "service_checks.h"
#include "service_song_logic.h"
#include "service_song_place.h"

using namespace cucu::service::song;
namespace json = cucu::json;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

namespace {

void testLimits()
{
    const double nan = std::numeric_limits<double>::quiet_NaN();
    CHECK(tempoOk(30) && tempoOk(174.5) && tempoOk(300) && !tempoOk(29.9) && !tempoOk(300.1) && !tempoOk(nan));
    CHECK(signatureOk(4, 4) && signatureOk(7, 8) && signatureOk(32, 32) && signatureOk(1, 1));
    CHECK(!signatureOk(0, 4) && !signatureOk(33, 4) && !signatureOk(4, 0) && !signatureOk(4, 3) && !signatureOk(4, 64) && !signatureOk(4, -4));
    CHECK(rangeOk(0, 4, 100) && rangeOk(96, 100, 100) && !rangeOk(4, 4, 100) && !rangeOk(-1, 4, 100) && !rangeOk(0, 101, 100));
    CHECK(!rangeOk(nan, 4, 100) && !rangeOk(0, nan, 100));
    CHECK(locatorsOk(0, 100, 100) && locatorsOk(8, 4, 100) && locatorsOk(4, 4, 100) && locatorsOk(100, 0, 100));
    CHECK(liesIn(L"C:\\Data\\renders\\Cunductor\\a.wav", L"c:\\data\\Renders") && liesIn(L"C:\\r\\a.wav", L"C:\\r\\"));
    CHECK(!liesIn(L"C:\\renders2\\a.wav", L"C:\\renders") && !liesIn(L"C:\\renders", L"C:\\renders") && !liesIn(L"C:\\renders\\", L"C:\\renders") && !liesIn(L"D:\\a.wav", L""));
    CHECK(!locatorsOk(-1, 4, 100) && !locatorsOk(4, -1, 100) && !locatorsOk(101, 4, 100) && !locatorsOk(4, 101, 100) && !locatorsOk(nan, 4, 100) && !locatorsOk(4, nan, 100));
}

void testRequests()
{
    json::Value v;
    std::string err;
    CHECK(json::parse(renderRequest(1.5, 1.0 / 3), v, err) && v["command"].str() == "ExportMix" && v["payload_version"].str() == "2026.10.01" && v["file_type"].str() == "WAV");
    CHECK(v["range"]["mode"].str() == "Seconds" && v["range"]["start_time"].num() == 1.5 && std::fabs(v["range"]["duration"].num() - 1.0 / 3) < 1e-9);
    CHECK(renderRequest(0.00001, 1e-7).find("e-") == std::string::npos);
    CHECK(std::setlocale(LC_NUMERIC, "de-DE") && *std::localeconv()->decimal_point == ',');
    CHECK(number(1.5) == "1.500000000000" && number(0) == "0.000000000000");
    std::setlocale(LC_NUMERIC, "C");

    const Answer yes = readAnswer("{\"response_status\":\"Success\",\"file_path\":\"D:\\\\x\\\\audiopreview.wav\",\"sample_rate\":44100}");
    CHECK(yes.success && yes.file == "D:\\x\\audiopreview.wav");
    CHECK(!readAnswer("{\"response_status\":\"Failure\"}").success && !readAnswer("").success && !readAnswer("[1").success && !readAnswer("[]").success);
    CHECK(renderStatus(true, true, yes, true) == CU_SONG_OK && renderStatus(true, true, yes, false) == CU_SONG_NOT_RENDERED);
    CHECK(renderStatus(true, false, {}, false) == CU_SONG_FAILED && renderStatus(true, true, readAnswer("{\"response_status\":\"Success\"}"), false) == CU_SONG_FAILED);
    CHECK(renderStatus(false, true, yes, true) == CU_SONG_PROJECT_CHANGED && renderStatus(false, false, {}, false) == CU_SONG_PROJECT_CHANGED);
}

std::vector<std::function<void()>> g_tasks;
void testReply()
{
    std::vector<std::string> heard;
    const Reply::Done done = [&](bool ok, const std::string& text) { heard.push_back((ok ? "yes " : "no ") + text); };
    const Reply::Post post = [](std::function<void()> task) { g_tasks.push_back(std::move(task)); };
    {
        Reply given(done, post), dropped(done, post), cancelled(done, post);
        given.give(true, "a");
        given.give(false, "b");
        CHECK(!given && dropped && heard.empty());                      // told by the task, not inside the call
        cancelled.cancel();
    }
    CHECK(g_tasks.size() == 2);
    for (const auto& task : g_tasks) task();
    CHECK(heard == (std::vector<std::string>{ "yes a", "no " }));
}

void testLost()
{
    Lost lost;
    CHECK(!lost(true, true, 1000) && !lost(true, true, 9000));          // its project is active: Cubase takes the time it needs
    CHECK(!lost(false, false, 10000) && !lost(false, false, 60000));    // a project opens, or a progress window is up
    CHECK(!lost(false, true, 61000) && !lost(false, true, 63999) && lost(false, true, 64000));
    CHECK(!lost(false, false, 65000) && !lost(false, true, 66000) && !lost(false, true, 68999));   // busy between: from the start
    CHECK(lost(false, true, 69000));
}

void testQueue()
{
    Queue queue;
    CHECK(queue.status() == CU_SONG_OK);
    queue.answered();
    CHECK(queue.status() == CU_SONG_OK);
    queue.dropped();
    CHECK(queue.status() == CU_SONG_NEEDS_RESTART && queue.status() == -15);
    queue.answered();                                                   // late, but Cubase goes on
    CHECK(queue.status() == CU_SONG_OK);
}

void testQuiet()
{
    for (uint32_t m : { 0x0201u, 0x0203u, 0x0204u, 0x0207u, 0x020Bu, 0x00A1u, 0x00ADu, 0x0100u, 0x0104u, 0x0246u }) CHECK(isPress(m));
    for (uint32_t m : { 0x0202u, 0x0205u, 0x0208u, 0x020Cu, 0x00A2u, 0x00A5u, 0x00A8u, 0x00ACu, 0x0101u, 0x0105u, 0x0243u, 0x0247u }) CHECK(!isPress(m));   // going up
    for (uint32_t m : { 0x0000u, 0x000Fu, 0x0010u, 0x00A0u, 0x0111u, 0x0113u, 0x0200u, 0x020Au, 0x020Eu, 0x03C3u, 0x0400u }) CHECK(!isPress(m));   // a timer, the wheel, MIDI

    CHECK(keyForCubase({ L"SteinbergWindowClass1" }) && keyForCubase({ L"SteinbergChildWindowNoMouseHandlingClass1", L"SteinbergWindowClass1" }));
    CHECK(keyForCubase({ L"SMTG Container", L"SteinbergPluginWrapper", L"SteinbergWindowClass1" }));
    CHECK(!keyForCubase({ L"Edit", L"SMTG Container", L"SteinbergPluginWrapper", L"SteinbergWindowClass1" }));      // a name is typed
    CHECK(!keyForCubase({ L"Edit", L"CubaysCanvas", L"CubaysChildHost", L"SteinbergWindowClass1" }));               // the Terminal
    CHECK(!keyForCubase({ L"CubaysCanvas", L"SteinbergWindowClass1" }) && !keyForCubase({ L"SteinbergPluginWrapper", L"CubaysEmbedHost", L"SteinbergWindowClass1" }));
    CHECK(!keyForCubase({ L"JUCE_1", L"SteinbergPluginWrapper", L"SteinbergWindowClass1" }) && !keyForCubase({}));   // a plug-in's window

    Pause pause;
    CHECK(!pause.on(0) && !pause.on(5000));
    pause.begin(1000);
    CHECK(pause.on(1000) && pause.on(2999) && !pause.on(3000) && !pause.on(90000));   // by itself, whatever happens
    pause.begin(4000);
    pause.end();
    CHECK(!pause.on(4000));

    Approach free(1000);
    CHECK(free.step(false, 1000) == Approach::Hold && free.step(false, 1299) == Approach::Wait && free.step(false, 1300) == Approach::Go);
    Approach held(1000);
    CHECK(held.step(true, 1000) == Approach::Wait && held.step(true, 2900) == Approach::Wait && held.step(false, 2999) == Approach::Hold);
    CHECK(held.step(true, 3100) == Approach::Wait && held.step(true, 3299) == Approach::Go);    // what happens during the pause does not matter
    Approach never(1000);
    CHECK(never.step(true, 2999) == Approach::Wait && never.step(true, 3000) == Approach::Busy);
    CHECK(Approach::kQuietMs < Pause::kMaxMs);
}

// service_checks.h. The import hooks a function whose slot other services check afterwards.
void testSlot()
{
    const uintptr_t function = 0x14275D0E0, other = 0x142000000, thunk = 0x141CB6F40;
    std::map<uintptr_t, std::vector<uint8_t>> image;
    const auto jump = [&](uintptr_t at, uintptr_t to) {
        const int32_t rel = static_cast<int32_t>(to - at - 5);
        image[at].assign(5, 0xE9);
        std::memcpy(&image[at][1], &rel, sizeof rel);
    };
    const auto holds = [&](uintptr_t inSlot, uintptr_t wanted) {
        return cucu::service::leadsTo(inSlot, wanted, [&](uintptr_t at, uint8_t (&code)[5]) {
            const auto it = image.find(at);
            if (it != image.end()) std::memcpy(code, it->second.data(), 5);
            return it != image.end();
        });
    };
    image[function] = image[other] = { 0x48, 0x83, 0xEC, 0x28, 0x4C };
    jump(thunk, function);
    CHECK(holds(function, function) && holds(thunk, function));          // as Cubase has it: the function, or the linker's jump
    CHECK(!holds(other, function) && !holds(thunk, other));              // a wrong function
    CHECK(!holds(0, function) && !holds(function, 0) && !holds(0, 0) && !holds(0x1000, function));
    jump(function, 0x13FFF0000);                                         // hooked by us: a jump to MinHook's relay
    CHECK(holds(function, function) && holds(thunk, function));
    jump(function, 0x150000000);                                         // hooked by another program
    CHECK(holds(function, function) && holds(thunk, function));
    jump(other, 0x13FFF0000);
    CHECK(!holds(other, function));                                      // a wrong function, hooked
    CHECK(!holds(0x13FFF0000, function));                                // the slot itself was replaced
}

void testOthers()
{
    using cucu::tracks::Kind;
    int at[7];
    const auto h = [&](int i) { return reinterpret_cast<CuTrack>(&at[i]); };
    const std::vector<TrackNow> all{ { h(0), Kind::Audio, true }, { h(1), Kind::Instrument, true }, { h(2), Kind::Audio, false }, { h(3), Kind::Fx, true },
                                     { h(4), Kind::Group, true }, { h(5), Kind::Sampler, true }, { h(6), Kind::Midi, true } };
    CHECK((othersHeard(all, { h(0) }) == std::vector<CuTrack>{ h(1), h(5) }));
    CHECK((othersHeard(all, { h(0), h(1), h(5) }).empty()));
    CHECK((othersHeard({}, { h(0) }).empty()));
}

// Presses the steps on made-up channels; soloing channel `leader` takes `follower` along, as Cubase does with the FX it feeds.
struct Mixer {
    std::vector<bool> on;
    size_t leader, follower;
    void run(const std::vector<SoloStep>& steps)
    {
        for (const SoloStep& s : steps) {
            if (on[s.channel] == s.on) continue;
            on[s.channel] = s.on;
            if (s.channel == leader) on[follower] = s.on;
        }
    }
};
std::vector<SoloWas> was(const std::vector<bool>& on, std::vector<size_t> wanted)
{
    std::vector<SoloWas> v;
    for (bool b : on) v.push_back({ b, false });
    for (size_t w : wanted) v[w].wanted = true;
    return v;
}

void testSolo()
{
    const std::vector<std::vector<bool>> before = { { false, false, false, false }, { false, true, false, false }, { true, false, false, true }, { true, true, false, true } };
    for (const auto& b : before) {
        Mixer m{ b, 0, 3 };
        const std::vector<SoloWas> w = was(b, { 0 });
        m.run(soloForRender(w));
        CHECK(m.on == (std::vector<bool>{ true, false, false, true }));     // the track and the FX it feeds, nothing else
        m.run(soloBack(w));
        CHECK(m.on == b);
        Mixer two{ b, 0, 3 };
        const std::vector<SoloWas> w2 = was(b, { 1, 2 });
        two.run(soloForRender(w2));
        CHECK(two.on == (std::vector<bool>{ false, true, true, false }));
        two.run(soloBack(w2));
        CHECK(two.on == b);
    }
}

void testWork()
{
    int ctx = 0;
    Work w;
    w.id = 7;
    w.mod = "mod-a";
    w.done = [](void*, const CuSongResult*) {};
    w.ctx = &ctx;
    forgetCallback(w, "mod-b");
    CHECK(w.id == 7 && w.done && w.ctx == &ctx);
    forgetCallback(w, "mod-a");                                         // it still runs: the next one has to wait
    CHECK(w.id == 7 && !w.done && !w.ctx);
}

std::string le(uint64_t v, int n) { std::string s; for (int i = 0; i < n; ++i) s += static_cast<char>(v >> (8 * i)); return s; }
std::string be(uint64_t v, int n) { std::string s; for (int i = n; i--;) s += static_cast<char>(v >> (8 * i)); return s; }
bool parse(const std::string& f, AudioInfo& a)
{
    return readAudioHeader([&](uint64_t at, uint8_t* to, size_t n) {
        if (at + n > f.size()) return false;
        std::memcpy(to, f.data() + at, n);
        return true;
    }, f.size(), a);
}

void testFiles()
{
    AudioInfo a;
    const std::string fmt = "fmt " + le(16, 4) + le(1, 2) + le(2, 2) + le(48000, 4) + le(48000 * 6, 4) + le(6, 2) + le(24, 2);
    const std::string sound(6 * 100, 'x');
    // An odd chunk before it is padded; the data chunk announces its length.
    CHECK(parse("RIFF" + le(0, 4) + "WAVE" + "LIST" + le(3, 4) + "abc" + le(0, 1) + fmt + "data" + le(600, 4) + sound, a));
    CHECK(a.rate == 48000 && a.channels == 2 && a.bits == 24 && a.frames == 100 && std::fabs(a.seconds() - 100.0 / 48000) < 1e-12);
    // RF64: the length is in ds64. Announced longer than the file: what is there counts.
    CHECK(parse("RF64" + le(0xFFFFFFFF, 4) + "WAVE" + "ds64" + le(28, 4) + le(0, 8) + le(300, 8) + le(50, 8) + le(0, 4) + fmt + "data" + le(0xFFFFFFFF, 4) + sound, a));
    CHECK(a.frames == 50);
    CHECK(parse("RIFF" + le(0, 4) + "WAVE" + fmt + "data" + le(6000, 4) + sound, a) && a.frames == 100);
    CHECK(!parse("RIFF" + le(0, 4) + "WAVE" + fmt, a) && !parse("RIFF" + le(0, 4) + "WAVE" + fmt + "data" + le(0, 4), a));
    CHECK(!parse("RIFF" + le(0, 4) + "AVI " + fmt, a) && !parse("ID3", a) && !parse("", a));
    CHECK(!parse("RIFF" + le(0, 4) + "WAVE" + "fmt " + le(8, 4) + le(0, 8) + "data" + le(600, 4) + sound, a));

    // 1 TB of zeros behind the header: given up after a few reads. A file with many real chunks is read.
    int reads = 0;
    const std::string start = "RIFF" + le(0, 4) + "WAVE" + fmt;
    CHECK(!readAudioHeader([&](uint64_t at, uint8_t* to, size_t n) {
        for (size_t i = 0; i < n; ++i) to[i] = at + i < start.size() ? static_cast<uint8_t>(start[static_cast<size_t>(at) + i]) : 0;
        return ++reads < 100000;
    }, uint64_t{ 1 } << 40, a) && reads < 2000);
    std::string many = "RIFF" + le(0, 4) + "WAVE";
    for (int i = 0; i < 200; ++i) many += "note" + le(2, 4) + "ab";
    CHECK(parse(many + fmt + "data" + le(600, 4) + sound, a) && a.frames == 100);

    const std::string rate44 = be(16383 + 15, 2) + be(uint64_t{ 44100 } << 48, 8);
    CHECK(parse("FORM" + be(0, 4) + "AIFF" + "COMM" + be(18, 4) + be(1, 2) + be(44100, 4) + be(16, 2) + rate44, a));
    CHECK(a.rate == 44100 && a.channels == 1 && a.bits == 16 && a.frames == 44100 && std::fabs(a.seconds() - 1) < 1e-12);
}

// Something cubays.exp.global needs is not found: the service comes up, only setTempo and setSignature refuse.
void testParts()
{
    const auto found = [](std::string&) { return true; };
    const auto chordMissing = [](std::string& why) { why = "missing offset MChordEvent.ichord"; return false; };
    const auto silent = [](std::string&) { return false; };
    std::string why;
    Writing w;
    CHECK(w.status() == CU_SONG_FAILED);                                  // never looked for: nothing is written
    CHECK(resolveParts(found, found, why, w) && w.status() == CU_SONG_OK && w.missing.empty() && why.empty());
    CHECK(resolveParts(found, chordMissing, why, w) && why.empty());
    CHECK(w.status() == CU_SONG_FAILED && w.missing == "missing offset MChordEvent.ichord");
    CHECK(resolveParts(found, silent, why, w) && w.status() == CU_SONG_FAILED && !w.missing.empty());
    CHECK(resolveParts(found, found, why, w) && w.status() == CU_SONG_OK);
    bool asked = false;
    Writing untouched;
    CHECK(!resolveParts([](std::string& t) { t = "missing symbols: TransportDevice::start"; return false; },
                        [&](std::string&) { asked = true; return true; }, why, untouched));
    CHECK(!asked && why == "missing symbols: TransportDevice::start" && untouched.status() == CU_SONG_FAILED);
}

void testPlace()
{
    namespace fs = std::filesystem;
    const auto put = [](const fs::path& p, const char* text) { std::ofstream(p) << text; };
    const auto size = [](const fs::path& p) { std::error_code ec; const auto n = fs::file_size(p, ec); return ec ? -1 : static_cast<int>(n); };
    const fs::path base = fs::temp_directory_path() / ("cubays-song-selftest-" + std::to_string(GetCurrentProcessId())), folder = base / "render", made = folder / "stem.wav";
    fs::create_directories(folder);

    put(made, "render");
    put(base / "taken.wav", "his");
    for (const fs::path& target : { base / "taken.wav", base / "gone" / "a.wav" }) {      // a file of that name by now, a drive that is not there any more
        CHECK(moveRender(made, target) != 0);
        dropFolder(folder, made);
        CHECK(size(made) == 6);
    }
    CHECK(size(base / "taken.wav") == 3);

    put(folder / "stem.peak", "beside it");
    CHECK(moveRender(made, base / "a.wav") == 0 && size(base / "a.wav") == 6);
    dropFolder(folder, made);
    CHECK(!fs::exists(folder));

    fs::create_directories(folder);         // cancelled or failed, with half a file
    put(folder / "stem.wav", "half");
    dropFolder(folder, folder / "none");
    CHECK(!fs::exists(folder));
    fs::create_directories(folder);
    dropFolder(folder, {});
    CHECK(!fs::exists(folder));
    fs::remove_all(base);
}

} // namespace

int main()
{
    testLimits();
    testParts();
    testRequests();
    testReply();
    testLost();
    testQueue();
    testQuiet();
    testSlot();
    testOthers();
    testSolo();
    testWork();
    testFiles();
    testPlace();
    std::printf("service_song selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
