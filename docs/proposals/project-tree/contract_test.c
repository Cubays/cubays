/* GPL version 3 with the additional permissions in LICENSE-EXCEPTION.
 * Offline contract test. No DAW, project, plug-in or input device needed. */
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Failed at line %d: %s\n", __LINE__, #x); return 1; } } while (0)
#include "service_project_tree.h"

static CuHost host;
static CuProjectTreeApi table;
static const void* service(const CuHost* h, const char* name, uint32_t version)
{
    return h == &host && !strcmp(name, CU_SVC_PROJECT_TREE_NAME) &&
           version == CU_PROJECT_TREE_API_VERSION ? &table : NULL;
}


/* Synthetic folder hierarchy. Equal names are deliberate. No music data. */
static const CuTreeTrack rows[] = {
    {sizeof(CuTreeTrack), CU_TREE_FOLDER | CU_TREE_COLLAPSED, 91, 0, 0, 0},
    {sizeof(CuTreeTrack), CU_TREE_FOLDER, 32, 91, 0, 0},
    {sizeof(CuTreeTrack), CU_TREE_HIDDEN | CU_TREE_HAS_PART_COUNT, 88, 32, 1, 0},
    {sizeof(CuTreeTrack), CU_TREE_HAS_LANES | CU_TREE_SELECTED, 64, 0, 0, 0}
};
static const char* labels[] = {"Group", "Sub", "Example", "Example"};
#define ROWS ((uint32_t)(sizeof(rows) / sizeof(rows[0])))
static uint64_t revision = 1;
static int busy, nameReads;

static int snapshot(const CuHost* h, CuTreeSnapshot* out)
{
    if (h != &host || !out || out->structSize < sizeof(*out)) return CU_TREE_INVALID;
    if (busy) return CU_TREE_BUSY;
    out->tracks = ROWS;
    out->revision = revision;
    return CU_TREE_OK;
}
static int valid(const CuHost* h, uint64_t rev)
{
    if (h != &host || !rev) return CU_TREE_INVALID;
    if (busy) return CU_TREE_BUSY;
    return revision == rev ? CU_TREE_OK : CU_TREE_STALE;
}
static int trackAt(const CuHost* h, uint64_t rev, uint32_t i, CuTreeTrack* out)
{
    int rc = valid(h, rev);
    if (rc != CU_TREE_OK) return rc;
    if (!out || out->structSize < sizeof(*out)) return CU_TREE_INVALID;
    if (i >= ROWS) return CU_TREE_RANGE;
    *out = rows[i];
    return CU_TREE_OK;
}
static int partAt(const CuHost* h, uint64_t rev, uint64_t key, uint32_t i, CuTreePart* out)
{
    const CuTreePart result = {sizeof(result), 1, 12, 3, 4, 0};
    int rc = valid(h, rev);
    if (rc != CU_TREE_OK) return rc;
    if (!out || out->structSize < sizeof(*out)) return CU_TREE_INVALID;
    if (key != rows[2].key) return CU_TREE_UNAVAILABLE;
    if (i >= rows[2].midiParts) return CU_TREE_RANGE;
    *out = result;
    return CU_TREE_OK;
}
static int lane(const CuHost* h, uint64_t rev, uint64_t key, uint32_t kind, CuTreeLane* out)
{
    CuTreeLane result = {sizeof(result), 0, 0, 0};
    int rc = valid(h, rev);
    if (rc != CU_TREE_OK) return rc;
    if (!out || out->structSize < sizeof(*out) || kind < CU_TREE_VOLUME || kind > CU_TREE_MUTE)
        return CU_TREE_INVALID;
    if (key != rows[3].key) return CU_TREE_UNAVAILABLE;
    result.exists = kind != CU_TREE_MUTE;
    result.points = kind == CU_TREE_VOLUME ? 7u : 0u;
    *out = result;
    return CU_TREE_OK;
}
static int trackName(const CuHost* h, uint64_t rev, uint64_t key,
                     char* buf, uint32_t cap, uint32_t* required)
{
    uint32_t i;
    int rc = valid(h, rev);
    if (rc != CU_TREE_OK) return rc;
    if (!required || (!buf && cap)) return CU_TREE_INVALID;
    for (i = 0; i < ROWS; ++i) {
        if (rows[i].key != key) continue;
        ++nameReads;
        *required = (uint32_t)strlen(labels[i]) + 1;
        if (cap < *required) return CU_TREE_SHORT;
        memcpy(buf, labels[i], *required);
        return CU_TREE_OK;
    }
    return CU_TREE_UNAVAILABLE;
}

int main(void)
{
    const CuProjectTreeApi* a;
    CuTreeSnapshot tree = {sizeof(tree), 0, 0};
    CuTreeTrack track = {sizeof(track), 0, 0, 0, 0, 0};
    CuTreePart part = {sizeof(part), 0, 0, 0, 0, 0};
    CuTreeLane summary = {sizeof(summary), 0, 0, 0};
    uint64_t parent, child, channel, rev;
    char label[32] = "untouched", second[32];
    uint32_t need = 0;
    host.apiVersion = CUBAYS_API_VERSION;
    host.structSize = sizeof(host);
    CHECK(!cuGetProjectTreeApi(&host));
    host.service = service;
    table.structSize = CU_SERVICE_HEADER_SIZE;
    CHECK(!cuGetProjectTreeApi(&host));
    table.abiVersion = CU_PROJECT_TREE_API_VERSION;
    table.snapshot = snapshot;
    table.trackAt = trackAt;
    table.partAt = partAt;
    table.lane = lane;
    table.trackName = trackName;
    a = cuGetProjectTreeApi(&host);
    CHECK(a && !CU_SVC_HAS_FN(CuProjectTreeApi, a, snapshot));
    table.structSize = sizeof(table);
    CHECK(CU_SVC_HAS_FN(CuProjectTreeApi, a, snapshot));
    CHECK(CU_SVC_HAS_FN(CuProjectTreeApi, a, trackAt));
    CHECK(CU_SVC_HAS_FN(CuProjectTreeApi, a, partAt));
    CHECK(CU_SVC_HAS_FN(CuProjectTreeApi, a, lane));
    CHECK(CU_SVC_HAS_FN(CuProjectTreeApi, a, trackName));
    CHECK(a->snapshot(&host, &tree) == CU_TREE_OK && tree.tracks == 4);
    rev = tree.revision;
    CHECK(a->trackAt(&host, rev, 0, &track) == CU_TREE_OK && !track.parent);
    CHECK((track.flags & CU_TREE_COLLAPSED) && (track.flags & CU_TREE_FOLDER));
    parent = track.key;
    CHECK(a->trackAt(&host, rev, 1, &track) == CU_TREE_OK && track.parent == parent);
    parent = track.key;
    CHECK(a->trackAt(&host, rev, 2, &track) == CU_TREE_OK && track.parent == parent);
    CHECK((track.flags & CU_TREE_HIDDEN) && (track.flags & CU_TREE_HAS_PART_COUNT));
    child = track.key;
    CHECK(track.midiParts == 1 && a->partAt(&host, rev, child, 0, &part) == CU_TREE_OK);
    CHECK(part.selected && part.notes == 12 && part.selectedNotes == 3 && part.controllers == 4);
    CHECK(a->partAt(&host, rev, child, 1, &part) == CU_TREE_RANGE);
    CHECK(a->trackAt(&host, rev, 3, &track) == CU_TREE_OK && (track.flags & CU_TREE_HAS_LANES));
    channel = track.key;
    CHECK(child != channel && !track.parent && (track.flags & CU_TREE_SELECTED));
    CHECK(a->trackAt(&host, rev, tree.tracks, &track) == CU_TREE_RANGE);
    CHECK(a->lane(&host, rev, channel, CU_TREE_VOLUME, &summary) == CU_TREE_OK);
    CHECK(summary.exists && summary.points == 7);
    CHECK(a->lane(&host, rev, channel, CU_TREE_PAN, &summary) == CU_TREE_OK);
    CHECK(summary.exists && !summary.points);
    CHECK(a->lane(&host, rev, channel, CU_TREE_MUTE, &summary) == CU_TREE_OK);
    CHECK(!summary.exists && !summary.points);
    CHECK(a->lane(&host, rev, child, CU_TREE_VOLUME, &summary) == CU_TREE_UNAVAILABLE);
    CHECK(!nameReads);
    CHECK(a->trackName(&host, rev, channel, NULL, 0, &need) == CU_TREE_SHORT);
    CHECK(a->trackName(&host, rev, channel, label, need - 1, &need) == CU_TREE_SHORT);
    CHECK(!strcmp(label, "untouched"));
    CHECK(a->trackName(&host, rev, channel, label, sizeof(label), &need) == CU_TREE_OK);
    CHECK(a->trackName(&host, rev, child, second, sizeof(second), &need) == CU_TREE_OK);
    CHECK(!strcmp(label, second));
    busy = 1;
    CHECK(a->snapshot(&host, &tree) == CU_TREE_BUSY);
    busy = 0;
    ++revision; /* changed selection or project during enumeration */
    CHECK(a->trackAt(&host, rev, 0, &track) == CU_TREE_STALE && track.key == channel);
    CHECK(a->partAt(&host, rev, child, 0, &part) == CU_TREE_STALE);
    CHECK(a->lane(&host, rev, channel, CU_TREE_VOLUME, &summary) == CU_TREE_STALE);
    CHECK(a->trackName(&host, rev, channel, label, sizeof(label), &need) == CU_TREE_STALE);
    CHECK(a->trackAt(NULL, revision, 0, &track) == CU_TREE_INVALID);
    puts("Project tree contract passed (offline)");
    return 0;
}
