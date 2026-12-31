#pragma once
// Every built-in core service, one line each: X(its Desc in its core file, name macro, version macro, SDK header).
// service.cpp registers exactly these (and checks each Desc against its line); the service selftest checks that each
// header exists under sdk/include, defines the name, and that docs/API-INDEX.md has a table row naming the service.
// A new category adds its line here, its header and its core file. The name / version macros come from the header.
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
#include <cubays/service_sampler.h>
#include <cubays/service_global.h>
#include <cubays/service_time.h>
#include <cubays/service_project.h>
#include <cubays/service_view.h>
#include <cubays/service_song.h>
#include <cubays/service_history.h>
#include <cubays/service_expression.h>
#include <cubays/service_pattern.h>
// --- Step 2 colour, popup & skin services (custom-step2) ---
#include <cubays/service_color.h>
#include <cubays/service_color_popup.h>
#include <cubays/service_skin.h>
#include <cubays/service_image.h>
#include <cubays/service_backdrop.h>
#include <cubays/service_marks.h>
#include <cubays/service_popup.h>
#include <cubays/service_modifiers.h>
#include <cubays/service_commands.h>
#include <cubays/service_mixdown.h>
#include <cubays/service_meters.h>
#include <cubays/service_settings.h>
#include <cubays/service_tab_light.h>

#define CU_CORE_SERVICES(X) \
    X(kInternalsService, CU_SVC_INTERNALS_NAME, CU_INTERNALS_API_VERSION, "cubays/service_internals.h") \
    X(kPluginsService, CU_SVC_PLUGINS_NAME, CU_PLUGINS_API_VERSION, "cubays/service_plugins.h") \
    X(kMixerService, CU_SVC_MIXER_NAME, CU_MIXER_API_VERSION, "cubays/service_mixer.h") \
    X(kChainService, CU_SVC_CHAIN_NAME, CU_CHAIN_API_VERSION, "cubays/service_chain.h") \
    X(kModulationService, CU_SVC_MODULATION_NAME, CU_MODULATION_API_VERSION, "cubays/service_modulation.h") \
    X(kQuickControlsService, CU_SVC_QUICK_CONTROLS_NAME, CU_QUICK_CONTROLS_API_VERSION, "cubays/service_quick_controls.h") \
    X(kMixerHistoryService, CU_SVC_MIXER_HISTORY_NAME, CU_MIXER_HISTORY_API_VERSION, "cubays/service_mixer_history.h") \
    X(kArrangeService, CU_SVC_ARRANGE_NAME, CU_ARRANGE_API_VERSION, "cubays/service_arrange.h") \
    X(kAutomationService, CU_SVC_AUTOMATION_NAME, CU_AUTOMATION_API_VERSION, "cubays/service_automation.h") \
    X(kAudioService, CU_SVC_AUDIO_NAME, CU_AUDIO_API_VERSION, "cubays/service_audio.h") \
    X(kSamplerService, CU_SVC_SAMPLER_NAME, CU_SAMPLER_API_VERSION, "cubays/service_sampler.h") \
    X(kGlobalService, CU_SVC_GLOBAL_NAME, CU_GLOBAL_API_VERSION, "cubays/service_global.h") \
    X(kTimeService, CU_SVC_TIME_NAME, CU_TIME_API_VERSION, "cubays/service_time.h") \
    X(kProjectService, CU_SVC_PROJECT_NAME, CU_PROJECT_API_VERSION, "cubays/service_project.h") \
    X(kViewService, CU_SVC_VIEW_NAME, CU_VIEW_API_VERSION, "cubays/service_view.h") \
    X(kSongService, CU_SVC_SONG_NAME, CU_SONG_API_VERSION, "cubays/service_song.h") \
    X(kHistoryService, CU_SVC_HISTORY_NAME, CU_HISTORY_API_VERSION, "cubays/service_history.h") \
    X(kExpressionService, CU_SVC_EXPRESSION_NAME, CU_EXPRESSION_API_VERSION, "cubays/service_expression.h") \
    X(kPatternService, CU_SVC_PATTERN_NAME, CU_PATTERN_API_VERSION, "cubays/service_pattern.h") \
    X(kModifiersService, CU_SVC_MODIFIERS_NAME, CU_MODIFIERS_API_VERSION, "cubays/service_modifiers.h") \
    X(kColorService, CU_SVC_COLOR_NAME, CU_COLOR_API_VERSION, "cubays/service_color.h") \
    X(kColorPopupService, CU_SVC_COLOR_POPUP_NAME, CU_COLOR_POPUP_API_VERSION, "cubays/service_color_popup.h") \
    X(kSkinService, CU_SVC_SKIN_NAME, CU_SKIN_API_VERSION, "cubays/service_skin.h") \
    X(kImageService, CU_SVC_IMAGE_NAME, CU_IMAGE_API_VERSION, "cubays/service_image.h") \
    X(kBackdropService, CU_SVC_BACKDROP_NAME, CU_BACKDROP_API_VERSION, "cubays/service_backdrop.h") \
    X(kMarksService, CU_SVC_MARKS_NAME, CU_MARKS_API_VERSION, "cubays/service_marks.h") \
    X(kPopupService, CU_SVC_POPUP_NAME, CU_POPUP_API_VERSION, "cubays/service_popup.h") \
    X(kCommandsService, CU_SVC_COMMANDS_NAME, CU_COMMANDS_API_VERSION, "cubays/service_commands.h") \
    X(kMixdownService, CU_SVC_MIXDOWN_NAME, CU_MIXDOWN_API_VERSION, "cubays/service_mixdown.h") \
    X(kMetersService, CU_SVC_METERS_NAME, CU_METERS_API_VERSION, "cubays/service_meters.h") \
    X(kTabLightService, CU_SVC_TAB_LIGHT_NAME, CU_TAB_LIGHT_API_VERSION, "cubays/service_tab_light.h") \
    X(kSettingsService, CU_SVC_SETTINGS_NAME, CU_SETTINGS_API_VERSION, "cubays/service_settings.h")
