/* SPDX-License-Identifier: MIT
 * Proposed experimental table. No service registration or installed SDK change.
 * All operations run on the UI thread. No callbacks or retained client storage. */
#pragma once
#include <cubays/cubays.h>
#ifdef __cplusplus
extern "C" {
#endif

#define CU_SVC_TIMELINE_NAME "cubays.exp.timeline"
#define CU_TIMELINE_ABI 1u

typedef enum CuTimelineResult {
    CU_TL_OK = 0,
    CU_TL_INVALID = -1,
    CU_TL_UNAVAILABLE = -2,
    CU_TL_STALE = -3,       /* wrong owner or changed project, selection, clock or data */
    CU_TL_CONFLICT = -4,    /* would overwrite or overlap */
    CU_TL_BUSY = -5,        /* transport running, recording, undo or another write */
    CU_TL_ROLLED_BACK = -6, /* failed verification, original state verified */
    CU_TL_CHECK = -7,       /* uncertain result, inspect manually, never retry */
    CU_TL_THREAD = -8
} CuTimelineResult;

typedef enum CuTimelineKind {
    CU_TL_VOLUME = 1, CU_TL_PAN, CU_TL_MUTE, CU_TL_NOTES, CU_TL_CC
} CuTimelineKind;
typedef enum CuTimelineUnit {
    CU_TL_MS = 1, CU_TL_TICKS_480
} CuTimelineUnit;
typedef enum CuTimelineMode {
    CU_TL_APPLY = 1, CU_TL_APPLY_THEN_UNDO /* real edit, separately approved */
} CuTimelineMode;

typedef struct CuTimelineTarget {
    uint32_t structSize, kind;
    uint64_t key, revision; /* nonzero opaque values tied to owner and project */
} CuTimelineTarget;

typedef struct CuTimelinePoint {
    uint32_t at;            /* absolute project time in request units */
    uint32_t value;         /* lane 0..1e9 normalized, CC 0..127 */
} CuTimelinePoint;

typedef struct CuTimelineRequest {
    uint32_t structSize, unit;
    uint32_t replace, count;  /* 1 replaces the closed interval, 0 rejects collisions */
    const CuTimelinePoint* points;
    uint32_t channel, controller; /* CC only */
    int32_t shift, lengthDelta, velocityDelta; /* selected notes only */
    uint32_t mode; /* CuTimelineMode, bound at preview */
} CuTimelineRequest;

typedef struct CuTimelinePreview {
    uint32_t structSize, added, removed, changed;
    uint64_t ticket;          /* one use, bound to the target and copied request */
} CuTimelinePreview;

static inline int cuTimelineController(uint32_t cc)
{
    switch (cc) {
    case 1: case 2: case 7: case 10: case 11: case 64:
    case 71: case 72: case 73: case 74: case 91: case 93: return 1;
    default: return 0;
    }
}

/* Shape only. The provider must check the live selection, time conversion,
   part bounds, note overlaps and all affected events before issuing a ticket. */
static inline int cuTimelineValid(uint32_t kind, const CuTimelineRequest* r)
{
    uint32_t i;
    if (!r || r->structSize < sizeof(*r) || kind < CU_TL_VOLUME ||
        (r->mode != CU_TL_APPLY && r->mode != CU_TL_APPLY_THEN_UNDO) ||
        kind > CU_TL_CC || (r->unit != CU_TL_MS && r->unit != CU_TL_TICKS_480)) return 0;
    if (kind == CU_TL_NOTES)
        return r->unit == CU_TL_TICKS_480 && !r->points && !r->count && !r->replace &&
               !r->channel && !r->controller && (r->shift || r->lengthDelta || r->velocityDelta) &&
               r->shift >= -7680 && r->shift <= 7680 && r->lengthDelta >= -7680 &&
               r->lengthDelta <= 7680 && r->velocityDelta >= -126 && r->velocityDelta <= 126;
    if (!r->points || r->count < 2 || r->count > 32 || r->replace > 1 ||
        r->shift || r->lengthDelta || r->velocityDelta) return 0;
    if (kind == CU_TL_CC) {
        if (r->channel > 15 || !cuTimelineController(r->controller) ||
            r->unit != CU_TL_TICKS_480) return 0;
    } else if (r->channel || r->controller) return 0;
    for (i = 0; i < r->count; ++i) {
        CuTimelinePoint p = r->points[i];
        if (p.at > (r->unit == CU_TL_MS ? 86400000u : 2000000000u) ||
            (i && p.at <= r->points[i - 1].at)) return 0;
        if (p.value > (kind == CU_TL_CC ? 127u : 1000000000u)) return 0;
        if (kind == CU_TL_MUTE && p.value && p.value != 1000000000u) return 0;
    }
    return 1;
}

typedef struct CuTimelineApi {
    uint32_t abiVersion, structSize, flags, reserved;
    /* Resolve one selected editable track with an existing lane, or one
       selected editable MIDI part. No new tracks, lanes, parts or notes. */
    int (*resolve)(const CuHost* owner, uint32_t kind, CuTimelineTarget* out);
    /* Validate, copy and count changes without opening an undo group. */
    int (*prepare)(const CuHost* owner, const CuTimelineTarget* target,
                   const CuTimelineRequest* request, CuTimelinePreview* out);
    /* Revalidate. Commit in one undo group. Read back all affected data.
       APPLY_THEN_UNDO also checks restoration of the previous state. */
    int (*commit)(const CuHost* owner, uint64_t ticket);
    int (*discard)(const CuHost* owner, uint64_t ticket);
} CuTimelineApi;

static inline const CuTimelineApi* cuGetTimelineApi(const CuHost* h)
{
    const CuTimelineApi* api;
    if (!CU_HOST_HAS_FN(h, service)) return NULL;
    api = (const CuTimelineApi*)h->service(h, CU_SVC_TIMELINE_NAME, CU_TIMELINE_ABI);
    if (!api || api->abiVersion != CU_TIMELINE_ABI || api->structSize < CU_SERVICE_HEADER_SIZE)
        return NULL;
    return api; /* Guard each operation with CU_SVC_HAS_FN. */
}

CU_SERVICE_LAYOUT_CHECK(sizeof(CuTimelineTarget) == 24, "target size");
CU_SERVICE_LAYOUT_CHECK(sizeof(CuTimelinePoint) == 8, "point size");
CU_SERVICE_LAYOUT_CHECK(sizeof(CuTimelineRequest) == 48, "request size");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuTimelineRequest, points) == 16, "point array");
CU_SERVICE_LAYOUT_CHECK(sizeof(CuTimelinePreview) == 24, "preview size");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuTimelineApi, abiVersion) == 0, "ABI offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuTimelineApi, structSize) == 4, "size offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuTimelineApi, flags) == 8, "flags offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuTimelineApi, reserved) == 12, "reserved offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuTimelineApi, resolve) == CU_SERVICE_HEADER_SIZE, "header");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuTimelineApi, prepare) == 24, "prepare offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuTimelineApi, commit) == 32, "commit offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuTimelineApi, discard) == 40, "discard offset");
CU_SERVICE_LAYOUT_CHECK(sizeof(CuTimelineApi) == 48, "v1 table size");
#ifdef __cplusplus
}
#endif