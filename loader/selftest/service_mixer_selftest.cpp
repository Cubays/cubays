// Offline selftest for core service "cubays.exp.mixer" v1 pure logic (service_mixer_logic.h): units and ranges, numbers as
// they are read, text both ways (and the text that must be refused), what a solo does to a mute, whether automation lets
// a value stay, the refusals and the order of one set, and which project an id was given for. No Cubase.
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <cubays/service_mixer.h>
#include "service_abi_logic.h"
#include "service_mixer_logic.h"

using namespace cucu::service::mixer::logic;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static constexpr double kTop = 12.0411;

static void testUnitsAndRanges()
{
    CHECK(scaleOf(CU_MIX_VOLUME, false) == Scale::Db && scaleOf(CU_MIX_VOLUME, true) == Scale::MidiVolume);
    CHECK(scaleOf(CU_MIX_PAN, false) == Scale::Pan && scaleOf(CU_MIX_PAN, true) == Scale::MidiPan);
    CHECK(scaleOf(CU_MIX_MUTE, true) == Scale::Switch && scaleOf(CU_MIX_SOLO, false) == Scale::Switch);
    CHECK(unitOf(Scale::Db) == CU_MIX_UNIT_DB && unitOf(Scale::Pan) == CU_MIX_UNIT_PAN && unitOf(Scale::Switch) == CU_MIX_UNIT_SWITCH);
    CHECK(unitOf(Scale::MidiVolume) == CU_MIX_UNIT_MIDI && unitOf(Scale::MidiPan) == CU_MIX_UNIT_MIDI);

    CHECK(oneValue(CU_MIX_VOLUME) && oneValue(CU_MIX_SOLO));
    CHECK(!oneValue(0) && !oneValue(CU_MIX_VOLUME | CU_MIX_PAN) && !oneValue(1u << 4));

    // Volume: the silence or -120 dB to the top, nothing between.
    CHECK(settable(Scale::Db, CU_MIX_SILENCE_DB, kTop) && settable(Scale::Db, -120, kTop) && settable(Scale::Db, kTop, kTop));
    CHECK(!settable(Scale::Db, -120.01, kTop) && !settable(Scale::Db, -254, kTop) && !settable(Scale::Db, -256, kTop));
    CHECK(!settable(Scale::Db, 12.05, kTop) && settable(Scale::Db, 6.02, 6.0205) && !settable(Scale::Db, 6.03, 6.0205));
    CHECK(settable(Scale::Pan, -100, 0) && settable(Scale::Pan, 12.5, 0) && !settable(Scale::Pan, 100.01, 0));
    CHECK(settable(Scale::MidiVolume, -1, 0) && settable(Scale::MidiVolume, 127, 0) && !settable(Scale::MidiVolume, 128, 0));
    CHECK(!settable(Scale::MidiVolume, 63.5, 0) && !settable(Scale::MidiPan, -65, 0) && settable(Scale::MidiPan, 63, 0));
    CHECK(settable(Scale::Switch, 1, 0) && !settable(Scale::Switch, 2, 0) && !settable(Scale::Switch, 0.5, 0) && !settable(Scale::Switch, -1, 0));
    const double nan = std::numeric_limits<double>::quiet_NaN(), inf = std::numeric_limits<double>::infinity();
    for (Scale s : { Scale::Db, Scale::Pan, Scale::MidiVolume, Scale::MidiPan, Scale::Switch })
        CHECK(!settable(s, nan, kTop) && !settable(s, inf, kTop) && !settable(s, -inf, kTop));
    CHECK(isOff(Scale::MidiVolume, -1) && isOff(Scale::MidiPan, -64) && !isOff(Scale::MidiVolume, 0) && !isOff(Scale::Pan, -64));
}

static void testNumbers()
{
    // What is set reads back, through the float Cubase keeps the gain in.
    for (int i = -9000; i <= 1204; ++i) {
        const double db = i / 100.0;
        const double read = dbOfGain((float)gainOfDb(db));
        if (std::fabs(read - db) > 1e-9) { CHECK(read == db); break; }
    }
    CHECK(dbOfGain(0) == CU_MIX_SILENCE_DB && dbOfGain(1) == 0 && gainOfDb(CU_MIX_SILENCE_DB) == 0);
    CHECK(topDb(12.0411998) == 12.0411 && topDb(6.0205999) == 6.0205);

    for (int p = -100; p <= 100; ++p) {
        const double read = panOfNorm((float)normOfPan(p));
        if (read != p) { CHECK(read == p); break; }
    }
    CHECK(panOfNorm(0.27) == -46 && normOfPan(-100) == 0 && normOfPan(100) == 1 && normOfPan(0) == 0.5);
    CHECK(!std::signbit(panOfNorm(0.4999999)));

    for (int v = -1; v <= 127; ++v)
        if (wholeOfNorm(Scale::MidiVolume, normOfWhole(Scale::MidiVolume, v)) != v) { CHECK(!"MIDI volume"); break; }
    for (int v = -64; v <= 63; ++v)
        if (wholeOfNorm(Scale::MidiPan, normOfWhole(Scale::MidiPan, v)) != v) { CHECK(!"MIDI pan"); break; }
    CHECK(normOfWhole(Scale::Switch, 1) == 1 && wholeOfNorm(Scale::Switch, 0) == 0);

    CHECK(same(Scale::Db, -8, -8.0001) && !same(Scale::Db, -8, -8.01) && !same(Scale::Db, -8, CU_MIX_SILENCE_DB));
    CHECK(same(Scale::Db, CU_MIX_SILENCE_DB, CU_MIX_SILENCE_DB) && !same(Scale::Db, CU_MIX_SILENCE_DB, -120));
    // Below -90 the fader law is coarser; -120 is written so that Cubase does not take it for silence.
    CHECK(same(Scale::Db, -90.01, -89.9836) && !same(Scale::Db, -90, -89.9836) && !same(Scale::Db, -95, -95.05));
    CHECK(std::fabs(aimAt(-95, -95.02) + 94.98) < 1e-9 && aimAt(-120, -120) > -120 && aimAt(-120, -119.99) > -120);
    CHECK(dbOfGain((float)gainOfDb(aimAt(-120, -120))) >= kQuietestDb && same(Scale::Db, -120, aimAt(-120, -120)));
    CHECK(same(Scale::Pan, 12.5, 12.51) && !same(Scale::Pan, 12, 13));
    CHECK(same(Scale::MidiVolume, 100, 100) && !same(Scale::MidiVolume, 100, 101) && !same(Scale::Switch, 0, 1));
}

static void testFormat()
{
    CHECK(format(Scale::Db, -6.3) == "-6.30" && format(Scale::Db, 0) == "0.00" && format(Scale::Db, 3) == "3.00");
    CHECK(format(Scale::Db, -10) == "-10.00" && format(Scale::Db, -10.5) == "-10.5" && format(Scale::Db, CU_MIX_SILENCE_DB) == "-oo");
    CHECK(format(Scale::Pan, -46) == "L46" && format(Scale::Pan, 0) == "C" && format(Scale::Pan, 23) == "R23");
    CHECK(format(Scale::Pan, -100) == "L" && format(Scale::Pan, 100) == "R" && format(Scale::Pan, 0.3) == "C");
    CHECK(format(Scale::MidiVolume, 100) == "100" && format(Scale::MidiVolume, -1) == "Off" && format(Scale::MidiVolume, 0) == "0");
    CHECK(format(Scale::MidiPan, -20) == "-20" && format(Scale::MidiPan, -64) == "Off");
    CHECK(format(Scale::Switch, 1) == "On" && format(Scale::Switch, 0) == "Off");
}

static bool reads(Scale s, const char* text, double want)
{
    double v = 4711;
    return parse(s, text, v) && v == want;
}

static void testParse()
{
    CHECK(reads(Scale::Db, "-8", -8) && reads(Scale::Db, "-8 dB", -8) && reads(Scale::Db, "-8dB", -8) && reads(Scale::Db, " -6,3 ", -6.3));
    CHECK(reads(Scale::Db, "+3", 3) && reads(Scale::Db, "0", 0) && reads(Scale::Db, "-0", 0) && reads(Scale::Db, ".5", 0.5));
    CHECK(reads(Scale::Db, "-oo", CU_MIX_SILENCE_DB) && reads(Scale::Db, "-inf", CU_MIX_SILENCE_DB) && reads(Scale::Db, "-INF dB", CU_MIX_SILENCE_DB));
    CHECK(reads(Scale::Db, "\xE2\x88\x92" "6.30", -6.3) && reads(Scale::Db, "-\xE2\x88\x9E", CU_MIX_SILENCE_DB));
    CHECK(reads(Scale::Pan, "L46", -46) && reads(Scale::Pan, "l 46", -46) && reads(Scale::Pan, "R 23", 23) && reads(Scale::Pan, "C", 0));
    CHECK(reads(Scale::Pan, "-46", -46) && reads(Scale::Pan, "L", -100) && reads(Scale::Pan, "R", 100) && reads(Scale::Pan, "L0", 0));
    CHECK(reads(Scale::MidiVolume, "100", 100) && reads(Scale::MidiVolume, "off", -1) && reads(Scale::MidiPan, "-20", -20) &&
          reads(Scale::MidiPan, "Off", -64));
    CHECK(reads(Scale::Switch, "On", 1) && reads(Scale::Switch, "0", 0) && reads(Scale::Switch, "OFF", 0));

    // What Cubase's own text setter guesses at ("abc" became -oo, "xyz" hard right) is refused, and *out stays.
    const char* const bad[] = { "abc", "xyz", "", " ", "-", "+", ".", "--8", "-8-", "8 8", "1e2", "0x10", "nan", "inf", "8 dBx",
                                "dB", "1.2.3", "-8 %", "12345678901234567890", "-8\n" };
    for (const char* t : bad) {
        for (Scale s : { Scale::Db, Scale::Pan, Scale::MidiVolume, Scale::MidiPan, Scale::Switch }) {
            double v = 4711;
            if (parse(s, t, v) || v != 4711) { std::printf("accepted: \"%s\"\n", t); CHECK(!"bad text"); }
        }
    }
    double v = 4711;
    CHECK(!parse(Scale::Db, "L46", v) && !parse(Scale::Pan, "-8 dB", v) && !parse(Scale::Pan, "L-46", v) && !parse(Scale::Pan, "LR", v));
    CHECK(!parse(Scale::Pan, "-oo", v) && !parse(Scale::MidiVolume, "-oo", v) && !parse(Scale::Switch, "2", v) && v == 4711);

    // What is shown can be typed.
    for (double db : { -6.3, 0.0, 12.04, -10.5, -99.9, CU_MIX_SILENCE_DB }) CHECK(reads(Scale::Db, format(Scale::Db, db).c_str(), db));
    for (int p : { -100, -46, 0, 1, 100 }) CHECK(reads(Scale::Pan, format(Scale::Pan, p).c_str(), p));
    for (int m : { -64, -63, 0, 63 }) CHECK(reads(Scale::MidiPan, format(Scale::MidiPan, m).c_str(), m));
}

static void testSolo()
{
    // Nothing soloed: the mute is the owner's.
    CuMixSoloState s = soloFacts(0, { false, true, false, false }, false);
    CHECK(s.mutedNow && s.ownMute && !s.mutedBySolo && s.muteSettable && s.soloedChannels == 0);
    // Another channel soloed: this one is muted by the solo ...
    s = soloFacts(1, { false, true, false, false }, false);
    CHECK(s.mutedNow && !s.ownMute && s.mutedBySolo && !s.muteSettable && !s.soloed);
    // ... or was muted before.
    s = soloFacts(1, { false, true, true, false }, false);
    CHECK(s.mutedNow && s.ownMute && !s.mutedBySolo && !s.muteSettable);
    // The soloed one, muted before: heard now, its own mute is kept.
    s = soloFacts(1, { true, false, true, false }, false);
    CHECK(s.soloed && !s.mutedNow && s.ownMute && !s.mutedBySolo && !s.muteSettable);
    // Solo Defeat, and a channel Cubase keeps out: the mute is the owner's.
    s = soloFacts(2, { false, true, false, true }, false);
    CHECK(s.soloDefeated && s.ownMute && !s.mutedBySolo && s.muteSettable);
    s = soloFacts(2, { false, false, false, false }, true);
    CHECK(s.soloDefeated && !s.ownMute && s.muteSettable);
    // A VCA fader the owner muted, which Cubase never sets aside: its mute is the owner's. With channels of its own it would
    // write on them, so not while a solo is on.
    s = soloFacts(2, { false, true, false, false }, true, true);
    CHECK(s.mutedNow && s.ownMute && !s.mutedBySolo && !s.muteSettable);
    s = soloFacts(2, { false, true, false, false }, true, false);
    CHECK(s.ownMute && !s.mutedBySolo && s.muteSettable);
    CHECK(soloFacts(0, { false, true, false, false }, true, true).muteSettable && soloFacts(0, { false, false, false, false }, false, true).muteSettable);

    CHECK(holds(false, 5) == 1 && holds(true, 0) == 1 && holds(true, 1) == 0 && holds(true, -1) == -1 && holds(false, -1) == 1);
}

static CuMixEdit edit(uint32_t which, double volume = 0, double pan = 0, int mute = 0, int solo = 0, uint32_t flags = 0)
{
    return { sizeof(CuMixEdit), which, volume, pan, mute, solo, flags, 0 };
}

static void testCheck()
{
    Facts f;
    f.has = kAllValues;
    f.maxDb = kTop;
    f.solo = soloFacts(0, { false, false, false, false }, false);
    uint32_t refused = 99;
    CHECK(check(edit(CU_MIX_VOLUME, -8), f, refused) == CU_MIX_OK && refused == 0);
    CHECK(check(edit(kAllValues, -8, 20, 1, 1), f, refused) == CU_MIX_OK && refused == 0);
    CHECK(check(edit(0), f, refused) == CU_MIX_BAD_ARG && refused == 0);
    CHECK(check(edit(1u << 4), f, refused) == CU_MIX_BAD_ARG && check(edit(CU_MIX_PAN, 0, 0, 0, 0, 2), f, refused) == CU_MIX_BAD_ARG);
    // One bad value refuses all; a field that is not asked for is not looked at.
    CHECK(check(edit(CU_MIX_VOLUME | CU_MIX_PAN, -8, 101), f, refused) == CU_MIX_OUT_OF_RANGE && refused == CU_MIX_PAN);
    CHECK(check(edit(CU_MIX_VOLUME, 13), f, refused) == CU_MIX_OUT_OF_RANGE && refused == CU_MIX_VOLUME);
    CHECK(check(edit(CU_MIX_VOLUME, -8, 101, 7, 7), f, refused) == CU_MIX_OK);
    CHECK(check(edit(CU_MIX_MUTE, 0, 0, 2), f, refused) == CU_MIX_OUT_OF_RANGE && refused == CU_MIX_MUTE);

    Facts m = f;
    m.midi = true;
    CHECK(check(edit(CU_MIX_VOLUME, 100), m, refused) == CU_MIX_OK && check(edit(CU_MIX_VOLUME, -8), m, refused) == CU_MIX_OUT_OF_RANGE);

    Facts n = f;
    n.has = CU_MIX_VOLUME | CU_MIX_MUTE;
    CHECK(check(edit(CU_MIX_VOLUME | CU_MIX_PAN, -8), n, refused) == CU_MIX_NO_VALUE && refused == CU_MIX_PAN);
    n.otherPanner = true;   // it has a panner, but not one with a single position
    CHECK(check(edit(CU_MIX_VOLUME | CU_MIX_PAN, -8), n, refused) == CU_MIX_OTHER_PANNER && refused == CU_MIX_PAN);
    CHECK(check(edit(CU_MIX_SOLO), n, refused) == CU_MIX_NO_VALUE && check(edit(CU_MIX_VOLUME, -8), n, refused) == CU_MIX_OK);

    Facts b = f;
    b.busy = CU_MIX_VOLUME;
    CHECK(check(edit(CU_MIX_VOLUME, -8), b, refused) == CU_MIX_BUSY && refused == CU_MIX_VOLUME);
    CHECK(check(edit(CU_MIX_PAN), b, refused) == CU_MIX_OK);
    // A linked control held on another channel: only suspending the links would harm it.
    Facts h = f;
    h.linkHeld = true;
    CHECK(check(edit(CU_MIX_PAN), h, refused) == CU_MIX_OK);
    CHECK(check(edit(CU_MIX_PAN, 0, 5, 0, 0, CU_MIX_ONLY_THIS), h, refused) == CU_MIX_BUSY && refused == 0);
    CHECK(check(edit(CU_MIX_PAN, 0, 101, 0, 0, CU_MIX_ONLY_THIS), h, refused) == CU_MIX_OUT_OF_RANGE && refused == CU_MIX_PAN);

    Facts v = f;
    v.leads = CU_MIX_VOLUME | CU_MIX_MUTE | CU_MIX_SOLO;
    CHECK(check(edit(CU_MIX_VOLUME, -8), v, refused) == CU_MIX_OK);
    CHECK(check(edit(CU_MIX_VOLUME, -8, 0, 0, 0, CU_MIX_ONLY_THIS), v, refused) == CU_MIX_LINKED && refused == CU_MIX_VOLUME);
    CHECK(check(edit(CU_MIX_PAN, 0, 5, 0, 0, CU_MIX_ONLY_THIS), v, refused) == CU_MIX_OK);

    // A mute while something is soloed.
    Facts s = f;
    s.solo = soloFacts(1, { false, true, false, false }, false);
    CHECK(check(edit(CU_MIX_MUTE, 0, 0, 1), s, refused) == CU_MIX_SOLO_ACTIVE && refused == CU_MIX_MUTE);
    CHECK(check(edit(CU_MIX_MUTE, 0, 0, 0), s, refused) == CU_MIX_SOLO_ACTIVE);
    CHECK(check(edit(CU_MIX_VOLUME, -8), s, refused) == CU_MIX_OK);
    s.solo = soloFacts(1, { false, true, true, false }, false);        // muted by the owner too: nothing to do
    CHECK(check(edit(CU_MIX_MUTE, 0, 0, 1), s, refused) == CU_MIX_OK && check(edit(CU_MIX_MUTE, 0, 0, 0), s, refused) == CU_MIX_SOLO_ACTIVE);
    s.solo = soloFacts(3, { true, false, false, false }, false);       // its solo ends in the same call (3: Cubase counts the output too)
    CHECK(check(edit(CU_MIX_MUTE | CU_MIX_SOLO, 0, 0, 1, 0), s, refused) == CU_MIX_OK);
    CHECK(check(edit(CU_MIX_MUTE | CU_MIX_SOLO, 0, 0, 1, 1), s, refused) == CU_MIX_SOLO_ACTIVE);
    // Right before the mute is written: only when no solo is left, and only when it changes something.
    CHECK(muteStep(1, soloFacts(0, { false, false, false, false }, false)) && !muteStep(0, soloFacts(0, { false, false, false, false }, false)));
    CHECK(muteStep(0, soloFacts(0, { false, true, false, false }, false)));
    CHECK(!muteStep(0, soloFacts(3, { false, true, false, false }, false)) && !muteStep(1, soloFacts(3, { false, true, false, false }, false)));
    CHECK(muteStep(1, soloFacts(3, { false, false, false, true }, false)));      // Solo Defeat: the solo leaves its mute alone
}

static void testPlan()
{
    Plan p = plan(edit(kAllValues, 0, 0, 1, 0));
    CHECK(p.count == 4 && p.step[0] == CU_MIX_SOLO && p.step[3] == CU_MIX_MUTE);
    p = plan(edit(kAllValues, 0, 0, 1, 1));
    CHECK(p.count == 4 && p.step[0] == CU_MIX_VOLUME && p.step[2] == CU_MIX_MUTE && p.step[3] == CU_MIX_SOLO);
    p = plan(edit(CU_MIX_PAN));
    CHECK(p.count == 1 && p.step[0] == CU_MIX_PAN);
}

static void testOrigins()
{
    Origins o;
    int one = 0, two = 0;
    CHECK(o.missing(5, &one) == CU_MIX_GONE);
    o.note(5, &one);
    CHECK(o.missing(5, &one) == CU_MIX_GONE && o.missing(5, &two) == CU_MIX_OTHER_PROJECT && o.missing(5, nullptr) == CU_MIX_OTHER_PROJECT);
    for (uint64_t i = 0; i < Origins::kMax + 10; ++i) o.note(100 + i, &one);
    CHECK(o.size() <= Origins::kMax);
}

// CuMixChannelInfo grew by leadsValues: a mod built before that gets its 24 bytes and not one more.
static void testGrownInfo()
{
    CuMixChannelInfo full{};
    full.linkedValues = CU_MIX_VOLUME;
    full.leadsValues = CU_MIX_MUTE;
    CuMixChannelInfo out{};
    out.structSize = kChannelInfoV1;
    out.leadsValues = 77;
    CHECK(cucu::service::abi::sizeOk(&out, kChannelInfoV1));
    cucu::service::abi::copyOut(&out, full);
    CHECK(out.structSize == kChannelInfoV1 && out.linkedValues == CU_MIX_VOLUME && out.leadsValues == 77);
    out.structSize = sizeof out;
    cucu::service::abi::copyOut(&out, full);
    CHECK(out.leadsValues == CU_MIX_MUTE);
}

int main()
{
    testGrownInfo();
    testUnitsAndRanges();
    testNumbers();
    testFormat();
    testParse();
    testSolo();
    testCheck();
    testPlan();
    testOrigins();
    std::printf("service_mixer selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
