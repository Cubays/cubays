/* The service headers compiled as C11 (their layout checks run as _Static_assert, CU_SVC_HAS / CU_SVC_HAS_FN expand as
   C): service_selftest.cpp compares the sizes C sees with C++'s and checks the macro results. */
#include <cubays/cubays.h>
#include <cubays/service_internals.h>
#include <cubays/service_plugins.h>
#include <cubays/service_mixer.h>
#include <cubays/service_chain.h>
#include <cubays/service_modulation.h>
#include <cubays/service_quick_controls.h>
#include <cubays/service_mixer_history.h>
#include <cubays/service_arrange.h>
#include <cubays/service_automation.h>
#include <cubays/service_audio.h>
#include <cubays/service_global.h>
#include <cubays/service_time.h>
#include <cubays/service_project.h>
#include <cubays/service_view.h>
#include <cubays/service_mixdown.h>
#include <cubays/service_meters.h>
#include <cubays/service_song.h>
#include <cubays/service_history.h>
#include <cubays/service_expression.h>
#include <cubays/service_pattern.h>
/* --- Step 2 colour, popup & skin service headers compiled as C11 (custom-step2) --- */
#include <cubays/service_color.h>
#include <cubays/service_color_popup.h>
#include <cubays/service_skin.h>
#include <cubays/service_image.h>
#include <cubays/service_backdrop.h>
#include <cubays/service_popup.h>
#include <cubays/service_settings.h>

size_t serviceHeaderCSize(void) { return sizeof(CuInternalsApi); }
size_t serviceHeaderCHostOffset(void) { return offsetof(CuHost, service); }
size_t servicePluginsHeaderCSize(void) { return sizeof(CuPluginsApi); }
size_t serviceMixerHistoryHeaderCSize(void) { return sizeof(CuMixerHistoryApi); }
size_t serviceArrangeHeaderCSize(void) { return sizeof(CuArrangeApi); }
size_t serviceAutomationHeaderCSize(void) { return sizeof(CuAutomationApi); }
size_t serviceAudioHeaderCSize(void) { return sizeof(CuAudioApi); }
size_t serviceGlobalHeaderCSize(void) { return sizeof(CuGlobalApi); }
size_t serviceTimeHeaderCSize(void) { return sizeof(CuTimeApi); }
size_t serviceMixerHeaderCSize(void) { return sizeof(CuMixerApi); }
size_t serviceChainHeaderCSize(void) { return sizeof(CuChainApi); }
size_t serviceModulationHeaderCSize(void) { return sizeof(CuModulationApi) + sizeof(CuModulation); }
size_t serviceQuickControlsHeaderCSize(void) { return sizeof(CuQuickControlsApi) + sizeof(CuQuickControl); }
size_t serviceProjectHeaderCSize(void) { return sizeof(CuProjectApi); }
size_t serviceViewHeaderCSize(void) { return sizeof(CuViewApi); }
size_t serviceSongHeaderCSize(void) { return sizeof(CuSongApi); }
size_t serviceMixdownHeaderCSize(void) { return sizeof(CuMixdownApi); }
size_t serviceHistoryHeaderCSize(void) { return sizeof(CuHistoryApi); }
size_t serviceExpressionHeaderCSize(void) { return sizeof(CuExpressionApi); }
size_t servicePatternHeaderCSize(void) { return sizeof(CuPatternApi); }
size_t serviceHeaderCColorSize(void) { return sizeof(CuColorApi); }
size_t serviceHeaderCColorPopupSize(void) { return sizeof(CuColorPopupApi); }
size_t serviceHeaderCSkinSize(void) { return sizeof(CuSkinApi); }
size_t serviceHeaderCImageSize(void) { return sizeof(CuImageApi) + sizeof(CuImageInfo); }
size_t serviceHeaderCBackdropSize(void) { return sizeof(CuBackdropApi) + sizeof(CuBackdropDesc); }
size_t serviceHeaderCPopupSize(void) { return sizeof(CuPopupApi) + sizeof(CuPopupDesc); }
size_t serviceHeaderCSettingsSize(void) { return sizeof(CuSettingsApi) + sizeof(CuSettingOption); }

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
