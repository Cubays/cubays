/* GPL version 3 with the additional permissions in LICENSE-EXCEPTION.
 * See LICENSE and LICENSE-EXCEPTION at the repository root.
 * Standalone C11/C++ contract test. Synthetic data, no DAW or files. */
#include "service_midi_insert.h"
#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Failed at line %d: %s\n", __LINE__, #x); return 1; } } while (0)

/* Simulate one owner and a part with 960 visible ticks. A revision bump
   stands for a project, part, selection, content or time mapping change. */
static CuHost owner, other;
static CuMidiInsertApi api;
static CuMidiInsertNote staged[CU_MIDI_INSERT_LIMIT], inserted[CU_MIDI_INSERT_LIMIT];
static uint32_t count, revision, expectedRevision, insertedCount, undoSteps;
static CuMidiInsertTicket nextTicket, pending;
static int failReadback, failRollback;

static int prepare(const CuHost* self, const CuMidiInsertNote* notes,
                   uint32_t n, CuMidiInsertPreview* out)
{
    if (self != &owner) return CU_MI_STALE;
    if (!out || out->structSize < sizeof(*out)) return CU_MI_INVALID;
    if (cuMidiInsertValidate(notes, n, 960) != CU_MI_OK) return CU_MI_INVALID;
    memcpy(staged, notes, sizeof(*notes) * n);
    count = n;
    expectedRevision = revision;
    out->count = n;
    out->ticket = pending = ++nextTicket;
    return CU_MI_OK;
}

static int discard(const CuHost* self, CuMidiInsertTicket ticket)
{
    if (self != &owner || !ticket || ticket != pending) return CU_MI_STALE;
    pending = 0;
    return CU_MI_OK;
}

static int commit(const CuHost* self, CuMidiInsertTicket ticket)
{
    uint32_t before = insertedCount;
    if (discard(self, ticket) != CU_MI_OK || expectedRevision != revision) return CU_MI_STALE;
    if (count > CU_MIDI_INSERT_LIMIT - before) return CU_MI_BUSY;
    memcpy(inserted + before, staged, count * sizeof(*staged));
    insertedCount += count;
    if (failReadback) {
        if (failRollback) return CU_MI_CHECK_UNDO;
        insertedCount = before;
        return CU_MI_REVERTED;
    }
    ++undoSteps;
    return CU_MI_OK;
}

static const void* service(const CuHost* host, const char* name, uint32_t version)
{
    if (host != &owner || strcmp(name, CU_SVC_MIDI_INSERT_NAME) || version != 1) return NULL;
    return &api;
}

int main(void)
{
    CuMidiInsertNote notes[] = {{0, 10, 0, 0, 1, 0}, {10, 960, 15, 127, 127, 0}};
    CuMidiInsertPreview p = {sizeof(CuMidiInsertPreview), 0, 0};
    const CuMidiInsertApi* m;
    CuMidiInsertTicket old;
    owner.apiVersion = CUBAYS_API_VERSION;
    owner.structSize = sizeof(owner);
    CHECK(!cuGetMidiInsertApi(&owner));
    owner.service = service;
    api.abiVersion = 2;
    api.structSize = sizeof(api);
    CHECK(!cuGetMidiInsertApi(&owner));
    api.abiVersion = 1;
    api.structSize = CU_SERVICE_HEADER_SIZE - 1;
    CHECK(!cuGetMidiInsertApi(&owner));
    api.structSize = CU_SERVICE_HEADER_SIZE;
    api.prepareSelected = prepare;
    m = cuGetMidiInsertApi(&owner);
    CHECK(m && !CU_SVC_HAS_FN(CuMidiInsertApi, m, prepareSelected));
    api.structSize = sizeof(api);
    CHECK(!CU_SVC_HAS_FN(CuMidiInsertApi, m, commit));
    api.commit = commit;
    api.discard = discard;
    CHECK(CU_SVC_HAS_FN(CuMidiInsertApi, m, prepareSelected));
    CHECK(CU_SVC_HAS_FN(CuMidiInsertApi, m, commit));
    CHECK(CU_SVC_HAS_FN(CuMidiInsertApi, m, discard));

    CHECK(cuMidiInsertValidate(NULL, 1, 960) == CU_MI_INVALID);
    CHECK(cuMidiInsertValidate(notes, 0, 960) == CU_MI_INVALID);
    CHECK(cuMidiInsertValidate(notes, UINT32_MAX, 960) == CU_MI_INVALID);
    CHECK(cuMidiInsertValidate(notes, 2, 959) == CU_MI_INVALID);
    notes[0].start = -1;
    CHECK(cuMidiInsertValidate(notes, 2, 960) == CU_MI_INVALID);
    notes[0].start = notes[0].end;
    CHECK(cuMidiInsertValidate(notes, 2, 960) == CU_MI_INVALID);
    notes[0].start = 0;
    notes[1].key = 128;
    CHECK(cuMidiInsertValidate(notes, 2, 960) == CU_MI_INVALID);
    notes[1].key = 127;
    notes[0].channel = 16;
    CHECK(cuMidiInsertValidate(notes, 2, 960) == CU_MI_INVALID);
    notes[0].channel = 0;
    p.structSize = 0;
    CHECK(m->prepareSelected(&owner, notes, 2, &p) == CU_MI_INVALID);
    p.structSize = sizeof(p);
    CHECK(m->prepareSelected(&owner, notes, 2, &p) == CU_MI_OK);
    CHECK(p.count == 2 && p.ticket && !insertedCount && !undoSteps);
    old = p.ticket;
    notes[1].velocity = 0;
    CHECK(m->prepareSelected(&owner, notes, 2, &p) == CU_MI_INVALID);
    CHECK(m->commit(&other, old) == CU_MI_STALE);
    CHECK(m->commit(&owner, old) == CU_MI_OK);
    CHECK(insertedCount == 2 && inserted[1].velocity == 127 && undoSteps == 1);
    CHECK(m->commit(&owner, old) == CU_MI_STALE);
    notes[1].velocity = 1;
    CHECK(m->prepareSelected(&owner, notes, 2, &p) == CU_MI_OK);
    old = p.ticket;
    CHECK(m->prepareSelected(&owner, notes, 2, &p) == CU_MI_OK);
    CHECK(m->discard(&owner, old) == CU_MI_STALE);
    CHECK(m->discard(&owner, p.ticket) == CU_MI_OK);
    CHECK(m->commit(&owner, p.ticket) == CU_MI_STALE);
    CHECK(m->prepareSelected(&owner, notes, 2, &p) == CU_MI_OK);
    ++revision;
    CHECK(m->commit(&owner, p.ticket) == CU_MI_STALE);
    CHECK(m->commit(&owner, p.ticket) == CU_MI_STALE);

    failReadback = 1;
    CHECK(m->prepareSelected(&owner, notes, 2, &p) == CU_MI_OK);
    CHECK(m->commit(&owner, p.ticket) == CU_MI_REVERTED);
    CHECK(insertedCount == 2 && undoSteps == 1);
    failRollback = 1;
    CHECK(m->prepareSelected(&owner, notes, 2, &p) == CU_MI_OK);
    CHECK(m->commit(&owner, p.ticket) == CU_MI_CHECK_UNDO);
    CHECK(m->commit(&owner, p.ticket) == CU_MI_STALE);
    puts("MIDI insertion contract passed (offline fixture)");
    return 0;
}
