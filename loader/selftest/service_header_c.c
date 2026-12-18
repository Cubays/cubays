/* The service headers compiled as C11 (their layout checks run as _Static_assert, CU_SVC_HAS / CU_SVC_HAS_FN expand as
   C): service_selftest.cpp compares the sizes C sees with C++'s and checks the macro results. */
#include <cubays/cubays.h>
#include <cubays/service_internals.h>

size_t serviceHeaderCSize(void) { return sizeof(CuInternalsApi); }
size_t serviceHeaderCHostOffset(void) { return offsetof(CuHost, service); }

static int cOne(void) { return 1; }
static size_t cCount(const void* vt, size_t max) { (void)vt; (void)max; return 9; }

/* Bit 0: symbolsTrusted present; 1: trustNote inside but NULL; 2: vtableSlotCount past a truncated structSize;
   3: NULL table; 4: CU_SVC_HAS on the field inside. Expected 0x11 (bits 0 and 4 set). */
unsigned serviceHeaderCMacros(void)
{
    CuInternalsApi in = { 0 };
    const CuInternalsApi* p = &in;
    const CuInternalsApi* none = NULL;
    unsigned r = 0;
    in.abiVersion = CU_INTERNALS_API_VERSION;
    in.structSize = (uint32_t)offsetof(CuInternalsApi, vtableSlotCount);
    in.symbolsTrusted = cOne;
    in.vtableSlotCount = cCount;   /* in memory, past structSize: must never count */
    if (CU_SVC_HAS_FN(CuInternalsApi, p, symbolsTrusted)) r |= 1u;
    if (CU_SVC_HAS_FN(CuInternalsApi, p, trustNote)) r |= 2u;
    if (CU_SVC_HAS_FN(CuInternalsApi, p, vtableSlotCount)) r |= 4u;
    if (CU_SVC_HAS_FN(CuInternalsApi, none, symbolsTrusted)) r |= 8u;
    if (CU_SVC_HAS(CuInternalsApi, p, trustNote)) r |= 16u;
    return r;
}
