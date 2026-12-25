// Offline check of kept_walk.h: when a list read once still counts, and what ends that. Real messages, no Cubase.
#include <windows.h>

#include <cstdio>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "kept_walk.h"

using namespace cucu;

namespace {

int g_checks = 0, g_failed = 0;
#define CHECK(x) (++g_checks, (x) ? (void)0 : (++g_failed, (void)printf("line %d: %s\n", __LINE__, #x)))

int g_walks = 0;
int g_project = 0, g_other = 0;
std::vector<int> g_tracks{ 1, 2, 3 };

std::vector<int> walk(const void* project)
{
    static kept::List<int> last;
    std::vector<int> out;
    if (last.get(project, out)) return out;
    ++g_walks;
    last.put(project, g_tracks);
    return g_tracks;
}
// As the chain service finds the channel of a send's destination.
struct Bus { int bus, channel; bool operator==(const Bus&) const = default; };
std::vector<Bus> g_channels{ { 10, 1 }, { 20, 2 } };
std::vector<Bus> channelsByBus()
{
    static kept::List<Bus> last;
    std::vector<Bus> out;
    if (last.get(&g_project, out)) return out;
    ++g_walks;
    last.put(&g_project, g_channels);
    return g_channels;
}
void byBus3() { for (int i = 0; i < 3; ++i) CHECK(channelsByBus() == g_channels); }

int walksIn(const std::function<void()>& f)
{
    g_walks = 0;
    f();
    return g_walks;
}
void together(const std::function<void()>& f)
{
    kept::together([](void* p) { (*static_cast<const std::function<void()>*>(p))(); }, const_cast<std::function<void()>*>(&f));
}
void read3() { for (int i = 0; i < 3; ++i) CHECK(walk(&g_project) == g_tracks); }

LRESULT CALLBACK windowProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_APP) g_tracks.pop_back();       // the user deletes a track
    if (m == WM_APP + 1) g_channels.push_back({ 30, 3 });                   // makes a group track
    if (m == WM_APP + 2) g_channels.erase(g_channels.begin());              // removes one
    if (m == WM_APP + 3) std::swap(g_channels[0].channel, g_channels[1].channel);           // changes the output buses
    return DefWindowProcW(h, m, w, l);
}
void pump()
{
    for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) DispatchMessageW(&m);
}
bool faults()
{
    __try { kept::together([](void*) { RaiseException(0xE0000001, 0, 0, nullptr); }, nullptr); return false; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return true; }
}

// The body of the function that begins with `head` in a file of the core, "" = there is none.
std::string bodyOf(const std::string& file, const std::string& head)
{
    std::ifstream in(file, std::ios::binary);
    const std::string all{ std::istreambuf_iterator<char>(in), {} };
    const size_t from = all.find("\n" + head), to = from == std::string::npos ? from : all.find("\n}", from);
    return to == std::string::npos ? "" : all.substr(from, to - from);
}

// The core's calls that change something need Cubase and cannot run here. Each asks one of these two who calls, and there the
// keeping ends before anything is refused or done.
void whoCallsEndsIt(const std::string& src)
{
    for (const char* head : { "bool liveHostId(const CuHost* self", "int hostTableOwner(const CuHost* self" }) {
        const std::string body = bodyOf(src + "/api.cpp", head);
        CHECK(body.find("kept::end();") < body.find("return"));
    }
    CHECK(bodyOf(src + "/undo.cpp", "int checkCaller(").find("hostTableOwner(self") != std::string::npos);
    for (const char* call : { "int push(", "int groupBegin(", "int groupEnd(", "int groupAbort(" }) CHECK(bodyOf(src + "/undo.cpp", call).find("checkCaller(self") != std::string::npos);
}

} // namespace

int main(int argc, char** argv)
{
    CHECK(argc == 2);
    if (argc == 2) whoCallsEndsIt(argv[1]);

    CHECK(walksIn([] { read3(); }) == 3 && !kept::now());
    CHECK(walksIn([] { together([] { read3(); }); }) == 1 && !kept::now());
    CHECK(walksIn([] { together([] { read3(); }); together([] { read3(); }); }) == 2);
    CHECK(walksIn([] { together([] { read3(); together([] { read3(); }); read3(); }); }) == 1);
    CHECK(walksIn([] { together([] { walk(&g_project); walk(&g_other); walk(&g_other); walk(&g_project); }); }) == 3);

    // A call that changes something reads the list before and after it.
    CHECK(walksIn([] { together([] { read3(); kept::end(); read3(); g_tracks.push_back(4); read3(); }); }) == 7);
    CHECK(walksIn([] { together([] { read3(); }); }) == 1);

    // A plug-in that is asked for a text may run a message loop.
    WNDCLASSW c{};
    c.lpfnWndProc = windowProc;
    c.lpszClassName = L"kept_walk_selftest";
    RegisterClassW(&c);
    const HWND window = CreateWindowW(c.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    CHECK(window != nullptr);
    pump();
    CHECK(walksIn([&] { together([&] { read3(); PostMessageW(window, WM_APP, 0, 0); pump(); read3(); }); }) == 4 && g_tracks.size() == 3);
    CHECK(walksIn([&] { together([&] { read3(); SendMessageW(window, WM_APP, 0, 0); read3(); }); }) == 4 && g_tracks.size() == 2);
    const auto fromAnotherThread = [&] {
        read3();
        const HANDLE thread = CreateThread(nullptr, 0, [](void* w) -> DWORD { SendMessageW((HWND)w, WM_APP, 0, 0); return 0; }, window, 0, nullptr);
        while (g_tracks.size() == 2) pump();
        CloseHandle(thread);
        read3();
    };
    CHECK(walksIn([&] { together(fromAnotherThread); }) == 4 && g_tracks.size() == 1);
    CHECK(walksIn([] { together([] { read3(); }); }) == 1);

    // The channels by their bus: what ends the keeping is the message he makes, removes or changes one with, and a mod's call
    // that does it (each of them comes by kept::end first).
    CHECK(walksIn([] { byBus3(); }) == 3 && walksIn([] { together([] { byBus3(); }); }) == 1);
    for (const UINT he : { WM_APP + 1, WM_APP + 2, WM_APP + 1, WM_APP + 3 }) {
        const std::vector<Bus> before = g_channels;
        CHECK(walksIn([&] { together([&] { byBus3(); SendMessageW(window, he, 0, 0); byBus3(); }); }) == 4 && g_channels != before);
    }
    const std::function<void()> calls[] = { [] { g_channels.push_back({ 40, 4 }); }, [] { g_channels.pop_back(); }, [] { g_channels[0].bus = 50; } };
    for (const auto& call : calls)
        CHECK(walksIn([&] { together([&] { byBus3(); kept::end(); call(); byBus3(); }); }) == 4);

    CHECK(faults() && !kept::now() && walksIn([] { read3(); }) == 3);
    CHECK(walksIn([] { together([] { read3(); }); }) == 1);

    printf("kept_walk: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
