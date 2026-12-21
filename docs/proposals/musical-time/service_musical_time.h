/* SPDX-License-Identifier: MIT
 * Proposal only. UI thread, no retained caller buffers or public SDK changes. */
#pragma once
#include <cubays/cubays.h>
#include <float.h>
#ifdef __cplusplus
extern "C" {
#endif

#define CU_SVC_MUSICAL_TIME_NAME "cubays.exp.musical_time"
#define CU_MUSICAL_TIME_API_VERSION 1u

#define CU_MUSIC_PPQ 480u /* interchange unit, independent of editor display resolution */

typedef enum CuMusicStatus {
    CU_MUSIC_OK = 0,
    CU_MUSIC_INVALID = -1,     /* malformed input or invalid beat/tick for this bar */
    CU_MUSIC_UNAVAILABLE = -2, /* no verified conversion for this map or unit */
    CU_MUSIC_STALE = -3,       /* project, origin, tempo or meter changed */
    CU_MUSIC_RANGE = -4,       /* outside the supported project range */
    CU_MUSIC_THREAD = -5
} CuMusicStatus;

typedef enum CuMusicUnit {
    CU_MUSIC_SECONDS = 1, CU_MUSIC_TICKS, CU_MUSIC_BARS
} CuMusicUnit;

typedef struct CuMusicClock {
    uint32_t structSize, reserved;
    uint64_t revision; /* opaque nonzero generation scoped to owner and active project */
} CuMusicClock;

typedef struct CuMusicPosition {
    uint32_t structSize, unit;
    uint32_t bar, beat; /* one-based for BARS, otherwise both zero */
    double value;       /* seconds, absolute ticks, or zero-based ticks within beat */
} CuMusicPosition;

/* Check shape before asking the host to validate actual meter and range. */
static inline int cuMusicValid(const CuMusicPosition* p)
{
    if (!p || p->structSize < sizeof(*p) || !(p->value >= 0.0 && p->value <= DBL_MAX))
        return 0;
    if (p->unit == CU_MUSIC_BARS) return p->bar != 0 && p->beat != 0;
    return (p->unit == CU_MUSIC_SECONDS || p->unit == CU_MUSIC_TICKS) && !p->bar && !p->beat;
}

typedef struct CuMusicalTimeApi {
    uint32_t abiVersion, structSize, flags, reserved;
    int (*clockSnapshot)(const CuHost* owner, CuMusicClock* out);
    /* All units use project zero. Resolve meter at the position, with a change
       effective at its exact boundary. No implicit rounding or extrapolation
       over unsupported ramps. Write out only on success. */
    int (*convert)(const CuHost* owner, const CuMusicClock* expected,
                   const CuMusicPosition* from, uint32_t toUnit, CuMusicPosition* out);
} CuMusicalTimeApi;

static inline const CuMusicalTimeApi* cuGetMusicalTimeApi(const CuHost* h)
{
    const CuMusicalTimeApi* a;
    if (!CU_HOST_HAS_FN(h, service)) return NULL;
    a = (const CuMusicalTimeApi*)h->service(h, CU_SVC_MUSICAL_TIME_NAME, CU_MUSICAL_TIME_API_VERSION);
    if (!a || a->abiVersion != CU_MUSICAL_TIME_API_VERSION || a->structSize < CU_SERVICE_HEADER_SIZE)
        return NULL;
    return a; /* Guard each call with CU_SVC_HAS_FN. */
}

CU_SERVICE_LAYOUT_CHECK(sizeof(CuMusicClock) == 16, "CuMusicClock size");
CU_SERVICE_LAYOUT_CHECK(sizeof(CuMusicPosition) == 24, "CuMusicPosition size");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuMusicalTimeApi, abiVersion) == 0, "abiVersion offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuMusicalTimeApi, structSize) == 4, "structSize offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuMusicalTimeApi, flags) == 8, "flags offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuMusicalTimeApi, reserved) == 12, "reserved offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuMusicalTimeApi, clockSnapshot) == 16, "clockSnapshot offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuMusicalTimeApi, convert) == 24, "convert offset");
CU_SERVICE_LAYOUT_CHECK(sizeof(CuMusicalTimeApi) == 32, "v1 table size");
#ifdef __cplusplus
}
#endif
