/* GPL version 3 with the additional permissions in LICENSE-EXCEPTION.
 * Offline contract test. No DAW, project, plug-in or input device needed. */
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Failed at line %d: %s\n", __LINE__, #x); return 1; } } while (0)
#include "service_transport.h"

static CuHost first, second;
static CuTransportApi api;
static CuTransportSnapshot state = {sizeof(CuTransportSnapshot), CU_TR_STOPPED, 1, 0, 0};
static const CuHost* holder;
static CuPlaybackLease lease, sequence;
static unsigned starts, stops, cancels;

/* In this fixture the observer can distinguish external transitions from
   completion of our own command. A real provider must establish that first. */
static void external(uint32_t phase)
{
    ++state.revision;
    state.phase = phase;
    holder = NULL;
    lease = 0;
}

static int readState(const CuHost* h, CuTransportSnapshot* out)
{
    if (!h || !out || out->structSize < sizeof(*out)) return CU_TR_INVALID;
    *out = state;
    return CU_TR_OK;
}

static int acquire(const CuHost* h, uint64_t revision, CuPlaybackLease* out)
{
    int rc;
    if (!h || !out) return CU_TR_INVALID;
    *out = 0;
    if (lease) return CU_TR_BUSY;
    rc = cuTransportCanAcquire(&state, revision);
    if (rc != CU_TR_OK || state.phase == CU_TR_PLAYING) return rc;
    holder = h;
    *out = lease = ++sequence;
    ++starts;
    ++state.revision;
    state.phase = CU_TR_STARTING;
    return CU_TR_PENDING;
}

static int poll(const CuHost* h, CuPlaybackLease ticket)
{
    if (!ticket || holder != h || lease != ticket) return CU_TR_STALE;
    if (state.recording || state.punchIn) return CU_TR_UNSAFE;
    if (state.phase == CU_TR_STARTING) return CU_TR_PENDING;
    return state.phase == CU_TR_PLAYING ? CU_TR_OK : CU_TR_CHECK;
}

static int release(const CuHost* h, CuPlaybackLease ticket)
{
    int rc;
    if (!ticket) return CU_TR_OK;
    rc = poll(h, ticket);
    if (rc == CU_TR_STALE) return rc;
    holder = NULL;
    lease = 0;
    if (rc == CU_TR_PENDING) ++cancels;
    else if (rc == CU_TR_OK) ++stops;
    else return CU_TR_CHECK;
    external(CU_TR_STOPPED);
    return CU_TR_OK;
}

static const void* service(const CuHost* h, const char* name, uint32_t version)
{
    return h && !strcmp(name, CU_SVC_TRANSPORT_NAME) && version == 1 ? &api : NULL;
}

int main(void)
{
    CuTransportSnapshot before = {sizeof(CuTransportSnapshot), 0, 0, 0, 0};
    CuPlaybackLease token = 0, other = 0;
    const CuTransportApi* t;
    first.apiVersion = CUBAYS_API_VERSION;
    first.structSize = sizeof(first);
    CHECK(!cuGetTransportApi(&first));
    first.service = service;
    api.abiVersion = 1;
    api.structSize = CU_SERVICE_HEADER_SIZE;
    api.acquire = acquire;
    t = cuGetTransportApi(&first);
    CHECK(t && !CU_SVC_HAS_FN(CuTransportApi, t, acquire));
    api.structSize = sizeof(api);
    api.read = readState;
    api.poll = poll;
    api.release = release;
    CHECK(CU_SVC_HAS_FN(CuTransportApi, t, read) && CU_SVC_HAS_FN(CuTransportApi, t, acquire));
    CHECK(CU_SVC_HAS_FN(CuTransportApi, t, poll) && CU_SVC_HAS_FN(CuTransportApi, t, release));
    CHECK(t->read(&first, &before) == CU_TR_OK);
    external(CU_TR_STOPPED);
    CHECK(t->acquire(&first, before.revision, &token) == CU_TR_STALE);
    state.punchIn = 1;
    CHECK(t->acquire(&first, state.revision, &token) == CU_TR_UNSAFE);
    state.punchIn = 0;
    state.recording = 1;
    CHECK(t->acquire(&first, state.revision, &token) == CU_TR_UNSAFE);
    state.recording = 0;
    external(CU_TR_UNKNOWN);
    CHECK(t->acquire(&first, state.revision, &token) == CU_TR_UNSAFE);
    external(CU_TR_PLAYING);
    CHECK(t->acquire(&first, state.revision, &token) == CU_TR_OK && !token);
    CHECK(t->release(&first, token) == CU_TR_OK && !starts && !stops);
    external(CU_TR_STOPPED);
    CHECK(t->acquire(&first, state.revision, &token) == CU_TR_PENDING && token);
    CHECK(t->acquire(&second, state.revision, &other) == CU_TR_BUSY && !other);
    CHECK(t->poll(&first, token) == CU_TR_PENDING && starts == 1);
    CHECK(t->release(&second, token) == CU_TR_STALE);
    CHECK(t->release(&first, token) == CU_TR_OK && cancels == 1 && !stops);
    CHECK(t->acquire(&first, state.revision, &token) == CU_TR_PENDING);
    state.phase = CU_TR_PLAYING;
    ++state.revision;
    CHECK(t->poll(&first, token) == CU_TR_OK);
    CHECK(t->release(&first, token) == CU_TR_OK && stops == 1);
    CHECK(t->release(&first, token) == CU_TR_STALE);
    CHECK(t->acquire(&first, state.revision, &token) == CU_TR_PENDING);
    external(CU_TR_STOPPED);
    external(CU_TR_PLAYING);
    CHECK(t->release(&first, token) == CU_TR_STALE && stops == 1);
    external(CU_TR_STOPPED);
    CHECK(t->acquire(&first, state.revision, &token) == CU_TR_PENDING);
    state.recording = 1;
    CHECK(t->release(&first, token) == CU_TR_CHECK && stops == 1 && cancels == 1);
    puts("Transport contract passed (offline)");
    return 0;
}
