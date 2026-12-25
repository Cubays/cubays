// Offline selftest of the core service cubays.exp.mixdown: what `start` takes and refuses, the names of the files, where they end up, how a
// cancel and an error leave the disk (service_mixdown.cpp, service_mixdown_logic.h) with an export that is not Cubase's. Exit code 0 = all passed.
#include <windows.h>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "log.h"
#include "runtime.h"
#include "service_arrange_internal.h"
#include "service_logic.h"
#include "service_mixdown_host.h"
#include "service_mixdown_logic.h"
#include "service_mixer_internal.h"
#include "service_plugins_internal.h"
#include "service_song_internal.h"
#include "undo.h"

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

namespace fs = std::filesystem;
using namespace cucu::service;
using namespace cucu::service::mixdown;

// --- the core and Cubase around the service -----------------------------------------------------------------------------
namespace {
bool g_ui = true, g_group = false, g_hand = false;
std::string g_caller = "one";
uint64_t g_project = 1;
int g_calm = CU_SONG_OK;
bool g_occupied = false, g_playing = false;
int g_stops = 0;
uint64_t g_clock = 1000000;
std::vector<std::function<void()>> g_tasks;
std::map<int, std::function<void()>> g_tickers;

struct Fake { const char* name; int width; bool exports; };
std::map<CuDeviceId, Fake> g_channels;
int g_runs = 0;
Order g_order;
std::function<Made(const Order&, const Told&)> g_export;
bool g_cancelled = false;
} // namespace

namespace cucu {
bool liveHostId(const CuHost*, std::string& id) { id = g_caller; return !g_caller.empty(); }
int hostTableOwner(const CuHost*, std::string* id, HMODULE* module) { *id = g_caller; *module = nullptr; return g_caller.empty() ? 0 : 1; }
bool onUiThread() { return g_ui; }
void postToUi(std::function<void()> fn, HMODULE) { g_tasks.push_back(std::move(fn)); }
int addTicker(std::function<void()> fn, const char*) { static int last = 0; g_tickers[++last] = std::move(fn); return last; }
void removeTicker(int id) { g_tickers.erase(id); }
void logWrite(Level, const char*, const char*, ...) {}
std::wstring widen(const std::string& s) { std::wstring w(MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0), 0); MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), (int)w.size()); return w; }
std::string narrow(const std::wstring& w) { std::string s(WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr), 0); WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), (int)s.size(), nullptr, nullptr); return s; }
namespace cb { long faultFilterOuter() { return EXCEPTION_EXECUTE_HANDLER; } }
namespace undo { bool groupOpenNow() { return g_group; } }
namespace service {
extern const Desc kMixdownService;
namespace arrange { double projectEndPpq(void*) { return 400; } }
namespace mixer_internal { bool resolve(std::string&) { return true; } }
namespace plugins_internal::eq_wake { bool waiting() { return false; } }
namespace song {
bool resolveHost(std::string&) { return true; }
Outcome projectFor(const std::string&, arrange::Project& out) { out.id = g_project; return g_project ? Outcome{} : Outcome{ CU_SONG_NO_PROJECT, "none" }; }
Outcome checkCalm() { return { g_calm, g_calm ? "not calm" : "" }; }
double secondsAt(void*, double ppq) { return ppq / 2; }
double projectRate(void*) { return 48000; }
bool inHand() { return g_hand; }
bool working(uint32_t*) { return g_occupied; }
void occupy(bool on) { g_occupied = on; }
bool readAudioFile(const std::string&, AudioInfo& out) { out.frames = 96000; out.rate = 48000; out.channels = 2; out.bits = 24; return true; }
} // namespace song
namespace mixdown {
bool resolveHost(std::string&) { return true; }
bool findChannel(uint64_t id, Channel& out)
{
    const auto at = g_channels.find(id);
    if (at == g_channels.end()) return false;
    out = { &at->second, at->second.name, at->second.exports };
    return true;
}
uint64_t clock() { return g_clock; }
bool playing() { return g_playing; }
void stopPlaying() { ++g_stops; g_playing = false; }
int widthOf(void* channel, int32_t effects) { const int w = static_cast<Fake*>(channel)->width; return w < 0 ? (effects == CU_MIXDOWN_DRY ? 0 : -w) : w; }
Made run(const Order& order, const Told& told) { ++g_runs; g_order = order; g_cancelled = false; return g_export(order, told); }
void cancelRun() { g_cancelled = true; }
} // namespace mixdown
} // namespace service
} // namespace cucu

namespace {

const CuHost* self() { static CuHost host{}; return &host; }
const CuMixdownApi* api()
{
    static std::string why;
    static const void* table = kMixdownService.init(why);
    return static_cast<const CuMixdownApi*>(table);
}

struct Got { int calls = 0; int status = 1; uint32_t job = 0; std::vector<std::string> files; std::vector<CuDeviceId> channels; int64_t frames = 0; std::string text; } g_got;
void onDone(void* ctx, const CuMixdownResult* r)
{
    Got& g = *static_cast<Got*>(ctx);
    ++g.calls;
    g.status = r->status;
    g.job = r->job;
    g.text = r->textUtf8;
    for (int i = 0; i < r->fileCount; ++i) { g.files.push_back(r->files[i].fileUtf8); g.channels.push_back(r->files[i].channel); g.frames = r->files[i].frames; }
}
void tasks() { std::vector<std::function<void()>> now; now.swap(g_tasks); for (auto& t : now) t(); }
void tick() { const auto now = g_tickers; for (const auto& [id, fn] : now) if (g_tickers.count(id)) fn(); }
void quiet() { g_playing = false; g_clock += 1050; }                // nothing has sounded for a second
void finish(int ms = 170) { g_clock += ms; tick(); tasks(); tasks(); }

fs::path g_dir;
void put(const fs::path& p, const char* text) { std::ofstream(p, std::ios::binary) << text; }
std::string textOf(const fs::path& p) { std::ifstream f(p, std::ios::binary); std::string s; std::getline(f, s); return s; }
size_t countIn(const fs::path& p) { std::error_code ec; size_t n = 0; for (auto it = fs::directory_iterator(p, ec); !ec && it != fs::directory_iterator(); ++it) ++n; return n; }

// As Cubase names them: "stem.wav", "stem-01.wav" ..
Made good(const Order& o, const Told& told)
{
    Made m;
    for (int pass = 0; pass < passesOf(o.effects, (int)o.channels.size()); ++pass) { told.pass(0, 4); for (int s = 1; s <= 4; ++s) told.at(s); }
    for (size_t i = 0; i < o.channels.size(); ++i) {
        const fs::path p = fs::path(o.folder) / (i ? L"stem-0" + std::to_wstring(i) + L".wav" : std::wstring(L"stem.wav"));
        put(p, static_cast<Fake*>(o.channels[i])->name);
        m.files.push_back(p.wstring());
    }
    m.done = true;
    return m;
}

bool g_waits = true;                       // before each start, so that it begins without delay
struct Asked {
    std::vector<CuMixdownChannel> channels;
    std::string folder;
    CuMixdownWant want{ sizeof(CuMixdownWant) };
    Asked(std::vector<CuMixdownChannel> list, const fs::path& to) : channels(std::move(list)), folder(cucu::narrow(to.wstring()))
    {
        want.startPpq = 8; want.endPpq = 16; want.bits = 24;
    }
    int start(uint32_t* job = nullptr)
    {
        if (g_waits) quiet();
        want.channels = channels.data(); want.channelCount = (int)channels.size(); want.folderUtf8 = folder.c_str();
        g_got = {};
        return api()->start(self(), &want, onDone, &g_got, job);
    }
};
std::string why() { char b[512]; api()->why(self(), b, sizeof b); return b; }

void testPure()
{
    CHECK(depthCode(16) == 2 && depthCode(24) == 3 && depthCode(32) == 5);
    CHECK(passesOf(CU_MIXDOWN_DRY, 5) == 1 && passesOf(CU_MIXDOWN_COMPLETE, 5) == 5 && passesOf(CU_MIXDOWN_COMPLETE_MASTER, 1) == 1);

    CHECK(nameOk(L"Bass") && nameOk(L"\u9f13") && nameOk(L"com10") && nameOk(L".a") && !nameOk(L"") && !nameOk(L"a/b") && !nameOk(L"a.") && !nameOk(L" a") &&
          !nameOk(L"NUL") && !nameOk(L"com1.x") && !nameOk(std::wstring(kMaxName + 1, L'a')) && !nameOk(L"..\\a"));
    CHECK(fileNameOf(L"Kick: 1/2") == L"Kick_ 1_2" && fileNameOf(L"  . ") == L"Channel");
    CHECK(fileNameOf(L"aux") == L"_aux" && fileNameOf(L"") == L"Channel" && nameOk(fileNameOf(std::wstring(500, L'x') + L".")) && nameOk(fileNameOf(L"a ... ")));
    CHECK(fileNameOf(std::wstring(kMaxName - 1, L'x') + L"\xD83C\xDFB9").size() == kMaxName - 1);

    std::vector<std::wstring> n;
    CHECK(namesFor({ { L"", L"Pad" }, { L"", L"PAD" }, { L"pad (2)", L"x" } }, n) && n[0] == L"Pad" && n[1] == L"PAD (3)" && n[2] == L"pad (2)");
    CHECK(!namesFor({ { L"a", L"" }, { L"A", L"" } }, n) && !namesFor({ { L"a?", L"" } }, n));

    Progress p;
    CHECK(p.part() == 0);
    p.begin(2);
    p.at(3);
    CHECK(p.part() == 0);                                      // no pass has begun
    p.start(-1, 3); p.at(1);
    CHECK(p.part() == 0.25);
    p.at(9); p.start(-1, 3); p.at(-1);
    CHECK(p.part() == 0.5);
    p.at(3); p.at(0);
    CHECK(p.part() == 1);
    p.begin(1);
    CHECK(p.part() == 0);
}

void testRefused()
{
    const fs::path to = g_dir / "refused";
    Asked a({ { 1, nullptr } }, to);
    CHECK(api()->start(self(), nullptr, onDone, nullptr, nullptr) == CU_MIXDOWN_BAD_ARG && api()->start(self(), &a.want, nullptr, nullptr, nullptr) == CU_MIXDOWN_BAD_ARG);
    g_ui = false; CHECK(a.start() == CU_MIXDOWN_BAD_ARG); g_ui = true;
    g_caller.clear(); CHECK(a.start() == CU_MIXDOWN_BAD_ARG); g_caller = "one";
    const auto with = [&](auto set) { Asked b({ { 1, nullptr } }, to); set(b); return b.start(); };
    CHECK(with([](Asked& b) { b.want.structSize = 8; }) == CU_MIXDOWN_BAD_ARG && with([](Asked& b) { b.want.bits = 20; }) == CU_MIXDOWN_BAD_ARG);
    CHECK(with([](Asked& b) { b.want.effects = 4; }) == CU_MIXDOWN_BAD_ARG && with([](Asked& b) { b.want.flags = 2; }) == CU_MIXDOWN_BAD_ARG);
    CHECK(with([](Asked& b) { b.want.tailSeconds = -1; }) == CU_MIXDOWN_BAD_ARG && with([](Asked& b) { b.want.sampleRate = 10; }) == CU_MIXDOWN_BAD_ARG);
    CHECK(with([](Asked& b) { b.want.tailSeconds = NAN; }) == CU_MIXDOWN_BAD_ARG && with([](Asked& b) { b.want.startPpq = NAN; }) == CU_MIXDOWN_OUT_OF_RANGE);
    CHECK(with([](Asked& b) { b.channels.clear(); }) == CU_MIXDOWN_BAD_ARG && with([](Asked& b) { b.channels.push_back({ 1, "x" }); }) == CU_MIXDOWN_BAD_ARG);
    CHECK(with([](Asked& b) { b.want.endPpq = 8; }) == CU_MIXDOWN_OUT_OF_RANGE && with([](Asked& b) { b.want.endPpq = 401; }) == CU_MIXDOWN_OUT_OF_RANGE);
    CHECK(with([](Asked& b) { b.want.startPpq = -1; }) == CU_MIXDOWN_OUT_OF_RANGE);
    CHECK(with([](Asked& b) { b.channels[0].channel = 77; }) == CU_MIXDOWN_GONE && with([](Asked& b) { b.channels[0].nameUtf8 = ""; }) == CU_MIXDOWN_NAME);
    CHECK(with([](Asked& b) { b.channels[0].nameUtf8 = "a\\b"; }) == CU_MIXDOWN_NAME && with([](Asked& b) { b.channels[0].nameUtf8 = "\xFF"; }) == CU_MIXDOWN_BAD_ARG);
    CHECK(with([](Asked& b) { b.folder = "Mixdown"; }) == CU_MIXDOWN_FOLDER && with([&](Asked& b) { b.folder += "\\a\\b"; }) == CU_MIXDOWN_FOLDER);
    put(g_dir / "file", "x");
    CHECK(with([&](Asked& b) { b.folder = cucu::narrow((g_dir / "file").wstring()); }) == CU_MIXDOWN_FOLDER);
    CHECK(with([&](Asked& b) { b.folder += std::string(250, 'a'); }) == CU_MIXDOWN_FOLDER && !why().empty());

    CHECK(with([](Asked& b) { b.channels.push_back({ 5, nullptr }); }) == CU_MIXDOWN_WRONG_KIND && why().find("\"Mic\"") != std::string::npos);
    CHECK(with([](Asked& b) { b.channels.push_back({ 4, nullptr }); }) == CU_MIXDOWN_NO_WIDTH && why().find("\"Bad group\"") != std::string::npos);
    CHECK(with([](Asked& b) { b.channels = { { 6, nullptr } }; b.want.effects = CU_MIXDOWN_DRY; }) == CU_MIXDOWN_NO_WIDTH);
    g_calm = CU_SONG_RECORDING; CHECK(a.start() == CU_MIXDOWN_RECORDING); g_calm = CU_SONG_BUSY; CHECK(a.start() == CU_MIXDOWN_BUSY && why() == "not calm"); g_calm = CU_SONG_OK;
    g_project = 0; CHECK(a.start() == CU_MIXDOWN_NO_PROJECT); g_project = 1;
    g_group = true; CHECK(a.start() == CU_MIXDOWN_BUSY); g_group = false;
    g_occupied = true; CHECK(a.start() == CU_MIXDOWN_BUSY); g_occupied = false;
    CHECK(!g_got.calls && !g_runs && g_tickers.size() == 1 && !fs::exists(to));
}

void testExport()
{
    const fs::path to = g_dir / L"\u6df7\u97f3";
    Asked a({ { 2, nullptr }, { 1, "Drums (dry)" }, { 3, nullptr } }, to);
    a.folder += "\\";
    a.want.tailSeconds = 3;
    uint32_t job = 0;
    g_export = good;
    CHECK(a.start(&job) == CU_MIXDOWN_OK && job && why().empty() && g_occupied);
    uint32_t other = 9;
    g_waits = false;
    CHECK(Asked({ { 1, nullptr } }, to).start(&other) == CU_MIXDOWN_BUSY && !other && !why().empty());
    g_waits = true;
    CuMixdownState st{ sizeof st, -1, -1 };
    CHECK(api()->state(self(), job, &st) == CU_MIXDOWN_OK && !st.begun && st.part == 0 && api()->state(self(), job + 1, &st) == CU_MIXDOWN_GONE);
    tick();
    CHECK(!g_runs && g_tasks.empty());                         // not before Cubase had an idle pass
    g_hand = true; finish(); CHECK(!g_runs); g_hand = false;
    double seen = -1;
    g_export = [&](const Order& o, const Told& t) {
        t.pass(4, 8); t.at(6);
        CuMixdownState now{ sizeof now };
        if (api()->state(self(), job, &now) == CU_MIXDOWN_OK && now.begun) seen = now.part;
        return good(o, t);
    };
    finish();
    CHECK(g_runs == 1 && seen == 0.5 && g_got.calls == 1 && g_got.status == CU_MIXDOWN_OK && g_got.job == job && !g_occupied && g_got.frames == 96000);
    CHECK(g_order.start == 4 && g_order.end == 11 && g_order.rate == 48000 && g_order.bits == 24 && g_order.channels.size() == 3);
    CHECK((g_got.channels == std::vector<CuDeviceId>{ 2, 1, 3 }) && textOf(to / "Lead_1.wav") == "Lead/1" && textOf(to / "Drums (dry).wav") == "Drums" &&
          textOf(to / "Drums.wav") == "drums" && countIn(to) == 3 && g_got.files[1] == cucu::narrow((to / "Drums (dry).wav").wstring()));
    CHECK(api()->state(self(), job, &st) == CU_MIXDOWN_GONE && api()->cancel(self(), job) == CU_MIXDOWN_GONE);

    put(to / "Drums.wav", "old");
    Asked again({ { 3, nullptr } }, to);
    CHECK(again.start() == CU_MIXDOWN_EXISTS && why().find("drums.wav") != std::string::npos && textOf(to / "Drums.wav") == "old");
    again.want.flags = CU_MIXDOWN_REPLACE;
    again.want.sampleRate = 44100;
    {
        const HANDLE used = CreateFileW((to / "drums.wav").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(again.start() == CU_MIXDOWN_LOCKED && why().find("drums.wav") != std::string::npos);
        CloseHandle(used);
        SetFileAttributesW((to / "drums.wav").c_str(), FILE_ATTRIBUTE_READONLY);
        CHECK(again.start() == CU_MIXDOWN_LOCKED);
        SetFileAttributesW((to / "drums.wav").c_str(), FILE_ATTRIBUTE_NORMAL);
        CHECK(again.start() == CU_MIXDOWN_OK);                 // taken while it waits: still before Cubase begins
        const int runs = g_runs;
        const HANDLE later = CreateFileW((to / "drums.wav").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        finish();
        CloseHandle(later);
        CHECK(g_runs == runs && g_got.status == CU_MIXDOWN_LOCKED && textOf(to / "drums.wav") == "old" && countIn(to) == 3);
    }
    CHECK(again.start() == CU_MIXDOWN_OK);
    finish();
    CHECK(g_got.status == CU_MIXDOWN_OK && textOf(to / "Drums.wav") == "drums" && countIn(to) == 3 && g_order.rate == 44100);
}

void testLeavesNothing()
{
    const fs::path to = g_dir / "left";
    Asked a({ { 1, nullptr }, { 2, nullptr } }, to);
    uint32_t job = 0;
    g_runs = 0;

    CHECK(a.start(&job) == CU_MIXDOWN_OK && api()->cancel(self(), job) == CU_MIXDOWN_OK);    // before it has begun
    finish(1);
    CHECK(!g_runs && g_got.calls == 1 && g_got.status == CU_MIXDOWN_CANCELLED && !fs::exists(to) && !g_occupied);

    g_export = [&](const Order& o, const Told&) {              // in the middle
        put(fs::path(o.folder) / "stem.wav", "half");
        api()->cancel(self(), job);
        Made m; m.cancelled = g_cancelled; return m;
    };
    CHECK(a.start(&job) == CU_MIXDOWN_OK);
    finish();
    CHECK(g_runs == 1 && g_got.status == CU_MIXDOWN_CANCELLED && g_got.files.empty() && !fs::exists(to));

    g_export = [](const Order&, const Told&) { Made m; m.text = "disk full"; return m; };
    CHECK(a.start() == CU_MIXDOWN_OK);
    finish();
    CHECK(g_got.status == CU_MIXDOWN_FAILED && g_got.text == "disk full" && !fs::exists(to));

    g_export = [](const Order& o, const Told& t) { Made m = good(o, t); m.files.pop_back(); return m; };      // one was not told
    CHECK(a.start() == CU_MIXDOWN_OK);
    finish();
    CHECK(g_got.status == CU_MIXDOWN_FAILED && !g_got.text.empty() && !fs::exists(to));

    g_export = [&](const Order& o, const Told& t) { put(to / "Lead_1.wav", "came in"); return good(o, t); };
    CHECK(a.start() == CU_MIXDOWN_OK);
    finish();
    CHECK(g_got.status == CU_MIXDOWN_EXISTS && g_got.files.size() == 1 && textOf(to / "Lead_1.wav") == "came in" && countIn(to) == 2);

    const fs::path b = g_dir / "b";
    Asked c({ { 1, nullptr } }, b);
    g_runs = 0;
    CHECK(c.start() == CU_MIXDOWN_OK);
    g_project = 2; finish(); g_project = 1;
    CHECK(g_got.status == CU_MIXDOWN_PROJECT_CHANGED && !g_runs);
    CHECK(c.start() == CU_MIXDOWN_OK);
    const Fake drums = g_channels[1]; g_channels.erase(1); finish(); g_channels[1] = drums;
    CHECK(g_got.status == CU_MIXDOWN_GONE && !g_runs && !fs::exists(b));
    CHECK(c.start() == CU_MIXDOWN_OK);
    g_calm = CU_SONG_RECORDING; finish(); g_calm = CU_SONG_OK;
    CHECK(g_got.status == CU_MIXDOWN_RECORDING && !g_runs);
    g_hand = true;
    CHECK(c.start() == CU_MIXDOWN_OK);
    finish(2200);
    g_hand = false;
    CHECK(g_got.status == CU_MIXDOWN_BUSY && !g_runs && g_tickers.size() == 1);
}

void testRingsOut()
{
    g_export = good;
    g_runs = 0;
    g_waits = false;
    quiet();
    Asked a({ { 1, nullptr } }, g_dir / "ring");
    a.want.flags = CU_MIXDOWN_REPLACE;
    g_playing = true;
    CHECK(a.start() == CU_MIXDOWN_OK && g_stops == 1 && !g_playing);
    finish(800);
    CHECK(!g_runs);                                            // what played still rings out
    finish(250);
    CHECK(g_runs == 1 && g_got.status == CU_MIXDOWN_OK);
    CHECK(a.start() == CU_MIXDOWN_OK);
    finish(800);
    CHECK(g_runs == 1);                                        // and so does the export before
    finish(250);
    CHECK(g_runs == 2 && g_stops == 1);
    quiet();
    g_playing = true; g_clock += 60; tick(); g_playing = false;    // he has just stopped it himself
    CHECK(a.start() == CU_MIXDOWN_OK);
    finish(800);
    CHECK(g_runs == 2 && g_stops == 1);
    finish(250);
    CHECK(g_runs == 3);
    quiet();
    CHECK(a.start() == CU_MIXDOWN_OK);
    g_playing = true;                                          // he plays while it waits: it does not wait for the end of that
    for (int i = 0; i < 12; ++i) finish(100);
    CHECK(g_runs == 4 && g_got.status == CU_MIXDOWN_OK);
    g_playing = false;
    g_waits = true;
}

void testGoneMod()
{
    const fs::path to = g_dir / "gone";
    g_export = good;
    Asked a({ { 1, nullptr } }, to);
    uint32_t job = 0;
    CHECK(a.start(&job) == CU_MIXDOWN_OK);
    g_caller = "two"; CHECK(api()->cancel(self(), job) == CU_MIXDOWN_GONE); g_caller = "one";
    kMixdownService.onModDisconnect("two", false);
    kMixdownService.onModDisconnect("one", false);
    finish();
    CHECK(!g_got.calls && !g_occupied && fs::exists(to / "Drums.wav"));

    g_export = [](const Order&, const Told&) -> Made { *static_cast<volatile int*>(nullptr) = 1; return {}; };
    Asked b({ { 1, nullptr } }, g_dir / "fault");
    CHECK(b.start() == CU_MIXDOWN_OK);
    finish();
    CHECK(g_got.status == CU_MIXDOWN_FAULT && !g_got.text.empty() && !g_occupied && !fs::exists(g_dir / "fault"));
    CHECK(b.start() == CU_MIXDOWN_FAULT && !why().empty());

    kMixdownService.onBeforeStopMods();
    CHECK(b.start() == CU_MIXDOWN_BUSY);
}

} // namespace

int main()
{
    g_dir = fs::temp_directory_path() / ("cubays-mixdown-selftest-" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(g_dir);
    g_channels = { { 1, { "Drums", 2, true } }, { 2, { "Lead/1", 1, true } }, { 3, { "drums", 2, true } }, { 4, { "Bad group", 0, true } }, { 5, { "Mic", 2, false } },
                   { 6, { "To a bad group", -2, true } } };
    testPure();
    testRefused();
    testExport();
    testLeavesNothing();
    testRingsOut();
    testGoneMod();
    std::error_code ec;
    fs::remove_all(g_dir, ec);
    std::printf("cubays-service-mixdown-selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
