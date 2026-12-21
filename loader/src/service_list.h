#pragma once
// Every built-in core service, one line each: X(its Desc in its core file, name macro, version macro, SDK header).
// service.cpp registers exactly these (and checks each Desc against its line); the service selftest checks that each
// header exists under sdk/include, defines the name, and that docs/API-INDEX.md has a table row naming the service.
// A new category adds its line here, its header and its core file. The name / version macros come from the header.
#include <cubays/service_internals.h>
#include <cubays/service_plugins.h>
#include <cubays/service_mixer_history.h>
#include <cubays/service_project_identity.h>
// --- Step 2 colour, popup & skin services (custom-step2) ---
#include <cubays/service_color.h>
#include <cubays/service_color_popup.h>
#include <cubays/service_skin.h>

#define CU_CORE_SERVICES(X) \
    X(kInternalsService, CU_SVC_INTERNALS_NAME, CU_INTERNALS_API_VERSION, "cubays/service_internals.h") \
    X(kPluginsService, CU_SVC_PLUGINS_NAME, CU_PLUGINS_API_VERSION, "cubays/service_plugins.h") \
    X(kMixerHistoryService, CU_SVC_MIXER_HISTORY_NAME, CU_MIXER_HISTORY_API_VERSION, "cubays/service_mixer_history.h") \
    X(kProjectIdentityService, CU_SVC_PROJECT_IDENTITY_NAME, CU_PROJECT_IDENTITY_API_VERSION, "cubays/service_project_identity.h") \
    X(kColorService, CU_SVC_COLOR_NAME, CU_COLOR_API_VERSION, "cubays/service_color.h") \
    X(kColorPopupService, CU_SVC_COLOR_POPUP_NAME, CU_COLOR_POPUP_API_VERSION, "cubays/service_color_popup.h") \
    X(kSkinService, CU_SVC_SKIN_NAME, CU_SKIN_API_VERSION, "cubays/service_skin.h")
