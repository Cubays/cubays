// Offline selftest of the core service cubays.exp.marks: what is marked, what changes on the screen, the lines of a frame
// (service_marks_logic.h), and the service itself (service_marks.cpp) on a Cubase that is not there. Exit code 0 = all passed.
#include <windows.h>
#include <cstdio>
#include <functional>
#include <map>
#include <set>
#include "log.h"
#include "model.h"
#include "runtime.h"
#include "service_arrange_internal.h"
#include "service_logic.h"
#include "service_marks_host.h"
#include "service_marks_logic.h"

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// --- the core around the service ----------------------------------------------------------------------------------------
namespace {
struct Object { char event[64]; };                            // MEvent; its IProjectObject is 0x20 behind it, as in Cubase
void* objectAt(Object& o) { return o.event + 0x20; }
Object g_objects[32];
std::vector<void*> g_projectTracks;                            // IProjectObject*
const char* g_class[32] = {};
bool g_ui = true, g_project = true;
uint64_t g_serial = 1;
std::string g_caller = "one";
CuTrack trackNo(int i) { return reinterpret_cast<CuTrack>(static_cast<uintptr_t>(100 + i)); }
} // namespace

namespace cucu {
bool liveHostId(const CuHost*, std::string& id) { id = g_caller; return !g_caller.empty(); }
bool onUiThread() { return g_ui; }
const std::string& currentOwner() { return g_caller; }
namespace cb {
long faultFilterOuter() { return EXCEPTION_EXECUTE_HANDLER; }
std::string className(void* event) { return g_class[reinterpret_cast<Object*>(event) - g_objects]; }
} // namespace cb
void logWrite(Level, const char*, const char*, ...) {}
namespace model {
const void* eventOfTrack(CuTrack t) { const auto i = reinterpret_cast<uintptr_t>(t) - 100; return i < 32 ? g_objects[i].event : nullptr; }
} // namespace model
namespace service {
extern const Desc kMarksService;
namespace arrange {
State g_arr;
bool resolveHost(std::string&) { return true; }
void* objectOfEvent(void* event) { return static_cast<char*>(event) + 0x20; }
void* eventOfObject(void* object) { return static_cast<char*>(object) - 0x20; }
std::vector<void*> allTracks(void*) { return g_projectTracks; }
Verdict findTrack(CuTrack t, TrackRef& out)
{
    void* event = const_cast<void*>(model::eventOfTrack(t));
    if (!event) return refuse(CU_ARR_GONE, -1, "none");
    out = { t, event, objectOfEvent(event) };
    return {};
}
Verdict findPartTrack(CuTrack t, TrackRef& out)              // no. 1 is a stack, which keeps its parts on no. 2; no. 3 is for audio
{
    if (Verdict v = findTrack(t, out); !v.ok()) return v;
    if (t == trackNo(1)) out.object = objectAt(g_objects[2]);
    return t == trackNo(3) ? refuse(CU_ARR_WRONG_KIND, -1, "audio") : Verdict{};
}
std::vector<void*> childrenOf(void* track)
{
    std::vector<void*> all;
    for (int i = 20; i < 26; ++i) if (g_class[i] && (track == objectAt(g_objects[2])) == (i < 24)) all.push_back(objectAt(g_objects[i]));
    return all;
}
CuTrack handleOf(void* object) { return trackNo(int(reinterpret_cast<Object*>(eventOfObject(object)) - g_objects)); }
uint64_t giveId(void* object) { return g_arr.ids.idOf(object); }
Verdict findProject(const std::string&, Project& out)
{
    if (!g_project) return refuse(CU_ARR_NO_PROJECT, -1, "none");
    out = { g_objects, g_serial };
    if (g_arr.project != out.id) { g_arr.ids.clear(); g_arr.project = out.id; }
    return {};
}
} // namespace arrange

// --- Cubase -------------------------------------------------------------------------------------------------------------
namespace marks {
namespace {
ColorOf g_colorOf[2];
bool g_refuses = false, g_broken = false;
int g_installs = 0, g_eventRepaints = 0, g_allRows = 0;
std::vector<const void*> g_rows;
CuColor drawnEvent(int i) { return g_colorOf[0] ? g_colorOf[0](g_objects[i].event) : 0; }
CuColor drawnRow(int i) { return g_colorOf[1] ? g_colorOf[1](g_objects[i].event) : 0; }
} // namespace
bool resolve(Kind, std::string&) { return true; }
bool install(Kind kind, ColorOf f) { ++g_installs; if (g_refuses) return false; g_colorOf[(int)kind] = f; return true; }
bool broken(Kind) { return g_broken; }
void repaintEvents() { ++g_eventRepaints; }
void repaintRows(const std::vector<const void*>& events) { g_rows.insert(g_rows.end(), events.begin(), events.end()); }
void repaintAll(Kind kind) { ++(kind == Kind::Event ? g_eventRepaints : g_allRows); }
} // namespace marks
} // namespace service
} // namespace cucu

using namespace cucu::service;
using namespace cucu::service::marks;

namespace {

const void* at(uintptr_t p) { return reinterpret_cast<const void*>(p); }
using Set = std::set<const void*>;
Set asSet(const std::vector<const void*>& v) { return Set(v.begin(), v.end()); }

void testMarks()
{
    Marks m;
    CHECK(!m.any() && !m.find(at(8)));
    CHECK(asSet(m.change("one", { { at(8), 1 }, { at(24), 3 }, { at(16), 2 } }, CU_MARKS_REPLACE, 0xFF000001)) == (Set{ at(8), at(16), at(24) }));
    CHECK(m.size() == 3 && m.find(at(16))->mark.id == 2 && m.find(at(24))->color == 0xFF000001 && !m.find(at(12)));
    CHECK(m.change("one", { { at(16), 2 } }, CU_MARKS_ADD, 0xFF000001).empty() && m.size() == 3);       // nothing new
    CHECK(asSet(m.change("one", { { at(32), 4 }, { at(32), 4 } }, CU_MARKS_ADD, 0xFF000001)) == Set{ at(32) } && m.size() == 4);
    CHECK(asSet(m.change("one", { { at(8), 1 }, { at(40), 9 } }, CU_MARKS_REMOVE, 0xFF000001)) == Set{ at(8) } && m.size() == 3);
    CHECK(asSet(m.change("one", { { at(16), 2 } }, CU_MARKS_REPLACE, 0xFF000001)) == (Set{ at(24), at(32) }) && m.size() == 1);
    // the address was used again
    CHECK(asSet(m.change("one", { { at(16), 7 } }, CU_MARKS_ADD, 0xFF000001)) == Set{ at(16) } && m.size() == 1 && m.find(at(16))->mark.id == 7);

    // two mods: the first one's colour, and the other one's once it is gone
    CHECK(asSet(m.change("two", { { at(16), 7 }, { at(48), 5 } }, CU_MARKS_ADD, 0xFF000002)) == Set{ at(48) });
    CHECK(m.size() == 2 && m.find(at(16))->color == 0xFF000001 && m.find(at(48))->color == 0xFF000002);
    CHECK(m.change("two", {}, CU_MARKS_ADD, 0xFF000002).empty());
    CHECK(asSet(m.drop("one")) == Set{ at(16) } && m.find(at(16))->color == 0xFF000002);
    CHECK(m.drop("one").empty());
    CHECK(asSet(m.recolor("two", 0x80000003)) == (Set{ at(16), at(48) }) && m.recolor("two", 0x80000003).empty());
    CHECK(asSet(m.recolor("two", 0x00FFFFFF)) == (Set{ at(16), at(48) }) && !m.any());                 // nothing to be seen of it: not drawn
    CHECK(m.recolor("two", 0x80000003).size() == 2 && m.any());
    CHECK(asSet(m.forget([](uint64_t id) { return id == 5; })) == Set{ at(48) } && m.size() == 1);
    CHECK(asSet(m.clear()) == Set{ at(16) } && !m.any());

    // many
    std::vector<Mark> many;
    for (uintptr_t i = 0; i < 5000; ++i) many.push_back({ at(((i * 7919) % 5000 + 1) * 16), i + 1 });
    m.change("one", many, CU_MARKS_REPLACE, 0xFF000001);
    int found = 0, wrong = 0;
    for (uintptr_t i = 0; i < 10001; ++i) if (const auto* s = m.find(at(i * 8))) { ++found; wrong += s->mark.event != at(i * 8); }
    CHECK(m.size() == 5000 && found == 5000 && wrong == 0);
}

// Every device pixel of the box, how often a line covers it.
struct Paper {
    int64_t l, t, r, b;
    std::map<std::pair<int64_t, int64_t>, int> px;
    bool whole = true;                                          // every edge of a line lies between two device pixels
    Paper(const Box& box, double scale, double ox, double oy)
    {
        const auto dev = [&](double v, double o) { return (v + o) * scale; };
        l = devicePixel(box.l, ox, scale), t = devicePixel(box.t, oy, scale), r = devicePixel(box.r, ox, scale), b = devicePixel(box.b, oy, scale);
        Line lines[4];
        const int n = frameOf(box, scale, ox, oy, lines);
        for (int i = 0; i < n; ++i) {
            const Line& q = lines[i];
            const bool across = q.y0 == q.y1;
            const double half = q.width * scale / 2;
            double x0 = dev(q.x0, ox), x1 = dev(q.x1, ox), y0 = dev(q.y0, oy), y1 = dev(q.y1, oy);
            if (across) y0 -= half, y1 += half; else x0 -= half, x1 += half;
            for (double v : { x0, x1, y0, y1 }) if (std::fabs(v - std::round(v)) > 1e-6) whole = false;
            for (int64_t y = std::llround(y0); y < std::llround(y1); ++y) for (int64_t x = std::llround(x0); x < std::llround(x1); ++x) ++px[{ x, y }];
        }
    }
    // Is it a frame of `w` pixels, each covered once, nothing outside?
    bool frame(int64_t w) const
    {
        for (const auto& [p, n] : px) if (n != 1 || p.first < l || p.first >= r || p.second < t || p.second >= b) return false;
        for (int64_t y = t; y < b; ++y) for (int64_t x = l; x < r; ++x) {
            const bool edge = x < l + w || x >= r - w || y < t + w || y >= b - w;
            if (edge != px.contains({ x, y })) return false;
        }
        return true;
    }
};

void testFrame()
{
    CHECK(onLight(CU_MARKS_TRACK_COLOR) == 0xFCA38310 && onLight(0xFFFFFFFF) == 0xFF393939 && onLight(0x10010203) == 0x1C000102);
    CHECK(thickness(1.0) == 1 && thickness(1.25) == 2 && thickness(1.5) == 2 && thickness(2.0) == 3 && thickness(0.5) == 1);
    for (double scale : { 1.0, 1.15, 1.25, 1.5, 1.75, 2.0 })
        for (double o : { 0.0, 3.0, 17.0 / 3, -1204.0, 100.0 / 1.5 })
            for (int32_t w : { 1, 2, 3, 4, 5, 9, 60 }) for (int32_t h : { 1, 2, 4, 23 }) {
                const Paper p({ 7, 5, 7 + w, 5 + h }, scale, o, o / 2);
                const int64_t room = std::min(p.r - p.l, p.b - p.t);
                const int64_t line = room < 3 * thickness(scale) ? 1 : thickness(scale);
                CHECK(p.whole);
                CHECK(p.frame(room < 3 ? room : line));
            }
    // Cubase scrolls by whole device pixels and paints only what comes into sight: the frame has to have moved by as many
    for (double scale : { 1.25, 1.5, 1.75 }) {
        int other = 0;
        for (int row = 0; row < 40; ++row) for (int k = 0; k < 800; ++k) {
            const int32_t top = row * 46;
            const auto at = [&](double o) { return devicePixel(top, o, scale); };
            other += at(100 - k / scale) != at(100) - k || at(100 - k * (1 / scale)) != at(100) - k || at(double(float(100 - k / scale))) != at(100) - k;
        }
        CHECK(other == 0);
    }
    Line lines[4];
    CHECK(frameOf({ 5, 5, 5, 20 }, 1.5, 0, 0, lines) == 0 && frameOf({ 5, 20, 50, 5 }, 1.5, 0, 0, lines) == 0);
    // the same place in the window whatever part of it is painted: a scroll by whole device pixels moves the frame along with them
    CHECK(frameOf({ 0, 0, 100, 40 }, 1.5, 10, 20, lines) == 4 && std::fabs(lines[0].width * 1.5 - 2) < 1e-9 && std::fabs((lines[0].y0 + 20) * 1.5 - 31) < 1e-9);
}

void testService()
{
    auto& ids = arrange::g_arr.ids;
    std::string why;
    const auto* api = static_cast<const CuMarksApi*>(kMarksService.init(why));
    CHECK(api && api->abiVersion == CU_MARKS_API_VERSION && api->structSize == sizeof(CuMarksApi) && api->events && api->tracks && api->colors);
    const auto* self = reinterpret_cast<const CuHost*>(g_objects);
    arrange::Project project;
    arrange::findProject("one", project);
    for (int i = 0; i < 4; ++i) g_projectTracks.push_back(objectAt(g_objects[i]));
    const uint64_t a = arrange::giveId(objectAt(g_objects[10])), b = arrange::giveId(objectAt(g_objects[11])), c = arrange::giveId(objectAt(g_objects[12]));

    // nothing is hooked and nothing repainted for nothing
    marks::onProjectChanged();
    CHECK(g_eventRepaints == 0 && g_allRows == 0);
    CHECK(api->colors(self, CU_MARKS_EVENT_COLOR, CU_MARKS_TRACK_COLOR) == CU_MARKS_OK && api->events(self, nullptr, 0, CU_MARKS_REPLACE) == 0);
    const uint64_t none = 999999;
    CHECK(api->events(self, &none, 1, CU_MARKS_ADD) == 0 && g_installs == 0 && g_eventRepaints == 0);

    const uint64_t both[] = { a, none, b };
    CHECK(api->events(self, both, 3, CU_MARKS_ADD) == 2 && g_installs == 1 && g_eventRepaints == 1);
    CHECK(drawnEvent(10) == CU_MARKS_EVENT_COLOR && drawnEvent(11) == CU_MARKS_EVENT_COLOR && drawnEvent(12) == 0 && drawnRow(10) == 0);
    CHECK(api->events(self, both, 3, CU_MARKS_ADD) == 2 && g_eventRepaints == 1);                       // as it was

    // rows: only the ones that change are painted again
    const CuTrack two[] = { trackNo(1), trackNo(3) }, gone = trackNo(9);
    CHECK(api->tracks(self, two, 2, CU_MARKS_REPLACE) == 2 && g_installs == 2 && asSet(g_rows) == (Set{ g_objects[1].event, g_objects[3].event }));
    CHECK(drawnRow(1) == CU_MARKS_TRACK_COLOR && drawnRow(2) == 0 && api->tracks(self, &gone, 1, CU_MARKS_ADD) == 0);
    g_rows.clear();
    CHECK(api->tracks(self, two, 1, CU_MARKS_REMOVE) == 1 && asSet(g_rows) == Set{ g_objects[1].event } && drawnRow(1) == 0 && drawnRow(3) == CU_MARKS_TRACK_COLOR);

    // an event that is destroyed is not framed, nor is another one at its address; one that is only out of the project (its
    // object waits in the Undo) is framed again when it comes back
    ids.ended(objectAt(g_objects[10]));
    CHECK(drawnEvent(10) == 0 && drawnEvent(11) != 0);
    const uint64_t again = arrange::giveId(objectAt(g_objects[10]));
    CHECK(again != a && drawnEvent(10) == 0);
    CHECK(api->events(self, &again, 1, CU_MARKS_ADD) == 1 && drawnEvent(10) == CU_MARKS_EVENT_COLOR);

    // what lies on a track: pattern events too, but not what cannot have a frame
    const char* kinds[] = { "MMidiPartEvent", "MPatternEvent", "MSlurEvent", "MMidiPartEvent", "MAudioEvent", "MAudioPartEvent" };
    for (int i = 0; i < 6; ++i) g_class[20 + i] = kinds[i];
    uint64_t on[8] = {};
    CHECK(api->onTrack(trackNo(1), on, 8) == 3 && on[0] == ids.idOf(objectAt(g_objects[20])) && on[1] == ids.idOf(objectAt(g_objects[21])) && on[2] && !on[3]);
    CHECK(api->onTrack(trackNo(1), nullptr, 0) == 3 && api->onTrack(trackNo(3), on, 1) == 2 && on[0] == ids.idOf(objectAt(g_objects[24])) && on[1] == ids.idOf(objectAt(g_objects[21])));
    CHECK(api->onTrack(trackNo(1), on, -1) == CU_MARKS_BAD_ARG && api->onTrack(nullptr, on, 8) == CU_MARKS_BAD_ARG);
    CHECK(api->events(self, on + 1, 1, CU_MARKS_ADD) == 1 && drawnEvent(21) == CU_MARKS_EVENT_COLOR && api->events(self, on + 1, 1, CU_MARKS_REMOVE) == 1 && drawnEvent(21) == 0);

    // a second mod; one that goes takes its own along and no more
    g_caller = "two";
    CHECK(api->colors(self, 0xFF112233, 0) == CU_MARKS_OK && api->events(self, &c, 1, CU_MARKS_ADD) == 1 && api->tracks(self, two, 1, CU_MARKS_ADD) == 1);
    CHECK(drawnEvent(12) == 0xFF112233 && drawnRow(1) == 0 && drawnEvent(11) == CU_MARKS_EVENT_COLOR);
    int before = g_eventRepaints;
    kMarksService.onModDisconnect("two", false);
    CHECK(drawnEvent(12) == 0 && drawnEvent(11) != 0 && drawnRow(3) != 0 && g_eventRepaints == before + 1);
    g_caller = "one";

    // what is refused
    CHECK(api->events(self, nullptr, 1, CU_MARKS_ADD) == CU_MARKS_BAD_ARG && api->events(self, &b, -1, CU_MARKS_ADD) == CU_MARKS_BAD_ARG && api->events(self, &b, 1, 3) == CU_MARKS_BAD_ARG);
    g_ui = false;
    CHECK(api->events(self, &b, 1, CU_MARKS_ADD) == CU_MARKS_BAD_ARG && drawnEvent(11) == 0);
    g_ui = true;
    g_project = false;
    CHECK(api->events(self, &b, 1, CU_MARKS_REPLACE) == CU_MARKS_NO_PROJECT && drawnEvent(11) != 0);
    CHECK(api->events(self, nullptr, 0, CU_MARKS_REPLACE) == 0 && drawnEvent(11) == 0);                 // taking them away always works
    g_project = true;

    // another project: its ids are new, the old frames go
    CHECK(api->events(self, &b, 1, CU_MARKS_REPLACE) == 1 && drawnEvent(11) != 0);
    g_serial = 2;
    before = g_eventRepaints;
    CHECK(api->events(self, &b, 1, CU_MARKS_ADD) == 0 && drawnEvent(11) == 0 && g_eventRepaints == before + 1);

    // the core hears of the change: all is painted anew, also where nothing is marked any more
    CHECK(api->tracks(self, two, 1, CU_MARKS_REPLACE) == 1 && drawnRow(1) != 0);
    marks::onProjectChanged();
    CHECK(drawnRow(1) == 0 && g_eventRepaints == before + 2 && g_allRows == 1);
    marks::onProjectChanged();
    CHECK(g_eventRepaints == before + 3 && g_allRows == 2);

    const uint64_t d = arrange::giveId(objectAt(g_objects[13]));
    CHECK(api->events(self, &d, 1, CU_MARKS_ADD) == 1);
    g_broken = true;
    CHECK(api->events(self, &d, 1, CU_MARKS_ADD) == CU_MARKS_UNAVAILABLE && api->events(self, nullptr, 0, CU_MARKS_REPLACE) == 0);
    g_broken = false;
    CHECK(api->events(self, &d, 1, CU_MARKS_ADD) == 1 && drawnEvent(13) != 0);
    before = g_eventRepaints;
    kMarksService.onBeforeStopMods();
    CHECK(drawnEvent(13) == 0 && api->events(self, &d, 1, CU_MARKS_ADD) == CU_MARKS_UNAVAILABLE);
    kMarksService.onModDisconnect("one", false);
    marks::onProjectChanged();
    CHECK(g_eventRepaints == before);
}

} // namespace

int main()
{
    testMarks();
    testFrame();
    testService();
    std::printf("service_marks_selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
