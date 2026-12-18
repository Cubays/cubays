#pragma once
// Every built-in core service, one line each: X(its Desc in its core file, name macro, version macro, SDK header).
// service.cpp registers exactly these (and checks each Desc against its line); the service selftest checks that each
// header exists under sdk/include, defines the name, and that docs/API-INDEX.md has a table row naming the service.
// A new category adds its line here, its header and its core file. The name / version macros come from the header.
#include <cubays/service_internals.h>

#define CU_CORE_SERVICES(X) \
    X(kInternalsService, CU_SVC_INTERNALS_NAME, CU_INTERNALS_API_VERSION, "cubays/service_internals.h")
