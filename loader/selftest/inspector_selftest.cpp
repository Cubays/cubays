// Offline selftest of the track Inspector section logic (inspector_logic.cpp). No Cubase. Exit code 0 = all passed.
#include <cmath>
#include <cstdio>
#include <string>
#include <cubays/cubays.h>
#include "inspector_logic.h"

using namespace cucu::inspector;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

int main()
{
    // ids
    CHECK(validId("MyMod.Section_1-a"));
    CHECK(!validId(nullptr) && !validId("") && !validId("a b") && !validId("a:b") && !validId("a/b"));
    CHECK(validId(std::string(64, 'x').c_str()) && !validId(std::string(65, 'x').c_str()));

    // height
    CHECK(bodyHeight(0.f) == kDefaultHeight && bodyHeight(-5.f) == kDefaultHeight && bodyHeight(NAN) == kDefaultHeight);
    CHECK(bodyHeight(90.4f) == 90 && bodyHeight(90.5f) == 91 && bodyHeight(3.f) == kMinHeight);
    CHECK(bodyHeight(1e9f) == kMaxHeight && bodyHeight(INFINITY) == kMaxHeight);
    CHECK(attachHeight(90) == 88 && attachHeight(96) == 96 && attachHeight(8) == 8 && attachHeight(7) == 8);
    // a multiple of 8 DIPs round-trips through pixels at every 12.5 % scale step (100 % .. 300 %)
    for (int step = 8; step <= 24; ++step) {
        double s = step / 8.0;
        for (int h = kMinHeight; h <= 400; ++h) {
            int a = attachHeight(h);
            CHECK((int)std::floor((int)(a * s) / s) == a);
        }
    }
    CHECK(kAttachWidth % 8 == 0);

    // track-type conditions
    CHECK(trackTypeCondition(0).empty() && trackTypeCondition(kAllTrackTypes).empty() && trackTypeCondition(~0u).empty());
    CHECK(trackTypeCondition(CU_TRACK_AUDIO) == "trackController/trackType:Audio");
    CHECK(trackTypeCondition(CU_TRACK_AUDIO | CU_TRACK_FX) ==
          "trackController/trackType:Audio OR trackController/trackType:Effect");
    CHECK(trackTypeCondition(CU_TRACK_MIDI | CU_TRACK_INSTRUMENT | CU_TRACK_FOLDER) ==
          "trackController/trackType:Instrument OR trackController/trackType:Midi OR trackController/trackType:Folder");
    // OTHER: everything but the named types left out
    CHECK(trackTypeCondition(CU_TRACK_OTHER) ==
          "NOT trackController/trackType:Audio AND NOT trackController/trackType:Instrument AND "
          "NOT trackController/trackType:Midi AND NOT trackController/trackType:Sampler AND "
          "NOT trackController/trackType:Drum AND NOT trackController/trackType:Group AND "
          "NOT trackController/trackType:Effect AND NOT trackController/trackType:VCA AND "
          "NOT trackController/trackType:Folder");
    CHECK(trackTypeCondition(kAllTrackTypes & ~CU_TRACK_MIDI) == "NOT trackController/trackType:Midi");
    CHECK(std::string(trackTypeName(CU_TRACK_GROUP)) == "Group" && !trackTypeName(CU_TRACK_OTHER) && !trackTypeName(3));

    std::printf("inspector selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
