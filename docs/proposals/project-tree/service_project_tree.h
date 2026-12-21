/* SPDX-License-Identifier: MIT
 * Proposal only. UI thread, no retained caller buffers or public SDK changes. */
#pragma once
#include <cubays/cubays.h>
#ifdef __cplusplus
extern "C" {
#endif

#define CU_SVC_PROJECT_TREE_NAME "cubays.exp.project_tree"
#define CU_PROJECT_TREE_API_VERSION 1u

typedef enum CuTreeStatus {
    CU_TREE_OK = 0,
    CU_TREE_INVALID = -1,
    CU_TREE_UNAVAILABLE = -2, /* missing capability or incomplete observation */
    CU_TREE_STALE = -3,
    CU_TREE_RANGE = -4,
    CU_TREE_SHORT = -5,
    CU_TREE_THREAD = -6,
    CU_TREE_BUSY = -7
} CuTreeStatus;

enum {
    CU_TREE_FOLDER = 1u, CU_TREE_HIDDEN = 2u, CU_TREE_COLLAPSED = 4u,
    CU_TREE_SELECTED = 8u, CU_TREE_HAS_PART_COUNT = 16u, CU_TREE_HAS_LANES = 32u
};
typedef enum CuTreeLaneKind {
    CU_TREE_VOLUME = 1, CU_TREE_PAN, CU_TREE_MUTE
} CuTreeLaneKind;

typedef struct CuTreeSnapshot {
    uint32_t structSize, tracks; /* includes hidden tracks and all folder descendants */
    uint64_t revision;           /* nonzero, scoped to caller and active project */
} CuTreeSnapshot;

typedef struct CuTreeTrack {
    uint32_t structSize, flags;
    uint64_t key, parent;       /* opaque, nonzero key, parent zero for a root */
    uint32_t midiParts;         /* valid only with CU_TREE_HAS_PART_COUNT */
    uint32_t reserved;
} CuTreeTrack;

typedef struct CuTreePart {
    uint32_t structSize, selected;
    uint32_t notes, selectedNotes, controllers, reserved;
} CuTreePart;

typedef struct CuTreeLane {
    uint32_t structSize, exists, points, reserved;
} CuTreeLane;

typedef struct CuProjectTreeApi {
    uint32_t abiVersion, structSize, flags, reserved;
    /* All reads use the same live generation. No raw Cubase objects, MIDI
       events, timestamps or automation values. Zero-based indices. */
    int (*snapshot)(const CuHost* owner, CuTreeSnapshot* out);
    int (*trackAt)(const CuHost* owner, uint64_t revision, uint32_t index, CuTreeTrack* out);
    int (*partAt)(const CuHost* owner, uint64_t revision, uint64_t track,
                  uint32_t index, CuTreePart* out);
    /* OK and exists=0 means absent. UNAVAILABLE means unknown. */
    int (*lane)(const CuHost* owner, uint64_t revision, uint64_t track,
                uint32_t kind, CuTreeLane* out);
    /* Optional. UTF-8 byte count includes NUL. NULL + zero queries size.
       SHORT writes required only. No truncated or stale names. */
    int (*trackName)(const CuHost* owner, uint64_t revision, uint64_t track,
                     char* utf8, uint32_t capacity, uint32_t* required);
} CuProjectTreeApi;

static inline const CuProjectTreeApi* cuGetProjectTreeApi(const CuHost* h)
{
    const CuProjectTreeApi* a;
    if (!CU_HOST_HAS_FN(h, service)) return NULL;
    a = (const CuProjectTreeApi*)h->service(h, CU_SVC_PROJECT_TREE_NAME, CU_PROJECT_TREE_API_VERSION);
    if (!a || a->abiVersion != CU_PROJECT_TREE_API_VERSION || a->structSize < CU_SERVICE_HEADER_SIZE)
        return NULL;
    return a; /* Guard each call with CU_SVC_HAS_FN. */
}

CU_SERVICE_LAYOUT_CHECK(sizeof(CuTreeSnapshot) == 16, "CuTreeSnapshot size");
CU_SERVICE_LAYOUT_CHECK(sizeof(CuTreeTrack) == 32, "CuTreeTrack size");
CU_SERVICE_LAYOUT_CHECK(sizeof(CuTreePart) == 24, "CuTreePart size");
CU_SERVICE_LAYOUT_CHECK(sizeof(CuTreeLane) == 16, "CuTreeLane size");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuProjectTreeApi, abiVersion) == 0, "abiVersion offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuProjectTreeApi, structSize) == 4, "structSize offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuProjectTreeApi, flags) == 8, "flags offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuProjectTreeApi, reserved) == 12, "reserved offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuProjectTreeApi, snapshot) == 16, "snapshot offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuProjectTreeApi, trackAt) == 24, "trackAt offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuProjectTreeApi, partAt) == 32, "partAt offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuProjectTreeApi, lane) == 40, "lane offset");
CU_SERVICE_LAYOUT_CHECK(offsetof(CuProjectTreeApi, trackName) == 48, "trackName offset");
CU_SERVICE_LAYOUT_CHECK(sizeof(CuProjectTreeApi) == 56, "v1 table size");
#ifdef __cplusplus
}
#endif
