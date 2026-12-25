// Offline selftest for core service "cubays.exp.modulation" v1 pure logic (service_modulation_logic.h). No Cubase.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <thread>
#include "modulated_setting_logic.h"
#include "service_modulation_logic.h"

using namespace cucu::service::modulation::logic;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void testTargets()
{
    CHECK(targetOk({ 5, CU_MODULATION_PARAMETER, 0 }) && targetOk({ 5, CU_MODULATION_PARAMETER, 77 }) && targetOk({ 5, CU_MODULATION_SEND_LEVEL, 3 }));
    CHECK(targetOk({ 5, CU_MODULATION_VOLUME, 0 }) && targetOk({ 5, CU_MODULATION_PAN, 0 }) && targetOk({ 5, CU_MODULATION_OTHER, 0x1000 }));
    CHECK(!targetOk({ 0, CU_MODULATION_VOLUME, 0 }) && !targetOk({ 5, CU_MODULATION_VOLUME, 1 }) && !targetOk({ 5, CU_MODULATION_PAN, 1 }));
    CHECK(!targetOk({ 5, 0, 0 }) && !targetOk({ 5, CU_MODULATION_OTHER + 1, 0 }));
}

static void testSettings()
{
    const auto with = [](double depth, int32_t polarity, int32_t on) {
        CuModulation m{};
        m.depth = depth;
        m.polarity = polarity;
        m.on = on;
        return checkSettings(m);
    };
    CHECK(with(-1, CU_MOD_BIPOLAR, 1) == CU_CHAIN_OK && with(1, CU_MOD_UNIPOLAR, 0) == CU_CHAIN_OK && with(0, 0, 0) == CU_CHAIN_OK);
    CHECK(with(1.01, 0, 1) == CU_CHAIN_OUT_OF_RANGE && with(-1.01, 0, 1) == CU_CHAIN_OUT_OF_RANGE && with(std::nan(""), 0, 1) == CU_CHAIN_OUT_OF_RANGE);
    CHECK(with(0.5, 2, 1) == CU_CHAIN_OUT_OF_RANGE && with(0.5, -1, 1) == CU_CHAIN_OUT_OF_RANGE && with(0.5, 0, 2) == CU_CHAIN_OUT_OF_RANGE);
    const Settings a{ 0.5, 0, true }, off{ 0.5, 0, false }, other{ 0.25, 0, true }, one{ 0.5, 1, true };
    CHECK(same(a, a) && !same(a, off) && sameCurve(a, off) && !sameCurve(a, other) && !sameCurve(a, one));
}

static void testAnswers()
{
    CHECK(statusOf(6) == CU_CHAIN_OK && statusOf(1) == CU_MODULATION_EXISTS && statusOf(2) == CU_MODULATION_OTHER_TRACK);
    for (int answer : { 0, 3, 5 }) CHECK(statusOf(answer) == CU_MODULATION_NOT_POSSIBLE);
    for (int answer : { -1, 4, 7 }) CHECK(statusOf(answer) == CU_CHAIN_UNKNOWN);
    CHECK(decibels(-255) == CU_CHAIN_SILENCE_DB && decibels(-1000) == CU_CHAIN_SILENCE_DB && decibels(-10.00004) == -10.0);
}

// A queue as Cubase's, for one writer, and two that write: no entry may have the key of one and the number of the other.
static void testOneAtATime()
{
    struct Entry { volatile int64_t key; volatile double value; };
    constexpr uint32_t kRoom = 1024;
    static Entry queue[kRoom];
    std::atomic<uint32_t> head{ 0 }, tail{ 0 }, over{ 0 };
    cucu::modulated_setting::OneAtATime one{ 1 << 30 };
    const auto writer = [&](int64_t key, double value) {
        for (int i = 0; i < 300000; ++i)
            while (!one.run([&] {
                const uint32_t at = head.load(std::memory_order_relaxed), next = (at + 1) % kRoom;
                if (next == tail.load(std::memory_order_acquire)) return false;
                queue[at].key = key;
                queue[at].value = value;
                head.store(next, std::memory_order_release);
                return true;
            })) std::this_thread::yield();
        ++over;
    };
    std::thread a(writer, 1, -3.0), b(writer, 2, 1.0);
    int taken = 0, crossed = 0;
    for (bool last = false;; ) {
        last = over == 2;
        for (uint32_t t = tail; t != head.load(std::memory_order_acquire); tail.store(t = (t + 1) % kRoom, std::memory_order_release), ++taken)
            crossed += queue[t].value != (queue[t].key == 1 ? -3.0 : 1.0);
        if (last) break;
    }
    a.join();
    b.join();
    CHECK(crossed == 0 && taken == 600000);
}

int main()
{
    testOneAtATime();
    testTargets();
    testSettings();
    testAnswers();
    std::printf("cubays.exp.modulation selftest: %d checks, %d failed\n", g_run, g_fail);
    return g_fail != 0;
}
