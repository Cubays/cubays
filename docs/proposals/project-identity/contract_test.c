/* GPL version 3 with the additional permissions in LICENSE-EXCEPTION.
 * Offline contract test. No DAW, project, plug-in or input device needed. */
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Failed at line %d: %s\n", __LINE__, #x); return 1; } } while (0)
#include "service_project_identity.h"

static CuHost host;
static CuProjectIdentityApi table;
static const void* service(const CuHost* h, const char* name, uint32_t version)
{
    return h == &host && !strcmp(name, CU_SVC_PROJECT_IDENTITY_NAME) &&
           version == CU_PROJECT_IDENTITY_API_VERSION ? &table : NULL;
}


/* Synthetic, already-canonical names. No disk access or path normalization. */
static const char original[] = "T:/Fixture/Take.cpr";
static const char version[] = "T:/Fixture/Take-01.cpr";
static const char* file = original;
static CuProjectIdentity live = {sizeof(live), 0, 1, 1};
static int state = CU_ID_OK;

static int snapshot(const CuHost* h, CuProjectIdentity* out)
{
    if (h != &host || !out || out->structSize < sizeof(*out)) return CU_ID_INVALID;
    if (state != CU_ID_OK) return state;
    *out = live;
    return CU_ID_OK;
}

static int validate(const CuHost* h, const CuProjectIdentity* expected)
{
    CuProjectIdentity now = {sizeof(now), 0, 0, 0};
    int rc = snapshot(h, &now);
    return rc == CU_ID_OK ? cuIdentityCheck(expected, &now) : rc;
}

static int matches(const CuHost* h, const CuProjectIdentity* expected, const char* path)
{
    int rc = validate(h, expected);
    if (rc != CU_ID_OK) return rc;
    if (!path || strncmp(path, "T:/", 3)) return CU_ID_INVALID;
    return !strcmp(file, path) ? CU_ID_OK : CU_ID_DIFFERENT;
}

static int activeProjectFile(const CuHost* h, const CuProjectIdentity* expected,
                             char* buf, uint32_t cap, uint32_t* required)
{
    int rc = validate(h, expected);
    if (rc != CU_ID_OK) return rc;
    if (!required || (!buf && cap)) return CU_ID_INVALID;
    *required = (uint32_t)strlen(file) + 1;
    if (cap < *required) return CU_ID_SHORT;
    memcpy(buf, file, *required);
    return CU_ID_OK;
}

int main(void)
{
    const CuProjectIdentityApi* a;
    CuProjectIdentity id = {sizeof(id), 0, 0, 0};
    char buf[64] = "untouched";
    uint32_t n = 0;
    host.apiVersion = CUBAYS_API_VERSION;
    host.structSize = sizeof(host);
    CHECK(!cuGetProjectIdentityApi(&host));
    host.service = service;
    table.structSize = CU_SERVICE_HEADER_SIZE;
    CHECK(!cuGetProjectIdentityApi(&host));
    table.abiVersion = CU_PROJECT_IDENTITY_API_VERSION;
    table.snapshot = snapshot;
    table.matches = matches;
    table.activeProjectFile = activeProjectFile;
    a = cuGetProjectIdentityApi(&host);
    CHECK(a && !CU_SVC_HAS_FN(CuProjectIdentityApi, a, snapshot));
    table.structSize = sizeof(table);
    CHECK(CU_SVC_HAS_FN(CuProjectIdentityApi, a, snapshot));
    CHECK(CU_SVC_HAS_FN(CuProjectIdentityApi, a, matches));
    CHECK(CU_SVC_HAS_FN(CuProjectIdentityApi, a, activeProjectFile));
    CHECK(a->snapshot(&host, &id) == CU_ID_OK);
    CHECK(a->matches(&host, &id, original) == CU_ID_OK);
    CHECK(a->matches(&host, &id, version) == CU_ID_DIFFERENT);
    CHECK(a->matches(&host, &id, "Take.cpr") == CU_ID_INVALID);
    CHECK(a->matches(NULL, &id, original) == CU_ID_INVALID);
    CHECK(a->activeProjectFile(&host, &id, NULL, 0, &n) == CU_ID_SHORT && n == sizeof(original));
    CHECK(a->activeProjectFile(&host, &id, buf, n - 1, &n) == CU_ID_SHORT);
    CHECK(!strcmp(buf, "untouched"));
    state = CU_ID_BUSY;
    CHECK(a->matches(&host, &id, original) == CU_ID_BUSY);
    state = CU_ID_OK;
    file = version;
    ++live.revision;
    CHECK(a->activeProjectFile(&host, &id, buf, sizeof(buf), &n) == CU_ID_STALE);
    CHECK(!strcmp(buf, "untouched"));
    file = original;
    ++live.revision; /* switch back between calls */
    CHECK(a->matches(&host, &id, original) == CU_ID_STALE);
    CHECK(a->snapshot(&host, &id) == CU_ID_OK);
    CHECK(a->activeProjectFile(&host, &id, buf, sizeof(buf), &n) == CU_ID_OK);
    CHECK(n == sizeof(original) && !strcmp(buf, original));
    ++live.project; /* close and reopen the same file */
    CHECK(a->matches(&host, &id, original) == CU_ID_STALE);
    state = CU_ID_UNSAVED;
    CHECK(a->snapshot(&host, &id) == CU_ID_UNSAVED);
    state = CU_ID_UNAVAILABLE;
    CHECK(a->matches(&host, &id, original) == CU_ID_UNAVAILABLE);
    state = CU_ID_NO_PROJECT;
    CHECK(a->snapshot(&host, &id) == CU_ID_NO_PROJECT);
    puts("Project identity contract passed (offline)");
    return 0;
}
