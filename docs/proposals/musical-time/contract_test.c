/* GPL version 3 with the additional permissions in LICENSE-EXCEPTION.
 * Offline contract test. No DAW, project, plug-in or input device needed. */
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Failed at line %d: %s\n", __LINE__, #x); return 1; } } while (0)
#include "service_musical_time.h"

static CuHost host;
static CuMusicalTimeApi table;
static const void* service(const CuHost* h, const char* name, uint32_t version)
{
    return h == &host && !strcmp(name, CU_SVC_MUSICAL_TIME_NAME) &&
           version == CU_MUSICAL_TIME_API_VERSION ? &table : NULL;
}

#include <math.h>

/* Illustrative step map, no host calls. The third segment keeps the same
   tempo while changing beat length. */
typedef struct Segment {
    double startSeconds, startTicks, bpm;
    uint32_t firstBar, beats, denominator;
} Segment;
static const Segment map[] = {
    {0.,    0., 120., 1, 4, 4},
    {4., 3840.,  60., 3, 3, 4},
    {7., 5280.,  60., 4, 6, 8}
};
static uint64_t revision = 1;
static int hasRamp;
static int clockSnapshot(const CuHost* h, CuMusicClock* out)
{
    if (h != &host || !out || out->structSize < sizeof(*out)) return CU_MUSIC_INVALID;
    out->revision = revision;
    out->reserved = 0;
    return CU_MUSIC_OK;
}

static int convert(const CuHost* h, const CuMusicClock* clock, const CuMusicPosition* p,
                   uint32_t unit, CuMusicPosition* out)
{
    const Segment* m = &map[0];
    size_t i;
    double ticks, width;
    CuMusicPosition result = {sizeof(result), unit, 0, 0, 0.0};
    if (h != &host || !clock || clock->structSize < sizeof(*clock) || clock->reserved ||
        !clock->revision || !cuMusicValid(p) || !out || out->structSize < sizeof(*out) ||
        unit < CU_MUSIC_SECONDS || unit > CU_MUSIC_BARS) return CU_MUSIC_INVALID;
    if (clock->revision != revision) return CU_MUSIC_STALE;
    if (hasRamp) return CU_MUSIC_UNAVAILABLE;
    for (i = 1; i < sizeof(map) / sizeof(map[0]); ++i) {
        if (p->unit == CU_MUSIC_BARS ? p->bar < map[i].firstBar :
            p->value < (p->unit == CU_MUSIC_SECONDS ? map[i].startSeconds : map[i].startTicks))
            break;
        m = &map[i];
    }
    width = 4.0 * CU_MUSIC_PPQ / m->denominator;
    if (p->unit == CU_MUSIC_BARS) {
        if (p->beat > m->beats || p->value >= width) return CU_MUSIC_INVALID;
        ticks = m->startTicks + ((double)(p->bar - m->firstBar) * m->beats + (p->beat - 1)) *
                width + p->value;
    } else if (p->unit == CU_MUSIC_SECONDS) {
        if (p->value > 86400.0) return CU_MUSIC_RANGE;
        ticks = m->startTicks + (p->value - m->startSeconds) * m->bpm * CU_MUSIC_PPQ / 60.0;
    } else ticks = p->value;
    if (ticks > 40000000.0) return CU_MUSIC_RANGE; /* fixture bound before integer conversion */
    if (unit == CU_MUSIC_TICKS) result.value = ticks;
    if (unit == CU_MUSIC_SECONDS)
        result.value = m->startSeconds + (ticks - m->startTicks) * 60.0 / (CU_MUSIC_PPQ * m->bpm);
    if (unit == CU_MUSIC_BARS) {
        double relative = ticks - m->startTicks;
        uint32_t beats = (uint32_t)(relative / width);
        result.bar = m->firstBar + beats / m->beats;
        result.beat = 1 + beats % m->beats;
        result.value = relative - beats * width;
    }
    *out = result;
    return CU_MUSIC_OK;
}

int main(void)
{
    const CuMusicalTimeApi* a;
    CuMusicClock c = {sizeof(c), 0, 0};
    CuMusicPosition p = {sizeof(p), CU_MUSIC_SECONDS, 0, 0, 0.0};
    CuMusicPosition q = p, r = p;
    unsigned i;
    host.apiVersion = CUBAYS_API_VERSION;
    host.structSize = sizeof(host);
    CHECK(!cuGetMusicalTimeApi(&host));
    host.service = service;
    table.structSize = CU_SERVICE_HEADER_SIZE;
    CHECK(!cuGetMusicalTimeApi(&host));
    table.abiVersion = CU_MUSICAL_TIME_API_VERSION;
    table.clockSnapshot = clockSnapshot;
    table.convert = convert;
    a = cuGetMusicalTimeApi(&host);
    CHECK(a && !CU_SVC_HAS_FN(CuMusicalTimeApi, a, clockSnapshot));
    table.structSize = sizeof(table);
    CHECK(CU_SVC_HAS_FN(CuMusicalTimeApi, a, clockSnapshot));
    CHECK(CU_SVC_HAS_FN(CuMusicalTimeApi, a, convert));
#define TO(unit) a->convert(&host, &c, &p, unit, &q)
    CHECK(a->clockSnapshot(&host, &c) == CU_MUSIC_OK);
    CHECK(TO(CU_MUSIC_BARS) == CU_MUSIC_OK && q.bar == 1 && q.beat == 1 && q.value == 0);
    p.value = 0.5;
    CHECK(TO(CU_MUSIC_TICKS) == CU_MUSIC_OK && q.value == 480);
    p.value = 4;
    CHECK(TO(CU_MUSIC_BARS) == CU_MUSIC_OK && q.bar == 3 && q.beat == 1 && q.value == 0);
    p.value = 5;
    CHECK(TO(CU_MUSIC_TICKS) == CU_MUSIC_OK && q.value == 4320);
    p.value = 7;
    CHECK(TO(CU_MUSIC_BARS) == CU_MUSIC_OK && q.bar == 4 && q.beat == 1);
    p = q;
    p.beat = 6;
    p.value = 120;
    CHECK(TO(CU_MUSIC_SECONDS) == CU_MUSIC_OK && q.value == 9.75);
    p.value = 240;
    CHECK(TO(CU_MUSIC_SECONDS) == CU_MUSIC_INVALID && q.value == 9.75);
    p.value = 0;
    p.bar = 3;
    p.beat = 4;
    CHECK(TO(CU_MUSIC_TICKS) == CU_MUSIC_INVALID);
    p.unit = CU_MUSIC_TICKS;
    p.bar = p.beat = 0;
    for (i = 0; i <= 19200; ++i) {
        p.value = i * 0.5;
        CHECK(TO(CU_MUSIC_BARS) == CU_MUSIC_OK);
        CHECK(a->convert(&host, &c, &q, CU_MUSIC_SECONDS, &r) == CU_MUSIC_OK);
        CHECK(a->convert(&host, &c, &r, CU_MUSIC_TICKS, &q) == CU_MUSIC_OK);
        CHECK(fabs(q.value - p.value) < 1e-8);
    }
    p.value = NAN;
    CHECK(TO(CU_MUSIC_BARS) == CU_MUSIC_INVALID);
    p.value = INFINITY;
    CHECK(TO(CU_MUSIC_SECONDS) == CU_MUSIC_INVALID);
    p.value = -1;
    CHECK(TO(CU_MUSIC_SECONDS) == CU_MUSIC_INVALID);
    p.value = DBL_MAX;
    CHECK(TO(CU_MUSIC_BARS) == CU_MUSIC_RANGE);
    p.value = 123;
    ++revision;
    CHECK(TO(CU_MUSIC_SECONDS) == CU_MUSIC_STALE);
    hasRamp = 1;
    CHECK(a->clockSnapshot(&host, &c) == CU_MUSIC_OK);
    CHECK(TO(CU_MUSIC_SECONDS) == CU_MUSIC_UNAVAILABLE);
    puts("Musical time contract passed (offline)");
    return 0;
}
