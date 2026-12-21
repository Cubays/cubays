/*
 * SPDX-License-Identifier: MIT
 * Proposal only. Outside sdk/ until a verified provider exists.
 * All calls run on the Cubase UI thread. No callbacks, retained caller
 * buffers, event pointers, undo handles or transport commands.
 */
#pragma once
#include <cubays/cubays.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CU_SVC_MIDI_INSERT_NAME "cubays.exp.midi_insert"
#define CU_MIDI_INSERT_ABI 1u
#define CU_MIDI_INSERT_LIMIT 256u
#define CU_MIDI_INSERT_PPQ 480u

typedef enum CuMidiInsertResult {
    CU_MI_OK          =  0,
    CU_MI_INVALID     = -1, /* malformed input or out of part bounds */
    CU_MI_NO_TARGET   = -2, /* no unique editable MIDI part */
    CU_MI_STALE       = -3, /* owner, ticket, target or revision mismatch */
    CU_MI_BUSY        = -4, /* an edit or undo is in progress */
    CU_MI_UNAVAILABLE = -5, /* unsupported mapping or unavailable host operation */
    CU_MI_REVERTED    = -6, /* insertion failed and original state was verified */
    CU_MI_CHECK_UNDO  = -7, /* uncertain outcome: inspect the project, never retry */
    CU_MI_THREAD      = -8
} CuMidiInsertResult;

/* Fixed-stride v1 array. Intervals are half-open ticks from the part's
   visible start, at CU_MIDI_INSERT_PPQ ticks per quarter note. */
typedef struct CuMidiInsertNote {
    int32_t start;
    int32_t end;
    uint8_t channel;    /* 0..15 */
    uint8_t key;        /* 0..127 */
    uint8_t velocity;   /* 1..127 */
    uint8_t reserved;   /* zero */
} CuMidiInsertNote;

typedef uint64_t CuMidiInsertTicket; /* opaque, owner-scoped, zero is invalid */

typedef struct CuMidiInsertPreview {
    uint32_t structSize;          /* caller sets sizeof(CuMidiInsertPreview) */
    uint32_t count;
    CuMidiInsertTicket ticket;
} CuMidiInsertPreview;

/* Shared, host-independent input check. No allocation or arithmetic on
   start + duration. Additional project and collision checks belong to core. */
static inline int cuMidiInsertValidate(const CuMidiInsertNote* notes, uint32_t count, int32_t partTicks)
{
    uint32_t i;
    if (!notes || !count || count > CU_MIDI_INSERT_LIMIT || partTicks <= 0)
        return CU_MI_INVALID;
    for (i = 0; i < count; ++i) {
        const CuMidiInsertNote* n = &notes[i];
        if (n->start < 0 || n->end <= n->start || n->end > partTicks ||
            n->channel > 15 || n->key > 127 || !n->velocity || n->velocity > 127 || n->reserved)
            return CU_MI_INVALID;
    }
    return CU_MI_OK;
}

typedef struct CuMidiInsertApi {
    uint32_t abiVersion;
    uint32_t structSize;
    uint32_t flags;
    uint32_t reserved;

    /* UI thread. Resolve one selected part, validate and copy the whole batch.
       No edits. On OK the owner's previous ticket is replaced. On error the
       caller ignores out. Fail on ambiguous targets and lossy time mappings. */
    int (*prepareSelected)(const CuHost* owner, const CuMidiInsertNote* notes,
                           uint32_t count, CuMidiInsertPreview* out);

    /* UI thread. Consume once, recheck the project, part, selection and revision,
       then insert in one undo group and verify. OK means verified success.
       REVERTED and CHECK_UNDO describe failures after mutation. Other errors
       do not mutate the project. No caller buffer is consulted again. */
    int (*commit)(const CuHost* owner, CuMidiInsertTicket ticket);

    /* UI thread. Drop the matching ticket without editing (OK), or return
       STALE for an unknown owner/ticket pair. Also dropped on owner teardown,
       project replacement, before-stop and shutdown. */
    int (*discard)(const CuHost* owner, CuMidiInsertTicket ticket);
} CuMidiInsertApi;

static inline const CuMidiInsertApi* cuGetMidiInsertApi(const CuHost* host)
{
    const CuMidiInsertApi* api;
    if (!CU_HOST_HAS_FN(host, service)) return NULL;
    api = (const CuMidiInsertApi*)host->service(host, CU_SVC_MIDI_INSERT_NAME, CU_MIDI_INSERT_ABI);
    if (!api || api->abiVersion != CU_MIDI_INSERT_ABI || api->structSize < CU_SERVICE_HEADER_SIZE)
        return NULL;
    return api; /* Guard each call with CU_SVC_HAS_FN. */
}

CU_SERVICE_LAYOUT_CHECK(sizeof(CuMidiInsertNote) == 12, "note stride");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuMidiInsertNote, channel) == 8, "channel offset");
CU_SERVICE_LAYOUT_CHECK(sizeof(CuMidiInsertPreview) == 16, "preview size");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuMidiInsertPreview, ticket) == 8, "ticket offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuMidiInsertApi, abiVersion) == 0, "ABI offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuMidiInsertApi, structSize) == 4, "size offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuMidiInsertApi, flags) == 8, "flags offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuMidiInsertApi, reserved) == 12, "reserved offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuMidiInsertApi, prepareSelected) == CU_SERVICE_HEADER_SIZE, "table prefix");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuMidiInsertApi, commit) == 24, "commit offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuMidiInsertApi, discard) == 32, "discard offset");
CU_SERVICE_LAYOUT_CHECK(sizeof(CuMidiInsertApi) == 40, "v1 table size");

#ifdef __cplusplus
}
#endif
