/* GPL version 3 with the additional permissions in LICENSE-EXCEPTION.
 * Offline contract test. No DAW, project, plug-in or input device needed. */
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Failed at line %d: %s\n", __LINE__, #x); return 1; } } while (0)
#include "service_timeline.h"

/* Model one existing track, one channel with notes, and a second channel
   with a CC event. The selected note has a same-pitch neighbour at tick 480.
   This small fixture uses integer project time, no real tempo map. */
typedef struct Row {
    uint32_t kind, channel, cc, at, value;
} Row;
typedef struct Data {
    Row rows[40];
    uint32_t count;
    int start, end, velocity;
} Data;
static Data live = {
    {{CU_TL_VOLUME, 0, 0, 0, 0}, {CU_TL_VOLUME, 0, 0, 100, 1},
     {CU_TL_VOLUME, 0, 0, 200, 2}, {CU_TL_VOLUME, 0, 0, 300, 3},
     {CU_TL_CC, 1, 11, 100, 7}, {CU_TL_CC, 0, 11, 100, 8},
     {CU_TL_CC, 0, 1, 100, 9}}, 7, 120, 240, 90
};
static CuHost first, other;
static const CuHost* holder;
static CuTimelineApi api;
static Data pending;
static uint64_t revision = 1, saved, ticket, sequence;
static uint32_t mode, groups, undos;
static int damage, running;

static int resolve(const CuHost* h, uint32_t kind, CuTimelineTarget* out)
{
    if (h != &first || !out || out->structSize < sizeof(*out)) return CU_TL_INVALID;
    if (kind != CU_TL_VOLUME && kind != CU_TL_NOTES && kind != CU_TL_CC) return CU_TL_UNAVAILABLE;
    out->kind = kind;
    out->key = 10u + kind;
    out->revision = revision;
    return CU_TL_OK;
}

static int prepare(const CuHost* h, const CuTimelineTarget* t,
                   const CuTimelineRequest* r, CuTimelinePreview* out)
{
    uint32_t i, j, removed = 0;
    Data next = live;
    if (ticket || running) return CU_TL_BUSY;
    if (!t || !out || t->structSize < sizeof(*t) || out->structSize < sizeof(*out) ||
        !cuTimelineValid(t->kind, r)) return CU_TL_INVALID;
    if (h != &first || t->revision != revision || t->key != 10u + t->kind) return CU_TL_STALE;
    if (t->kind == CU_TL_NOTES) {
        next.start += r->shift;
        next.end += r->shift + r->lengthDelta;
        next.velocity += r->velocityDelta;
        if (next.start < 0 || next.end <= next.start || next.end > 960 ||
            next.velocity < 1 || next.velocity > 127) return CU_TL_INVALID;
        if (next.start < 600 && next.end > 480) return CU_TL_CONFLICT;
    } else {
        if (t->kind != CU_TL_VOLUME && t->kind != CU_TL_CC) return CU_TL_UNAVAILABLE;
        if (t->kind == CU_TL_CC && (r->channel || r->points[r->count - 1].at >= 960))
            return CU_TL_INVALID;
        if (t->kind == CU_TL_VOLUME && r->unit != CU_TL_MS) return CU_TL_UNAVAILABLE;
        next.count = 0;
        for (i = 0; i < live.count; ++i) {
            Row row = live.rows[i];
            if (row.kind == t->kind && row.channel == r->channel && row.cc == r->controller &&
                row.at >= r->points[0].at && row.at <= r->points[r->count - 1].at) {
                if (r->replace) { ++removed; continue; }
                for (j = 0; j < r->count; ++j)
                    if (row.at == r->points[j].at) return CU_TL_CONFLICT;
            }
            next.rows[next.count++] = row;
        }
        if (next.count + r->count > 40) return CU_TL_UNAVAILABLE;
        for (i = 0; i < r->count; ++i) {
            Row row = {t->kind, r->channel, r->controller, r->points[i].at, r->points[i].value};
            next.rows[next.count++] = row;
        }
    }
    pending = next;
    saved = revision;
    mode = r->mode;
    holder = h;
    out->added = r->count;
    out->removed = removed;
    out->changed = t->kind == CU_TL_NOTES ? 1u : 0u;
    out->ticket = ticket = ++sequence;
    return CU_TL_OK;
}

static int discard(const CuHost* h, uint64_t id)
{
    if (!id || id != ticket || holder != h) return CU_TL_STALE;
    ticket = 0;
    holder = NULL;
    return CU_TL_OK;
}
static int commit(const CuHost* h, uint64_t id)
{
    Data before = live;
    int mismatch;
    if (discard(h, id) != CU_TL_OK || saved != revision) return CU_TL_STALE;
    if (running) return CU_TL_BUSY;
    ++groups;
    ++revision;
    live = pending;
    if (damage) ++live.velocity;
    mismatch = memcmp(&live, &pending, sizeof(live)) != 0;
    if (!mismatch && mode == CU_TL_APPLY) return CU_TL_OK;
    ++undos;
    live = before;
    if (damage == 2) ++live.velocity;
    if (memcmp(&live, &before, sizeof(live))) return CU_TL_CHECK;
    return mismatch ? CU_TL_ROLLED_BACK : CU_TL_OK;
}

static const void* service(const CuHost* h, const char* name, uint32_t version)
{
    return h && !strcmp(name, CU_SVC_TIMELINE_NAME) && version == CU_TIMELINE_ABI ? &api : NULL;
}

int main(void)
{
    CuTimelineTarget t = {sizeof(t), 0, 0, 0};
    CuTimelinePreview p = {sizeof(p), 0, 0, 0, 0};
    CuTimelinePoint points[] = {{100, 20}, {200, 30}};
    CuTimelineRequest r = {sizeof(r), CU_TL_MS, 0, 2, points, 0, 0, 0, 0, 0, CU_TL_APPLY};
    const CuTimelineApi* a;
    Data original = live;
    first.apiVersion = CUBAYS_API_VERSION;
    first.structSize = sizeof(first);
    CHECK(!cuGetTimelineApi(&first));
    first.service = service;
    api.abiVersion = CU_TIMELINE_ABI;
    api.structSize = CU_SERVICE_HEADER_SIZE;
    api.prepare = prepare;
    a = cuGetTimelineApi(&first);
    CHECK(a && !CU_SVC_HAS_FN(CuTimelineApi, a, prepare));
    api.structSize = sizeof(api);
    api.resolve = resolve;
    api.commit = commit;
    api.discard = discard;
    CHECK(CU_SVC_HAS_FN(CuTimelineApi, a, resolve) && CU_SVC_HAS_FN(CuTimelineApi, a, prepare));
    CHECK(CU_SVC_HAS_FN(CuTimelineApi, a, commit) && CU_SVC_HAS_FN(CuTimelineApi, a, discard));
#define RESOLVE(kind) CHECK(a->resolve(&first, kind, &t) == CU_TL_OK)
#define PLAN() a->prepare(&first, &t, &r, &p)
#define COMMIT() a->commit(&first, p.ticket)
    CHECK(!cuTimelineValid(CU_TL_MUTE, &r) && cuTimelineValid(CU_TL_PAN, &r));
    RESOLVE(CU_TL_VOLUME);
    points[1].at = 100;
    CHECK(PLAN() == CU_TL_INVALID);
    points[1].at = 200;
    CHECK(PLAN() == CU_TL_CONFLICT);
    r.replace = 1;
    CHECK(PLAN() == CU_TL_OK && p.removed == 2 && p.added == 2 && !groups);
    CHECK(a->commit(&other, p.ticket) == CU_TL_STALE);
    ++revision;
    CHECK(COMMIT() == CU_TL_STALE && !groups);
    RESOLVE(CU_TL_VOLUME);
    CHECK(PLAN() == CU_TL_OK && a->discard(&first, p.ticket) == CU_TL_OK);
    CHECK(COMMIT() == CU_TL_STALE && !memcmp(&live, &original, sizeof(live)));
    CHECK(PLAN() == CU_TL_OK);
    points[0].value = 80;
    CHECK(COMMIT() == CU_TL_OK && groups == 1 && COMMIT() == CU_TL_STALE);
    CHECK(live.count == 7 && live.rows[0].at == 0 && live.rows[1].at == 300);
    CHECK(live.rows[5].value == 20 && live.rows[6].value == 30);
    RESOLVE(CU_TL_CC);
    r.unit = CU_TL_TICKS_480;
    r.controller = 123;
    CHECK(PLAN() == CU_TL_INVALID);
    r.controller = 11;
    points[1].value = 128;
    CHECK(PLAN() == CU_TL_INVALID);
    points[1].value = 90;
    CHECK(PLAN() == CU_TL_OK && p.removed == 1 && COMMIT() == CU_TL_OK);
    CHECK(live.count == 8 && live.rows[2].channel == 1 && live.rows[3].cc == 1);
    RESOLVE(CU_TL_NOTES);
    r.points = NULL;
    r.count = r.replace = r.controller = 0;
    CHECK(PLAN() == CU_TL_INVALID);
    r.shift = -121;
    CHECK(PLAN() == CU_TL_INVALID);
    r.shift = 1;
    r.lengthDelta = 240;
    CHECK(PLAN() == CU_TL_CONFLICT);
    r.lengthDelta = -120;
    CHECK(PLAN() == CU_TL_INVALID);
    r.lengthDelta = 10;
    r.velocityDelta = 38;
    CHECK(PLAN() == CU_TL_INVALID);
    r.velocityDelta = 5;
    original = live;
    r.mode = CU_TL_APPLY_THEN_UNDO;
    CHECK(PLAN() == CU_TL_OK && p.changed == 1);
    r.mode = CU_TL_APPLY;
    CHECK(COMMIT() == CU_TL_OK && groups == 3 && undos == 1 && !memcmp(&original, &live, sizeof(live)));
    RESOLVE(CU_TL_NOTES);
    CHECK(PLAN() == CU_TL_OK);
    running = 1;
    CHECK(COMMIT() == CU_TL_BUSY && groups == 3);
    running = 0;
    CHECK(COMMIT() == CU_TL_STALE);
    CHECK(PLAN() == CU_TL_OK && COMMIT() == CU_TL_OK);
    CHECK(live.start == 121 && live.end == 251 && live.velocity == 95);
    RESOLVE(CU_TL_NOTES);
    damage = 1;
    CHECK(PLAN() == CU_TL_OK && COMMIT() == CU_TL_ROLLED_BACK && live.velocity == 95);
    RESOLVE(CU_TL_NOTES);
    damage = 2;
    CHECK(PLAN() == CU_TL_OK && COMMIT() == CU_TL_CHECK && COMMIT() == CU_TL_STALE);
    puts("Timeline contract passed (offline)");
    return 0;
}
