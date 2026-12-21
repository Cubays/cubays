/* SPDX-License-Identifier: MIT
 * Standalone example for Cubays 1.2.x, outside the installed SDK.
 * UI thread only. The caller retains a track watch and serializes callbacks.
 * The caller supplies transport safety, confirmation and project identity.
 * No private ABI, playback commands, global state, hooks or file access. */
#pragma once
#include <cubays/service_plugins.h>
#include <string.h>

typedef struct ExamplePoint {
    uint32_t ms;
    double value;
} ExamplePoint;

typedef struct ExampleGesture {
    CuTrack track;
    CuInsert insert;
    CuDeviceId device;
    int slot, index, generation;
    uint32_t param, count;
    ExamplePoint points[32];
    int readBefore, writeBefore, preparedRead, armedHere, writeVerified;
    int open, spent, ready, writeSeen;
    uint32_t lastMs;
} ExampleGesture;

static inline int exampleSameDevice(const CuHost* h, const ExampleGesture* g)
{
    const CuPluginsApi* pl = cuGetPluginsApi(h);
    return CU_SVC_HAS_FN(CuPluginsApi, pl, deviceIdOfInsert) &&
           CU_HOST_HAS_FN(h, insertAt) && h->insertAt(g->track, g->slot) == g->insert &&
           pl->deviceIdOfInsert(g->insert) == g->device;
}

/* A parameter remap invalidates the gesture but need not prevent cleanup
   of switches on the same watched device. */
static inline int exampleBar(const CuHost* h, const ExampleGesture* g, CuInsertTopbarState* bar)
{
    if (!CU_HOST_HAS_FN(h, insertTopbarState) || !CU_HOST_HAS_FN(h, undoInProgress) ||
        h->undoInProgress() || !exampleSameDevice(h, g)) return 0;
    bar->structSize = sizeof(*bar);
    return h->insertTopbarState(g->insert, bar) == 0 && bar->hasAutomation;
}

static inline int exampleTarget(const CuHost* h, const ExampleGesture* g, CuInsertTopbarState* bar)
{
    CuParamInfo info;
    double root;
    if (!exampleBar(h, g, bar) || !CU_HOST_HAS_FN(h, insertActive) || !h->insertActive(g->insert) ||
        !CU_HOST_HAS_FN(h, paramInfo) || !CU_HOST_HAS_FN(h, paramRootValue) ||
        !CU_HOST_HAS_FN(h, paramBeginEdit) || !CU_HOST_HAS_FN(h, paramPerformEdit) ||
        !CU_HOST_HAS_FN(h, paramEndEdit)) return 0;
    if (h->paramInfo(g->insert, g->index, &info) != 0 || info.id != g->param ||
        info.stepCount || !(info.flags & 1) || (info.flags & (2 | 16 | 32768 | 65536))) return 0;
    return h->paramRootValue(g->insert, g->param, &root) == 0 &&
           h->paramInfo(g->insert, CU_PARAM_GENERATION, NULL) == g->generation;
}

/* Build into a fresh plan. Never reuse a live or consumed instance.
   The caller keeps this private and immutable between preview and approval. */
static inline int examplePreview(const CuHost* h, CuTrack track, int slot, int index,
                                 uint32_t param, const ExamplePoint* points, uint32_t n,
                                 ExampleGesture* out)
{
    const CuPluginsApi* pl = cuGetPluginsApi(h);
    CuInsertTopbarState bar;
    ExampleGesture g;
    uint32_t i;
    if (!out || !points || n < 2 || n > 32 || !track || slot < 0 || index < 0 ||
        !CU_HOST_HAS_FN(h, insertAt) || !CU_HOST_HAS_FN(h, paramInfo) ||
        !CU_SVC_HAS_FN(CuPluginsApi, pl, deviceIdOfInsert)) return 0;
    memset(&g, 0, sizeof(g));
    g.track = track;
    g.slot = slot;
    g.index = index;
    g.param = param;
    g.count = n;
    g.insert = h->insertAt(track, slot);
    if (!g.insert) return 0;
    g.device = pl->deviceIdOfInsert(g.insert);
    g.generation = h->paramInfo(g.insert, CU_PARAM_GENERATION, NULL);
    if (!g.device || g.generation <= 0 || !exampleTarget(h, &g, &bar) || bar.writeActive) return 0;
    g.readBefore = bar.readEnabled;
    g.writeBefore = bar.writeEnabled;
    for (i = 0; i < n; ++i) {
        const ExamplePoint p = points[i];
        if (!(p.value >= 0.0 && p.value <= 1.0) || p.ms > 30000 ||
            (!i && p.ms != 0) || (i && p.ms < points[i - 1].ms + 40)) return 0;
        g.points[i] = p;
    }
    *out = g;
    return 1;
}

/* Close once, including cancellation and errors. Recheck the device even
   after EndEdit. Restore only switches this take changed. A lost ownership
   signal is sticky in the caller. Return 0 if manual review is required. */
static inline int exampleFinish(const CuHost* h, ExampleGesture* g, int stillOwned)
{
    CuInsertTopbarState bar;
    const int requestedWrite = g->armedHere;
    g->ready = 0;
    g->spent = 1;
    if (!g->open && !requestedWrite && !g->preparedRead) return 1;
    if (!exampleSameDevice(h, g)) return 0;
    if (g->open) {
        if (!CU_HOST_HAS_FN(h, paramEndEdit)) return 0;
        g->open = 0;
        h->paramEndEdit(g->insert, g->param);
    }
    if (!requestedWrite && !g->preparedRead) return 1;
    g->armedHere = g->preparedRead = 0;
    if (!stillOwned || !exampleBar(h, g, &bar) ||
        !CU_HOST_HAS_FN(h, setInsertWriteEnabled) || !CU_HOST_HAS_FN(h, setInsertReadEnabled)) return 0;
    if (bar.writeEnabled) {
        if (!requestedWrite || (!g->writeVerified && bar.writeActive)) return 0;
        h->setInsertWriteEnabled(g->insert, 0);
        if (!exampleBar(h, g, &bar) || bar.writeEnabled) return 0;
    } else if (g->writeVerified || bar.writeActive) {
        /* W disappeared after arming, or another writer is active. */
        return 0;
    }
    /* Read may have succeeded even if the host refused Write. */
    if (bar.readEnabled != g->readBefore) h->setInsertReadEnabled(g->insert, g->readBefore);
    return exampleBar(h, g, &bar) && !bar.writeEnabled && bar.readEnabled == g->readBefore;
}

/* Call once after approval. Do not start a gesture until playback is confirmed.
   On any failure call exampleFinish, even if only the R change took effect. */
static inline int exampleArm(const CuHost* h, ExampleGesture* g, int allowSwitchChanges)
{
    CuInsertTopbarState bar;
    if (g->spent) return 0;
    g->spent = 1;
    if (!exampleTarget(h, g, &bar) || bar.writeActive || bar.writeEnabled != g->writeBefore ||
        bar.readEnabled != g->readBefore) return 0;
    if (bar.writeEnabled) { g->ready = 1; return 1; }
    if (!allowSwitchChanges || !CU_HOST_HAS_FN(h, setInsertWriteEnabled) ||
        !CU_HOST_HAS_FN(h, setInsertReadEnabled)) return 0;
    if (!bar.readEnabled) {
        g->preparedRead = 1;
        h->setInsertReadEnabled(g->insert, 1);
        if (!exampleTarget(h, g, &bar) || !bar.readEnabled || bar.writeEnabled || bar.writeActive) return 0;
    }
    g->armedHere = 1;
    h->setInsertWriteEnabled(g->insert, 1);
    g->ready = exampleTarget(h, g, &bar) && bar.readEnabled && bar.writeEnabled && !bar.writeActive;
    g->writeVerified = g->ready;
    return g->ready;
}

/* Call on UI ticks after successful arming. timeMs is monotonic elapsed time
   from the confirmed gesture start. Return 1 to continue, 0 at the last point,
   -1 on refusal. Stop and call exampleFinish on either terminal result. */
static inline int exampleTick(const CuHost* h, ExampleGesture* g, uint32_t timeMs)
{
    CuInsertTopbarState bar;
    uint32_t i;
    double value;
    if (!g->ready) return -1;
    g->ready = 0;
    if (timeMs < g->lastMs || !exampleTarget(h, g, &bar) || !bar.writeEnabled ||
        bar.readEnabled != (g->writeBefore ? g->readBefore : 1)) return -1;
    /* A controller can still echo values after Cubase stops writing.
       The indicator is advisory. Treat loss as a possible partial take. */
    if (bar.writeActive) g->writeSeen = 1;
    else if (g->writeSeen) return -1;
    g->lastMs = timeMs;
    if (!g->open) {
        if (bar.writeActive || timeMs != 0) return -1;
        g->open = 1;
        h->paramBeginEdit(g->insert, g->param);
        if (!exampleTarget(h, g, &bar) || !bar.writeEnabled ||
            bar.readEnabled != (g->writeBefore ? g->readBefore : 1)) return -1;
    }
    value = g->points[g->count - 1].value;
    for (i = 1; i < g->count; ++i) {
        const ExamplePoint a = g->points[i - 1], b = g->points[i];
        if (timeMs < b.ms) {
            value = a.value + (b.value - a.value) * (timeMs - a.ms) / (b.ms - a.ms);
            break;
        }
    }
    h->paramPerformEdit(g->insert, g->param, value);
    g->ready = i < g->count;
    return g->ready;
}
