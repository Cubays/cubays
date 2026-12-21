/* GPL version 3 with the additional permissions in LICENSE-EXCEPTION.
 * Offline contract test. No DAW, project, plug-in or input device needed. */
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Failed at line %d: %s\n", __LINE__, #x); return 1; } } while (0)
#include "reviewed_gesture.h"
#include <math.h>

struct CuTrack_ { int unused; };
struct CuInsert_ { int unused; };
static struct CuTrack_ track;
static struct CuInsert_ insert;
static CuHost h;
static CuPluginsApi plugins;
static CuDeviceId device = 1;
static int generation = 9, active = 1, writeOn, readOn, writing, modulated, undo;
static int begins, ends, sends, switches;
static int rejectRead, rejectWrite, missingReadAtArm;
static double last;

static const void* service(const CuHost* self, const char* name, uint32_t version)
{
    return self == &h && version == 1 && !strcmp(name, CU_SVC_PLUGINS_NAME) ? &plugins : NULL;
}
static CuInsert at(CuTrack t, int slot) { return t == &track && slot == 2 ? &insert : NULL; }
static CuDeviceId id(CuInsert i) { return i == &insert ? device : 0; }
static int enabled(CuInsert i) { return i == &insert && active; }
static int undoing(void) { return undo; }
static int info(CuInsert i, int index, CuParamInfo* p)
{
    if (i != &insert) return -1;
    if (index == CU_PARAM_GENERATION && !p) return generation;
    if (index != 3 || !p) return -1;
    memset(p, 0, sizeof(*p));
    p->id = 8;
    p->flags = 1;
    return 0;
}
static int root(CuInsert i, uint32_t key, double* value)
{
    *value = 0.5;
    return i == &insert && key == 8 ? modulated : -1;
}
static int topbar(CuInsert i, CuInsertTopbarState* b)
{
    if (i != &insert || b->structSize != sizeof(*b)) return -1;
    b->hasAutomation = 1;
    b->writeEnabled = writeOn;
    b->readEnabled = readOn;
    b->writeActive = writing;
    return 0;
}
static void setWrite(CuInsert i, int on)
{
    if (i != &insert) return;
    ++switches;
    if (on && !readOn) missingReadAtArm = 1;
    if (!on || !rejectWrite) writeOn = on;
}
static void setRead(CuInsert i, int on)
{
    if (i != &insert) return;
    ++switches;
    if (!on || !rejectRead) readOn = on;
}
static void begin(CuInsert i, uint32_t p) { if (i == &insert && p == 8) ++begins; }
static void sendValue(CuInsert i, uint32_t p, double v)
{
    if (i == &insert && p == 8) { ++sends; last = v; }
}
static void end(CuInsert i, uint32_t p) { if (i == &insert && p == 8) ++ends; }

int main(void)
{
    ExamplePoint points[] = {{0, 0.25}, {100, 0.75}, {200, 0.5}};
    ExampleGesture g;
    int before;
#define PREVIEW() examplePreview(&h, &track, 2, 3, 8, points, 3, &g)
    h.apiVersion = CUBAYS_API_VERSION;
    h.structSize = sizeof(h);
    h.insertAt = at;
    h.insertActive = enabled;
    h.paramInfo = info;
    h.paramRootValue = root;
    h.insertTopbarState = topbar;
    h.undoInProgress = undoing;
    h.setInsertWriteEnabled = setWrite;
    h.setInsertReadEnabled = setRead;
    h.paramBeginEdit = begin;
    h.paramPerformEdit = sendValue;
    h.paramEndEdit = end;
    CHECK(!PREVIEW());
    h.service = service;
    plugins.abiVersion = CU_PLUGINS_API_VERSION;
    plugins.structSize = CU_SERVICE_HEADER_SIZE;
    plugins.deviceIdOfInsert = id;
    CHECK(!PREVIEW());
    plugins.structSize = sizeof(plugins);
    points[1].value = NAN;
    CHECK(!PREVIEW());
    points[1].value = 0.75;
    points[1].ms = 39;
    CHECK(!PREVIEW());
    points[1].ms = 100;
    modulated = 1;
    CHECK(!PREVIEW());
    modulated = 0;
    writing = 1;
    CHECK(!PREVIEW());
    writing = 0;
    undo = 1;
    CHECK(!PREVIEW());
    undo = 0;
    CHECK(PREVIEW() && !begins && !switches);
    ++device;
    CHECK(!exampleArm(&h, &g, 1) && !switches);
    CHECK(PREVIEW());
    ++generation;
    CHECK(!exampleArm(&h, &g, 1) && !switches);
    CHECK(PREVIEW() && !exampleArm(&h, &g, 0));
    CHECK(!exampleArm(&h, &g, 1) && exampleTick(&h, &g, 0) == -1);
    CHECK(PREVIEW() && exampleArm(&h, &g, 1) && writeOn && readOn);
    points[0].value = 0.9;
    CHECK(exampleTick(&h, &g, 0) == 1 && last == 0.25);
    CHECK(exampleTick(&h, &g, 50) == 1 && last == 0.5);
    CHECK(exampleTick(&h, &g, 200) == 0 && last == 0.5);
    CHECK(exampleTick(&h, &g, 201) == -1 && sends == 3);
    CHECK(exampleFinish(&h, &g, 1) && !writeOn && !readOn && switches == 4);
    CHECK(exampleFinish(&h, &g, 1) && ends == 1 && begins == 1);
    writeOn = readOn = 1;
    CHECK(PREVIEW() && exampleArm(&h, &g, 0) && exampleTick(&h, &g, 0) == 1);
    ++generation;
    CHECK(exampleTick(&h, &g, 50) == -1);
    CHECK(exampleFinish(&h, &g, 1) && begins == ends && writeOn && switches == 4);
    CHECK(PREVIEW() && exampleArm(&h, &g, 0) && exampleTick(&h, &g, 0) == 1);
    CHECK(exampleTick(&h, &g, 80) == 1 && exampleTick(&h, &g, 40) == -1);
    CHECK(exampleFinish(&h, &g, 1) && writeOn && readOn && begins == ends);
    writeOn = readOn = 0;
    CHECK(PREVIEW() && exampleArm(&h, &g, 1) && exampleTick(&h, &g, 0) == 1);
    ++generation;
    CHECK(exampleTick(&h, &g, 40) == -1);
    CHECK(exampleFinish(&h, &g, 1) && !writeOn && !readOn && begins == ends);
    CHECK(PREVIEW() && exampleArm(&h, &g, 1) && exampleTick(&h, &g, 0) == 1);
    writing = 1;
    CHECK(exampleTick(&h, &g, 50) == 1 && g.writeSeen);
    before = sends;
    writing = 0;
    CHECK(exampleTick(&h, &g, 100) == -1 && sends == before);
    CHECK(exampleFinish(&h, &g, 1) && begins == ends && !writeOn && !readOn);
    CHECK(PREVIEW() && exampleArm(&h, &g, 1) && exampleTick(&h, &g, 0) == 1);
    before = switches;
    writeOn = 0;
    CHECK(exampleTick(&h, &g, 10) == -1);
    CHECK(!exampleFinish(&h, &g, 0) && switches == before && begins == ends);
    CHECK(PREVIEW() && exampleArm(&h, &g, 1));
    ++device;
    CHECK(exampleTick(&h, &g, 0) == -1 && !exampleFinish(&h, &g, 1));
    CHECK(switches == before + 1);

    /* A refused Read must never lead to an attempt to arm Write. */
    readOn = writeOn = 0;
    before = switches;
    rejectRead = 1;
    CHECK(PREVIEW() && !exampleArm(&h, &g, 1) && !readOn && !writeOn);
    CHECK(exampleFinish(&h, &g, 1) && switches == before + 1);
    rejectRead = 0;

    /* If Write fails, release only the Read switch acquired here. */
    before = switches;
    rejectWrite = 1;
    CHECK(PREVIEW() && !exampleArm(&h, &g, 1) && readOn && !writeOn);
    CHECK(exampleTick(&h, &g, 0) == -1);
    CHECK(exampleFinish(&h, &g, 1) && !readOn && !writeOn && switches == before + 3);
    CHECK(exampleFinish(&h, &g, 1) && switches == before + 3);
    CHECK(PREVIEW() && !exampleArm(&h, &g, 1) && readOn && !writeOn);
    before = switches;
    writing = 1;
    CHECK(!exampleFinish(&h, &g, 1) && readOn && switches == before);
    writing = readOn = 0;
    CHECK(PREVIEW() && !exampleArm(&h, &g, 1) && readOn && !writeOn);
    before = switches;
    CHECK(!exampleFinish(&h, &g, 0) && readOn && switches == before);
    CHECK(PREVIEW() && !exampleArm(&h, &g, 1));
    CHECK(exampleFinish(&h, &g, 1) && readOn && !writeOn && switches == before + 1);
    rejectWrite = 0;
    before = switches;
    CHECK(PREVIEW() && exampleArm(&h, &g, 1) && readOn && writeOn);
    CHECK(exampleFinish(&h, &g, 1) && readOn && !writeOn && switches == before + 2);

    /* A switch changed by the user invalidates the approved state. */
    readOn = 0;
    CHECK(PREVIEW() && exampleArm(&h, &g, 1));
    before = switches;
    writeOn = 0;
    CHECK(!exampleFinish(&h, &g, 1) && readOn && switches == before);
    CHECK(PREVIEW() && exampleArm(&h, &g, 1));
    before = switches;
    readOn = 0;
    CHECK(exampleTick(&h, &g, 0) == -1);
    CHECK(!exampleFinish(&h, &g, 0) && switches == before && writeOn && !readOn);
    CHECK(!missingReadAtArm && begins == ends);
    puts("Insert automation example passed (offline)");
    return 0;
}
