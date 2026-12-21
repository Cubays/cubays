/* SPDX-License-Identifier: MIT
 * Proposal only. UI thread, no retained caller buffers or public SDK changes. */
#pragma once
#include <cubays/cubays.h>
#ifdef __cplusplus
extern "C" {
#endif

#define CU_SVC_PROJECT_IDENTITY_NAME "cubays.exp.project_identity"
#define CU_PROJECT_IDENTITY_API_VERSION 1u

typedef enum CuIdentityResult {
    CU_ID_OK = 0,
    CU_ID_INVALID = -1,
    CU_ID_UNAVAILABLE = -2, /* unknown, backup, unverified build or lost observation */
    CU_ID_NO_PROJECT = -3,
    CU_ID_UNSAVED = -4,     /* a planned destination is not a saved file */
    CU_ID_BUSY = -5,        /* save or switch in progress */
    CU_ID_STALE = -6,
    CU_ID_DIFFERENT = -7,   /* known file, different from expected */
    CU_ID_SHORT = -8,       /* required byte count returned, no partial path */
    CU_ID_THREAD = -9
} CuIdentityResult;

typedef struct CuProjectIdentity {
    uint32_t structSize, reserved;
    uint64_t project;       /* opaque identity for this open project, never an address */
    uint64_t revision;      /* binding generation, not a counter of content edits */
} CuProjectIdentity;

static inline int cuIdentityCheck(const CuProjectIdentity* expected,
                                  const CuProjectIdentity* current)
{
    if (!expected || expected->structSize < sizeof(*expected) || expected->reserved ||
        !expected->project || !expected->revision) return CU_ID_INVALID;
    if (!current || current->structSize < sizeof(*current) || current->reserved ||
        !current->project || !current->revision) return CU_ID_UNAVAILABLE;
    if (expected->project != current->project || expected->revision != current->revision)
        return CU_ID_STALE;
    return CU_ID_OK;
}

typedef struct CuProjectIdentityApi {
    uint32_t abiVersion, structSize, flags, reserved;
    /* Read both identity and revision together. Only saved projects return OK. */
    int (*snapshot)(const CuHost* owner, CuProjectIdentity* out);
    /* Recheck both fields and compare the saved file to an absolute UTF-8 path
       supplied locally. OK means a verified match. Never compare folders alone. */
    int (*matches)(const CuHost* owner, const CuProjectIdentity* expected,
                   const char* absoluteUtf8);
    /* Optional. Same revalidation as matches. Byte count includes the NUL.
       NULL + zero queries size (SHORT). Do not truncate or write on failure. */
    int (*activeProjectFile)(const CuHost* owner, const CuProjectIdentity* expected,
                             char* utf8, uint32_t capacity, uint32_t* required);
} CuProjectIdentityApi;

static inline const CuProjectIdentityApi* cuGetProjectIdentityApi(const CuHost* h)
{
    const CuProjectIdentityApi* a;
    if (!CU_HOST_HAS_FN(h, service)) return NULL;
    a = (const CuProjectIdentityApi*)h->service(h, CU_SVC_PROJECT_IDENTITY_NAME, CU_PROJECT_IDENTITY_API_VERSION);
    if (!a || a->abiVersion != CU_PROJECT_IDENTITY_API_VERSION || a->structSize < CU_SERVICE_HEADER_SIZE)
        return NULL;
    return a; /* Guard each call with CU_SVC_HAS_FN. */
}

CU_SERVICE_LAYOUT_CHECK(sizeof(CuProjectIdentity) == 24, "CuProjectIdentity size");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuProjectIdentityApi, abiVersion) == 0, "abiVersion offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuProjectIdentityApi, structSize) == 4, "structSize offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuProjectIdentityApi, flags) == 8, "flags offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuProjectIdentityApi, reserved) == 12, "reserved offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuProjectIdentityApi, snapshot) == 16, "snapshot offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuProjectIdentityApi, matches) == 24, "matches offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuProjectIdentityApi, activeProjectFile) == 32, "activeProjectFile offset");
CU_SERVICE_LAYOUT_CHECK(sizeof(CuProjectIdentityApi) == 40, "v1 table size");
#ifdef __cplusplus
}
#endif
