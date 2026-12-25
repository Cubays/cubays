// Offline selftest for the pure half of the controllers of cubays.exp.arrange (service_arrange_controllers_logic.h): the
// values as Cubase keeps them, what may be written, what a range takes, and the content check with them. No Cubase.
#include <chrono>
#include <cstdio>
#include <string>
#include "service_arrange_content_logic.h"
#include "service_arrange_controllers_logic.h"

using namespace cucu::service::arrange::logic;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static CuArrController cc(int number, double at, int value, int channel = 0)
{
    CuArrController e{};
    e.kind = CU_ARR_CTL_CC;
    e.number = static_cast<uint16_t>(number);
    e.positionPpq = at;
    e.value = value;
    e.channel = static_cast<uint8_t>(channel);
    return e;
}
static CuArrController of(uint8_t kind, int value) { CuArrController e = cc(0, 1, value); e.kind = kind; return e; }

static void testValues()
{
    int bad = 0;
    for (int v = 0; v <= 127; ++v)
        for (uint32_t kind : { CU_ARR_CTL_CC, CU_ARR_CTL_AFTERTOUCH, CU_ARR_CTL_POLY_PRESSURE }) bad += valueOf(kind, exactOf(kind, v)) != v;
    CHECK(bad == 0);
    for (int v = -8192; v <= 8191; ++v) bad += valueOf(CU_ARR_CTL_PITCH_BEND, exactOf(CU_ARR_CTL_PITCH_BEND, v)) != v;
    CHECK(bad == 0);                                                      // all 14 bits come back
    CHECK(exactOf(CU_ARR_CTL_CC, 0) == 0 && exactOf(CU_ARR_CTL_CC, 64) == 0.5 && exactOf(CU_ARR_CTL_CC, 127) == 1);
    CHECK(exactOf(CU_ARR_CTL_PITCH_BEND, -8192) == 0 && exactOf(CU_ARR_CTL_PITCH_BEND, 0) == 0.5 && exactOf(CU_ARR_CTL_PITCH_BEND, 8191) == 1);
    CHECK(exactOf(CU_ARR_CTL_CC, 1) == 1 / 128.0 && exactOf(CU_ARR_CTL_PITCH_BEND, -8191) == 1 / 16384.0);
    CHECK(exactOf(CU_ARR_CTL_CC, 100) == 36 * (1.0 / 126) + 0.5 && exactOf(CU_ARR_CTL_PITCH_BEND, 5) == 5 * (1.0 / 16382) + 0.5);
    CHECK(valueOf(CU_ARR_CTL_CC, 0.3) == 38 && valueOf(CU_ARR_CTL_CC, 0.9999) == 127);
}

static void testChecks()
{
    auto status = [&](const CuArrController& e) { return checkController(e, 100, 3).status; };
    CHECK(status(cc(1, 4, 0)) == CU_ARR_OK && status(cc(127, 7.999, 127, 15)) == CU_ARR_OK);
    CHECK(checkController(cc(1, 4, 128), 100, 3).item == 3);
    CHECK(status(cc(1, 4, 128)) == CU_ARR_OUT_OF_RANGE && status(cc(1, 4, -1)) == CU_ARR_OUT_OF_RANGE);
    CHECK(status(cc(128, 4, 1)) == CU_ARR_OUT_OF_RANGE && status(cc(1, 4, 1, 16)) == CU_ARR_OUT_OF_RANGE);
    CHECK(status(cc(1, 0, 1)) == CU_ARR_OK && status(cc(1, 100, 1)) == CU_ARR_OK);                       // the project's limits
    CHECK(status(cc(1, -0.01, 1)) == CU_ARR_OUT_OF_RANGE && status(cc(1, 100.01, 1)) == CU_ARR_OUT_OF_RANGE);
    CHECK(status(cc(1, std::nan(""), 1)) == CU_ARR_BAD_ARG);
    CuArrController e = cc(1, 5, 1);
    for (int kind : { 0, 6, 255 }) { e.kind = static_cast<uint8_t>(kind); CHECK(status(e) == CU_ARR_BAD_ARG); }

    for (int v : { -8192, 0, 8191 }) { e = of(CU_ARR_CTL_PITCH_BEND, v); e.positionPpq = 5; CHECK(status(e) == CU_ARR_OK); }
    for (int v : { -8193, 8192 }) { e = of(CU_ARR_CTL_PITCH_BEND, v); e.positionPpq = 5; CHECK(status(e) == CU_ARR_OUT_OF_RANGE); }
    e = of(CU_ARR_CTL_PROGRAM, 128);
    e.positionPpq = 5;
    CHECK(status(e) == CU_ARR_OUT_OF_RANGE);
    e.flags = CU_ARR_CTL_EXACT;                                           // a program has no exact value: `value` counts
    CHECK(status(e) == CU_ARR_OUT_OF_RANGE);
    e = of(CU_ARR_CTL_AFTERTOUCH, 1);                                     // no number: what is in there does not matter
    e.number = 500;
    e.positionPpq = 5;
    CHECK(status(e) == CU_ARR_OK);

    e = cc(1, 5, 999);
    e.flags = CU_ARR_CTL_EXACT;
    for (double exact : { 0.0, 0.123, 1.0 }) { e.exact = exact; CHECK(status(e) == CU_ARR_OK); }
    for (double exact : { -0.01, 1.01, std::nan("") }) { e.exact = exact; CHECK(status(e) == CU_ARR_OUT_OF_RANGE); }

    e = cc(11, 5, 1);
    e.curveX = 7;                                                         // a step or a ramp: the numbers of a curve do not matter
    CHECK(status(e) == CU_ARR_OK);
    e.flags = CU_ARR_CTL_RAMP;
    CHECK(status(e) == CU_ARR_OK);
    e.flags = CU_ARR_CTL_CURVED;
    CHECK(status(e) == CU_ARR_OUT_OF_RANGE);
    auto curved = [&](float x, float y, float weight) { e.curveX = x; e.curveY = y; e.curveWeight = weight; return status(e); };
    CHECK(curved(0, 1, 1) == CU_ARR_OK && curved(1, 0, 0.01f) == CU_ARR_OK && curved(0.3f, 0.7f, 20) == CU_ARR_OK);
    CHECK(curved(0.5f, 0.5f, 0) == CU_ARR_OUT_OF_RANGE && curved(0.5f, -0.1f, 1) == CU_ARR_OUT_OF_RANGE && curved(0.5f, 1.1f, 1) == CU_ARR_OUT_OF_RANGE);
    CHECK(curved(std::nanf(""), 0.5f, 1) == CU_ARR_OUT_OF_RANGE && curved(0.5f, 0.5f, INFINITY) == CU_ARR_OUT_OF_RANGE);
    e = of(CU_ARR_CTL_PROGRAM, 5);
    e.positionPpq = 5;
    CHECK(status(e) == CU_ARR_OK);
    e.flags = CU_ARR_CTL_RAMP;
    CHECK(status(e) == CU_ARR_BAD_ARG);
}

static void testRanges()
{
    CuArrControllerRange r{ sizeof(CuArrControllerRange), CU_ARR_CTL_CC, 11, -1, 4, 8 };
    CHECK(checkRange(r).ok());
    CHECK(isIn(r, cc(11, 4, 1)) && isIn(r, cc(11, 7.99, 1, 5)) && !isIn(r, cc(11, 8, 1)) && !isIn(r, cc(11, 3.99, 1)) && !isIn(r, cc(1, 5, 1)));
    CHECK(isIn(r, cc(11, 4 - 1e-7, 1)) && !isIn(r, cc(11, 8 - 1e-7, 1)));   // the grid Cubase rounds to
    r.channel = 0;
    CHECK(isIn(r, cc(11, 5, 1)) && !isIn(r, cc(11, 5, 1, 1)));
    r.number = r.channel = -1;
    CHECK(isIn(r, cc(1, 5, 1, 3)) && !isIn(r, of(CU_ARR_CTL_PITCH_BEND, 1)));
    r.fromPpq = 0;
    r.kind = CU_ARR_CTL_PITCH_BEND;
    r.number = 7;                                                         // a pitch bend has no number: not looked at
    CHECK(isIn(r, of(CU_ARR_CTL_PITCH_BEND, 1)) && !isIn(r, cc(7, 1, 1)));
    r.kind = 0;
    r.number = -1;
    for (int kind = CU_ARR_CTL_CC; kind <= CU_ARR_CTL_PROGRAM; ++kind) CHECK(isIn(r, of(static_cast<uint8_t>(kind), 1)));
    r.kind = 6;
    CHECK(checkRange(r).status == CU_ARR_BAD_ARG);
    r.kind = 0;
    r.toPpq = -1;
    CHECK(checkRange(r).status == CU_ARR_BAD_ARG);
    r.toPpq = std::nan("");
    CHECK(checkRange(r).status == CU_ARR_BAD_ARG);
    r.toPpq = r.fromPpq;
    CHECK(checkRange(r).ok());                                            // an empty range takes nothing

    const CuArrController unsorted[] = { cc(1, 3, 1), cc(1, 1, 2), cc(1, 3, 3), cc(1, 0, 4) };
    CHECK((byPosition(unsorted, 4) == std::vector<int>{ 3, 1, 0, 2 }));   // the two at 3 keep their order
    CHECK(byPosition(nullptr, 0).empty());

    // Taken away and undone as Cubase does it: the last one taken comes back first, each behind those at its position.
    int at[] = { 1, 5, 5, 5, 9 };
    std::vector<void*> part;
    for (int& x : at) part.push_back(&x);
    const std::vector<void*> then = part;
    const std::vector<void*> taken = lastFirst(part, { part[0], part[1], part[2], part[3] });
    CHECK((taken == std::vector<void*>{ part[3], part[2], part[1], part[0] }));
    for (void* x : taken) part.erase(std::find(part.begin(), part.end(), x));
    for (auto it = taken.rbegin(); it != taken.rend(); ++it)
        part.insert(std::find_if(part.begin(), part.end(), [&](void* x) { return *static_cast<int*>(x) > *static_cast<int*>(*it); }), *it);
    CHECK(part == then);
}

// As service_arrange_content.cpp does it: first held against a new part, then also against what controllerList shows.
static void testContent()
{
    const std::string events = "/Node:MMidiPart/Events[]", at = events + ":MMidiController";
    auto part = [](const std::string& all) {
        return "<P><obj class=\"MMidiPart\" name=\"Node\"><list name=\"Events\" type=\"obj\">" + all + "</list></obj></P>";
    };
    auto controller = [](const char* more) { return std::string("<obj class=\"MMidiController\"><float name=\"Start\" value=\"9\"/>") + more + "</obj>"; };
    NewObject fresh{};
    CHECK(fresh.learn(part("")));
    std::string other;
    CHECK(fresh.firstOther(part(controller("")), other) && other == at);
    CHECK(fresh.learn("<Object><float name=\"Start\" value=\"0\"/><int name=\"Data2\" value=\"1\"/></Object>", at));
    for (const char* shown : { "/Start", "/Data1", "/Data2", "/Channel" }) fresh.ignore(at + shown);
    fresh.expect(at + "/Flags", "2");
    CHECK(fresh.firstOther(part(controller("") + controller("<int name=\"Data2\" value=\"77\"/><int name=\"Channel\" value=\"3\"/>")), other) && other.empty());
    CHECK(fresh.firstOther(part(controller("<int name=\"Flags\" value=\"2\"/>")), other) && other.empty());                 // muted: shown
    CHECK(fresh.firstOther(part(controller("<int name=\"Flags\" value=\"16\"/>")), other) && other == at + "/Flags = 16");
    CHECK(fresh.firstOther(part("<obj class=\"MMidiSysex\"/>"), other) && other == events + ":MMidiSysex");

    // A ramp and a curve, once they are shown too; anything else about the way to the next event is told.
    const std::string ramp = controller("<int name=\"CuTy\" value=\"1\"/>");
    const std::string curve = controller("<obj class=\"MParamEventCurveRationalBezier\" name=\"Curve\"><float name=\"x\" value=\"0.3\"/></obj>");
    CHECK(fresh.firstOther(part(controller("") + ramp), other) && other == at + "/CuTy");
    CHECK(fresh.firstOther(part(curve), other) && other == at + "/Curve:MParamEventCurveRationalBezier");
    CHECK(fresh.learn("<Object><int name=\"CuTy\" value=\"1\"/></Object>", at));
    CHECK(fresh.learn("<Object><obj class=\"MParamEventCurveRationalBezier\" name=\"Curve\"><float name=\"x\" value=\"0.5\"/></obj></Object>", at));
    fresh.ignore(at + "/Curve:MParamEventCurveRationalBezier/x");
    CHECK(fresh.firstOther(part(controller("") + ramp + curve), other) && other.empty());
    CHECK(fresh.firstOther(part(controller("<int name=\"CuTy\" value=\"3\"/>")), other) && other == at + "/CuTy = 3");
    CHECK(fresh.firstOther(part(controller("<obj class=\"MOtherCurve\" name=\"Curve\"/>")), other) && other == at + "/Curve:MOtherCurve");

    const std::string expression = "<obj class=\"MMidiNote\"><obj class=\"MArticulationProvider\" name=\"Node\"/></obj>";
    CHECK(countOf(part(expression + "<obj class=\"MMidiNote\"/>" + expression), ":MMidiNote/Node:MArticulationProvider") == 2);
    CHECK(countOf(part(controller("")), ":MMidiNote/Node:MArticulationProvider") == 0 && countOf("<P>", "x") == -1);
}

// Everything but Cubase for one long call. Printed, and only a limit no computer misses: it is no place for a race.
static void testTime()
{
    for (int count : { 2000, CU_ARR_CONTROLLERS_MAX }) {
        std::vector<CuArrController> events;
        for (int i = 0; i < count; ++i) events.push_back(cc(11, 4.0 * ((i * 7919) % count) / count, i % 128));
        const CuArrControllerRange range{ sizeof range, CU_ARR_CTL_CC, 11, -1, 1, 3 };
        const auto t0 = std::chrono::steady_clock::now();
        int bad = 0, in = 0;
        double sum = 0;
        for (int i = 0; i < count; ++i) {
            bad += !checkController(events[static_cast<size_t>(i)], 4, i).ok();
            in += isIn(range, events[static_cast<size_t>(i)]);
            sum += exactOf(CU_ARR_CTL_CC, events[static_cast<size_t>(i)].value);
        }
        const std::vector<int> order = byPosition(events.data(), count);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        CHECK(bad == 0 && in == count / 2 && sum > 0 && order.size() == events.size() && ms < 1000);
        std::printf("  %d controllers checked, matched and sorted in %.2f ms\n", count, ms);
    }
}

int main()
{
    testValues();
    testChecks();
    testRanges();
    testContent();
    testTime();
    std::printf("service_arrange_controllers selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
