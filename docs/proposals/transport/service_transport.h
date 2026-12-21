/* SPDX-License-Identifier: MIT
 * Proposal only. No service registration or public ABI change.
 * UI thread only. No callbacks or retained client buffers. */
#pragma once
#include <cubays/cubays.h>
#ifdef __cplusplus
extern "C" {
#endif

#define CU_SVC_TRANSPORT_NAME "cubays.exp.transport"
#define CU_TRANSPORT_ABI 1u

typedef enum CuTransportResult {
    CU_TR_OK = 0,
    CU_TR_PENDING = 1,     /* command accepted, transition still unconfirmed */
    CU_TR_INVALID = -1,
    CU_TR_UNAVAILABLE = -2,
    CU_TR_STALE = -3,      /* wrong owner, expired lease or changed revision */
    CU_TR_UNSAFE = -4,     /* record, punch-in or ambiguous transition */
    CU_TR_BUSY = -5,
    CU_TR_THREAD = -6,
    CU_TR_CHECK = -7       /* ownership/outcome uncertain, no automatic retry */
} CuTransportResult;

typedef enum CuTransportPhase {
    CU_TR_UNKNOWN, CU_TR_STOPPED, CU_TR_STARTING, CU_TR_PLAYING, CU_TR_STOPPING
} CuTransportPhase;

/* Never encode an address. Zero means no right to stop playback. */
typedef uint64_t CuPlaybackLease;
typedef struct CuTransportSnapshot {
    uint32_t structSize;   /* caller sets sizeof(CuTransportSnapshot) */
    uint32_t phase;        /* CuTransportPhase */
    uint64_t revision;     /* nonzero; changes on project or transport state changes */
    uint32_t recording;
    uint32_t punchIn;
} CuTransportSnapshot;

/* Shared decision rule. The provider must repeat it against fresh state at
   dispatch. Only STOPPED authorizes a start. PLAYING is borrowed playback. */
static inline int cuTransportCanAcquire(const CuTransportSnapshot* s, uint64_t expected)
{
    if (!s || s->structSize < sizeof(*s) || !expected) return CU_TR_INVALID;
    if (s->revision != expected) return CU_TR_STALE;
    if (s->recording || s->punchIn) return CU_TR_UNSAFE;
    if (s->phase == CU_TR_STOPPED || s->phase == CU_TR_PLAYING) return CU_TR_OK;
    return CU_TR_UNSAFE;
}

typedef struct CuTransportApi {
    uint32_t abiVersion, structSize, flags, reserved;

    /* OK fills out for the active project. Untrusted or missing state is
       UNAVAILABLE. Ignore all fields other than structSize on failure. */
    int (*read)(const CuHost* owner, CuTransportSnapshot* out);

    /* Compare the preview revision before dispatch. Already playing: OK
       and zero lease, no command. Stopped: reserve exclusive ownership and
       issue Start once. Return PENDING with a lease, or OK if confirmed.
       No lease is granted on an error. No Record, toggle or seek fallback. */
    int (*acquire)(const CuHost* owner, uint64_t expected, CuPlaybackLease* out);

    /* For a nonzero owned lease, OK means playing, PENDING means wait.
       An external stop, takeover or project change invalidates the lease.
       Never infer ownership from the playing flag alone. */
    int (*poll)(const CuHost* owner, CuPlaybackLease lease);

    /* Consume once. Cancel a pending start, or request Stop only for the
       same uninterrupted owned run. PENDING requires readback via read().
       CHECK means inspect manually. Zero is a successful no-op. */
    int (*release)(const CuHost* owner, CuPlaybackLease lease);
} CuTransportApi;

static inline const CuTransportApi* cuGetTransportApi(const CuHost* h)
{
    const CuTransportApi* api;
    if (!CU_HOST_HAS_FN(h, service)) return NULL;
    api = (const CuTransportApi*)h->service(h, CU_SVC_TRANSPORT_NAME, CU_TRANSPORT_ABI);
    if (!api || api->abiVersion != CU_TRANSPORT_ABI || api->structSize < CU_SERVICE_HEADER_SIZE)
        return NULL;
    return api; /* Guard each operation with CU_SVC_HAS_FN. */
}

CU_SERVICE_LAYOUT_CHECK(sizeof(CuTransportSnapshot) == 24, "snapshot size");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuTransportSnapshot, revision) == 8, "revision offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuTransportApi, abiVersion) == 0, "ABI offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuTransportApi, structSize) == 4, "size offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuTransportApi, flags) == 8, "flags offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuTransportApi, reserved) == 12, "reserved offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuTransportApi, read) == CU_SERVICE_HEADER_SIZE, "header");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuTransportApi, acquire) == 24, "acquire offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuTransportApi, poll) == 32, "poll offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuTransportApi, release) == 40, "release offset");
CU_SERVICE_LAYOUT_CHECK(sizeof(CuTransportApi) == 48, "v1 table size");
#ifdef __cplusplus
}
#endif
