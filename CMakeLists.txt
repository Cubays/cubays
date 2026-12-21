cmake_minimum_required(VERSION 3.21)
project(Cubays VERSION 1.2.1 LANGUAGES C CXX)

if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "Cubays targets Cubase on Windows x64 and must be built with MSVC x64 "
                      "(Cubase's C++ ABI: MSVC STL, /MD, release iterator layout).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Same CRT as Cubase (dynamic ucrt) - std::vector / heap objects cross the boundary.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
# Debug info is /Z7 (below): drop the /Zi CMake puts in its Debug / RelWithDebInfo flags, or cl warns (D9025).
foreach(cfg DEBUG RELWITHDEBINFO)
  foreach(lang C CXX)
    string(REGEX REPLACE "/Z[iI]" "" CMAKE_${lang}_FLAGS_${cfg} "${CMAKE_${lang}_FLAGS_${cfg}}")
  endforeach()
endforeach()
# C/C++ only: rc.exe rejects these switches.
add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/utf-8> $<$<COMPILE_LANGUAGE:C,CXX>:/W3>
                    $<$<COMPILE_LANGUAGE:CXX>:/permissive-> $<$<COMPILE_LANGUAGE:C,CXX>:/Z7>)   # debug info in the .obj: no shared vc140.pdb, reproducible PDB GUIDs
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _ITERATOR_DEBUG_LEVEL=0
                        _WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=0x0A00000C
                        _CRT_SECURE_NO_WARNINGS)
add_link_options(/DEBUG /OPT:REF /OPT:ICF)

# No build-machine path in a shipped binary: the debug directory names only the PDB file (the PDB itself is still written next
# to the DLL; a debugger finds it there or on its symbol path), and __FILE__ (assert messages of the third-party C code) is cut
# at the source and build folders. Called below for every target but the stub: its command lines stay as they are (install.ps1
# compares its hash, a changed stub needs an elevated reinstall; it has no PDB). /PDBALTPATH takes the name spelled out because
# the NMake generator writes the linker's %_PDB% as %%_PDB%%.
function(cu_no_build_paths)
  foreach(t IN LISTS ARGN)
    foreach(d "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}")
      target_compile_options(${t} PRIVATE $<$<COMPILE_LANGUAGE:C,CXX>:/d1trimfile:${d}/>)
    endforeach()
    get_target_property(type ${t} TYPE)
    if(NOT type STREQUAL "STATIC_LIBRARY")
      target_link_options(${t} PRIVATE /PDBALTPATH:$<TARGET_PDB_FILE_NAME:${t}>)
    endif()
  endforeach()
endfunction()

set(TP ${CMAKE_CURRENT_SOURCE_DIR}/third_party)

# --- VST 3 interface headers (Steinberg, MIT) -----------------------------------
# The stub and the core use pluginterfaces/ and compile its funknown.cpp. They are not part of the published repository:
# VST3_PLUGINTERFACES_DIR = a folder that contains pluginterfaces/ (your own copy); empty = third_party/ when it has them
# (the monorepo), else the pinned commit is fetched from GitHub at configure time (needs git and network once).
set(VST3_PLUGINTERFACES_DIR "" CACHE PATH "Folder that contains pluginterfaces/ (VST 3 interface headers)")
if(NOT VST3_PLUGINTERFACES_DIR AND EXISTS "${TP}/pluginterfaces/base/funknown.h")
  set(VST3_PLUGINTERFACES_DIR "${TP}")
endif()
if(NOT VST3_PLUGINTERFACES_DIR)
  set(VST3_IF_COMMIT 4f547e8e102b47de4a8b8aaf343c73b700786372)   # tag v3.8.1_build_84
  set(VST3_PLUGINTERFACES_DIR "${CMAKE_CURRENT_BINARY_DIR}/vst3-${VST3_IF_COMMIT}")
  set(pi "${VST3_PLUGINTERFACES_DIR}/pluginterfaces")
  if(NOT EXISTS "${pi}/base/funknown.h")
    find_package(Git REQUIRED)
    file(REMOVE_RECURSE "${pi}")
    file(MAKE_DIRECTORY "${pi}")
    foreach(step "init;-q" "remote;add;origin;https://github.com/steinbergmedia/vst3_pluginterfaces"
                 "fetch;-q;--depth;1;origin;${VST3_IF_COMMIT}" "-c;advice.detachedHead=false;checkout;-q;FETCH_HEAD")
      execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${pi}" ${step} RESULT_VARIABLE rc ERROR_VARIABLE err)
      if(rc)
        file(REMOVE_RECURSE "${pi}")
        message(FATAL_ERROR "Could not fetch the VST 3 interface headers (git ${step}: ${err}); "
                            "set VST3_PLUGINTERFACES_DIR to a folder that contains pluginterfaces/")
      endif()
    endforeach()
  endif()
endif()

# --- MinHook ---------------------------------------------------------------
add_library(minhook STATIC
  ${TP}/minhook/src/buffer.c ${TP}/minhook/src/hook.c ${TP}/minhook/src/trampoline.c
  ${TP}/minhook/src/hde/hde64.c ${TP}/minhook/src/hde/hde32.c)
target_include_directories(minhook PUBLIC ${TP}/minhook/include)

# --- miniz (zip install + skin.srf inflate) ----------------------------------
add_library(miniz STATIC
  ${TP}/miniz/miniz.c ${TP}/miniz/miniz_tdef.c ${TP}/miniz/miniz_tinfl.c ${TP}/miniz/miniz_zip.c)
target_include_directories(miniz PUBLIC ${TP}/miniz ${CMAKE_CURRENT_SOURCE_DIR}/loader/third_party_cfg)

# --- SDK (header only) -------------------------------------------------------
add_library(cubays_sdk INTERFACE)
target_include_directories(cubays_sdk INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/sdk/include)

# --- Stub: Cubays.dll (Shared Components "Service", rarely changes) --------
add_library(Cubays SHARED
  loader/stub/stub.cpp
  ${VST3_PLUGINTERFACES_DIR}/pluginterfaces/base/funknown.cpp
  loader/res/version.rc)
target_include_directories(Cubays PRIVATE loader/src ${TP} ${VST3_PLUGINTERFACES_DIR})
target_link_libraries(Cubays PRIVATE shell32 ole32 user32)
# Deterministic output (no timestamps): install.ps1 compares hashes and only asks
# for admin rights when the stub really changed.
target_compile_options(Cubays PRIVATE /Brepro)
target_link_options(Cubays PRIVATE /Brepro /DEBUG:NONE)   # no PDB: its GUID is not reproducible

# Generated version resources for CubaysCore.dll and ui.dll (from project VERSION; stub keeps its own 0.1.0 rc so its /Brepro hash stays stable).
set(CU_RC_DESCRIPTION "Cubays core mod loader")
set(CU_RC_INTERNAL_NAME "CubaysCore")
set(CU_RC_ORIGINAL_FILENAME "CubaysCore.dll")
configure_file(loader/res/component_version.rc.in "${CMAKE_CURRENT_BINARY_DIR}/core_version.rc" @ONLY)

set(CU_RC_DESCRIPTION "Cubays Settings UI module")
set(CU_RC_INTERNAL_NAME "ui")
set(CU_RC_ORIGINAL_FILENAME "ui.dll")
configure_file(loader/res/component_version.rc.in "${CMAKE_CURRENT_BINARY_DIR}/ui_version.rc" @ONLY)

# --- Core: CubaysCore.dll (%APPDATA%\Cubays\runtime, loaded by the stub) ---
add_library(CubaysCore SHARED
  "${CMAKE_CURRENT_BINARY_DIR}/core_version.rc"
  loader/src/core_main.cpp
  loader/src/runtime.cpp
  loader/src/log.cpp
  loader/src/json.cpp
  loader/src/keycmd.cpp
  loader/src/keycmd_logic.cpp
  loader/src/hooks.cpp
  loader/src/symbols.cpp
  loader/src/symbols_logic.cpp
  loader/src/service.cpp
  loader/src/service_logic.cpp
  loader/src/service_internals.cpp
  loader/src/cubase.cpp
  loader/src/embed.cpp
  loader/src/childview.cpp
  loader/src/topbar.cpp
  loader/src/qc.cpp
  loader/src/controller.cpp
  loader/src/coreprefs.cpp
  loader/src/pagehost.cpp
  loader/src/zonetab.cpp
  loader/src/zone_logic.cpp
  loader/src/zonecheck.cpp
  loader/src/inspector.cpp
  loader/src/inspector_logic.cpp
  loader/src/tabhost.cpp
  loader/src/canvas.cpp
  loader/src/textinput.cpp
  loader/src/textinput_logic.cpp
  loader/src/textmemo.cpp
  loader/src/textmemo_logic.cpp
  loader/src/tooltip.cpp
  loader/src/snapshot.cpp
  loader/src/style.cpp
  loader/src/model.cpp
  loader/src/tracks_logic.cpp
  loader/src/mods.cpp
  loader/src/modsettings.cpp
  loader/src/modtext_logic.cpp
  loader/src/settingtext.cpp
  loader/src/settingsfile.cpp
  loader/src/settings.cpp
  loader/src/i18n.cpp
  loader/src/watchdog.cpp
  loader/src/api.cpp
  loader/src/manager.cpp
  loader/src/manager_zip.cpp
  loader/src/notice.cpp
  loader/src/inactive_logic.cpp
  loader/src/safestart.cpp
  loader/src/projectdata.cpp
  loader/src/projectdata_logic.cpp
  loader/src/skinext.cpp
  loader/src/skinext_logic.cpp
  loader/src/undo.cpp
  loader/src/undo_logic.cpp
  loader/src/http.cpp
  loader/src/update.cpp
  loader/src/update_logic.cpp
  loader/src/updater.cpp
  loader/src/changelog_logic.cpp
  loader/src/service_synth_setfx.cpp
  loader/src/service_plugins.cpp
  loader/src/service_mixer_history.cpp
  loader/src/service_project_identity.cpp
  # --- Step 2 colour, popup & skin services (custom-step2) ---
  loader/src/color_logic.cpp
  loader/src/service_color.cpp
  loader/src/service_color_popup.cpp
  loader/src/service_skin.cpp
  ${VST3_PLUGINTERFACES_DIR}/pluginterfaces/base/funknown.cpp)
# The core's version (this project's) and the build's git short hash go to the start-up log line (runtime.cpp only).
set(CU_GIT_HASH "unknown")
find_package(Git QUIET)
if(GIT_FOUND)
  execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${CMAKE_CURRENT_SOURCE_DIR}" describe --always --dirty --abbrev=7
                  OUTPUT_VARIABLE cu_git_out RESULT_VARIABLE cu_git_rc OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  if(cu_git_rc EQUAL 0 AND cu_git_out)
    set(CU_GIT_HASH "${cu_git_out}")
  endif()
endif()
set_source_files_properties(loader/src/runtime.cpp PROPERTIES
  COMPILE_DEFINITIONS "CU_CORE_VERSION=\"${PROJECT_VERSION}\";CU_CORE_GIT=\"${CU_GIT_HASH}\"")
target_include_directories(CubaysCore PRIVATE loader/src loader/ui ${TP} ${VST3_PLUGINTERFACES_DIR})
target_link_libraries(CubaysCore PRIVATE cubays_sdk minhook miniz
  d2d1 dwrite dwmapi windowscodecs version shlwapi shell32 comdlg32 ole32 user32 bcrypt winhttp)

# --- Settings UI module: runtime\ui\ui.dll, loaded like a mod (hot reload) -------
# Everything that draws the Settings -> Mods page. Uses only the mod SDK plus the
# loader-internal table in loader/ui/uiapi.h, so it can be rebuilt while Cubase runs.
add_library(cubays_ui SHARED
  "${CMAKE_CURRENT_BINARY_DIR}/ui_version.rc"
  loader/ui/main.cpp
  loader/ui/modspage.cpp
  loader/ui/skinui.cpp
  loader/src/modtext_logic.cpp
  loader/src/zone_logic.cpp)
target_include_directories(cubays_ui PRIVATE loader/ui)
target_link_libraries(cubays_ui PRIVATE cubays_sdk user32)
set_target_properties(cubays_ui PROPERTIES OUTPUT_NAME "ui")
cu_no_build_paths(minhook miniz CubaysCore cubays_ui)

# --- Preview tool: cubays-preview.exe (dev only, NOT staged to dist) -----------
add_executable(cubays_preview
  loader/src/canvas.cpp
  loader/src/childview.cpp
  loader/src/textinput.cpp
  loader/src/textinput_logic.cpp
  loader/src/tooltip.cpp
  loader/src/style.cpp
  loader/src/json.cpp
  loader/src/log.cpp
  tools/preview/stubs.cpp
  tools/preview/scene.cpp
  tools/preview/host.cpp
  tools/preview/main.cpp)
set_target_properties(cubays_preview PROPERTIES OUTPUT_NAME "cubays-preview")
target_include_directories(cubays_preview PRIVATE loader/src tools/preview ${TP} ${VST3_PLUGINTERFACES_DIR})
target_link_libraries(cubays_preview PRIVATE cubays_sdk miniz
  d2d1 dwrite dwmapi windowscodecs ole32 shell32 user32)

# Offline check of the pure key-command logic (no Cubase): build/cubays-keycmd-selftest.exe
add_executable(cubays_keycmd_selftest
  loader/src/keycmd_logic.cpp
  loader/src/json.cpp
  loader/selftest/keycmd_selftest.cpp)
set_target_properties(cubays_keycmd_selftest PROPERTIES OUTPUT_NAME "cubays-keycmd-selftest")
target_include_directories(cubays_keycmd_selftest PRIVATE loader/src)

# Offline check of the mod.json "text" setting logic (no Cubase): build/cubays-settingtext-selftest.exe
add_executable(cubays_settingtext_selftest
  loader/src/settingtext.cpp
  loader/src/json.cpp
  loader/selftest/settingtext_selftest.cpp)
set_target_properties(cubays_settingtext_selftest PROPERTIES OUTPUT_NAME "cubays-settingtext-selftest")
target_include_directories(cubays_settingtext_selftest PRIVATE loader/src)

# Offline check of a mod's settings file and the Restore defaults removal (no Cubase): build/cubays-settingsfile-selftest.exe
add_executable(cubays_settingsfile_selftest
  loader/src/settingsfile.cpp
  loader/src/json.cpp
  loader/selftest/settingsfile_selftest.cpp)
set_target_properties(cubays_settingsfile_selftest PROPERTIES OUTPUT_NAME "cubays-settingsfile-selftest")
target_include_directories(cubays_settingsfile_selftest PRIVATE loader/src)

# Offline check of the zone tab view check steps (no Cubase): build/cubays-zonecheck-selftest.exe
add_executable(cubays_zonecheck_selftest
  loader/src/zonecheck.cpp
  loader/selftest/zonecheck_selftest.cpp)
set_target_properties(cubays_zonecheck_selftest PROPERTIES OUTPUT_NAME "cubays-zonecheck-selftest")
target_include_directories(cubays_zonecheck_selftest PRIVATE loader/src)

# Offline check of the track Inspector section logic (no Cubase): build/cubays-inspector-selftest.exe
add_executable(cubays_inspector_selftest
  loader/src/inspector_logic.cpp
  loader/selftest/inspector_selftest.cpp)
set_target_properties(cubays_inspector_selftest PROPERTIES OUTPUT_NAME "cubays-inspector-selftest")
target_include_directories(cubays_inspector_selftest PRIVATE loader/src)
target_link_libraries(cubays_inspector_selftest PRIVATE cubays_sdk)

# Offline check of the zone bits, Location names and the channel column path check (no Cubase):
# build/cubays-zones-selftest.exe
add_executable(cubays_zones_selftest
  loader/src/zone_logic.cpp
  loader/selftest/zones_selftest.cpp)
set_target_properties(cubays_zones_selftest PROPERTIES OUTPUT_NAME "cubays-zones-selftest")
target_include_directories(cubays_zones_selftest PRIVATE loader/src)
target_link_libraries(cubays_zones_selftest PRIVATE cubays_sdk)

# Offline check of the per-track model logic (no Cubase): build/cubays-tracks-selftest.exe
add_executable(cubays_tracks_selftest
  loader/src/tracks_logic.cpp
  loader/selftest/tracks_selftest.cpp)
set_target_properties(cubays_tracks_selftest PROPERTIES OUTPUT_NAME "cubays-tracks-selftest")
target_include_directories(cubays_tracks_selftest PRIVATE loader/src)

# Offline check of the per-project data logic (no Cubase): build/cubays-projectdata-selftest.exe
add_executable(cubays_projectdata_selftest
  loader/src/projectdata_logic.cpp
  loader/selftest/projectdata_selftest.cpp)
set_target_properties(cubays_projectdata_selftest PROPERTIES OUTPUT_NAME "cubays-projectdata-selftest")
target_include_directories(cubays_projectdata_selftest PRIVATE loader/src)
target_link_libraries(cubays_projectdata_selftest PRIVATE bcrypt)

# Offline check of the watchdog opt-in / offline stack-copy unwind / stop timeout (no Cubase):
# build/cubays-watchdog-selftest.exe
add_executable(cubays_watchdog_selftest
  loader/src/watchdog.cpp
  loader/selftest/watchdog_selftest.cpp)
set_target_properties(cubays_watchdog_selftest PROPERTIES OUTPUT_NAME "cubays-watchdog-selftest")
target_include_directories(cubays_watchdog_selftest PRIVATE loader/src)

# Offline check of mod-.zip validation, backslash normalization, streaming extraction, staging & feedback (no Cubase):
# build/cubays-manager-selftest.exe
add_executable(cubays_manager_selftest
  loader/src/manager_zip.cpp
  loader/src/json.cpp
  loader/selftest/manager_selftest.cpp)
set_target_properties(cubays_manager_selftest PROPERTIES OUTPUT_NAME "cubays-manager-selftest")
target_include_directories(cubays_manager_selftest PRIVATE loader/src)
target_link_libraries(cubays_manager_selftest PRIVATE miniz)

# Offline check of the skin-extension XML logic (no Cubase): build/cubays-skinext-selftest.exe
add_executable(cubays_skinext_selftest
  loader/src/skinext_logic.cpp
  loader/selftest/skinext_selftest.cpp)
set_target_properties(cubays_skinext_selftest PROPERTIES OUTPUT_NAME "cubays-skinext-selftest")
target_include_directories(cubays_skinext_selftest PRIVATE loader/src)
target_link_libraries(cubays_skinext_selftest PRIVATE cubays_sdk)

# Offline check of the Edit History logic (no Cubase): build/cubays-undo-selftest.exe
add_executable(cubays_undo_selftest
  loader/src/undo_logic.cpp
  loader/selftest/undo_selftest.cpp)
set_target_properties(cubays_undo_selftest PROPERTIES OUTPUT_NAME "cubays-undo-selftest")
target_include_directories(cubays_undo_selftest PRIVATE loader/src)

# Offline check of log levels, size-cap rotation and stale pid-log cleanup (no Cubase): build/cubays-log-selftest.exe
add_executable(cubays_log_selftest
  loader/src/log.cpp
  loader/selftest/log_selftest.cpp)
set_target_properties(cubays_log_selftest PROPERTIES OUTPUT_NAME "cubays-log-selftest")
target_include_directories(cubays_log_selftest PRIVATE loader/src)
target_link_libraries(cubays_log_selftest PRIVATE shell32 ole32)

# Offline check of localized mod errors, zone placeholders, CJK/Latin line breaking, Unicode search and modal-poll rules:
# build/cubays-modtext-selftest.exe
add_executable(cubays_modtext_selftest
  loader/src/modtext_logic.cpp
  loader/selftest/modtext_selftest.cpp)
set_target_properties(cubays_modtext_selftest PROPERTIES OUTPUT_NAME "cubays-modtext-selftest")
target_include_directories(cubays_modtext_selftest PRIVATE loader/src)
target_link_libraries(cubays_modtext_selftest PRIVATE user32)

# Offline check of the text-width memo's pure part: which text is kept, the key, the bounded table (no Cubase):
# build/cubays-textmemo-selftest.exe
add_executable(cubays_textmemo_selftest
  loader/src/textmemo_logic.cpp
  loader/selftest/textmemo_selftest.cpp)
set_target_properties(cubays_textmemo_selftest PROPERTIES OUTPUT_NAME "cubays-textmemo-selftest")
target_include_directories(cubays_textmemo_selftest PRIVATE loader/src)

# Offline check of the text-input end paths, key routing and caret placement (no Cubase): build/cubays-textinput-selftest.exe
add_executable(cubays_textinput_selftest
  loader/src/textinput_logic.cpp
  loader/selftest/textinput_selftest.cpp)
set_target_properties(cubays_textinput_selftest PROPERTIES OUTPUT_NAME "cubays-textinput-selftest")
target_include_directories(cubays_textinput_selftest PRIVATE loader/src)

# Offline check of the update check's pure part: mod.json "repo", release assets, rate limit, changelog slicing (en / zh-CN),
# the .sha256 format and digests, the state file, the check frequency, the update settings (Fixes only, mirror addresses and
# their order, the version choice, downgrade detection), the check's notice text and the changelog viewer's view text (no
# network): build/cubays-update-selftest.exe
add_executable(cubays_update_selftest
  loader/src/update_logic.cpp
  loader/src/changelog_logic.cpp
  loader/src/manager_zip.cpp
  loader/src/projectdata_logic.cpp
  loader/src/json.cpp
  loader/selftest/update_selftest.cpp)
set_target_properties(cubays_update_selftest PROPERTIES OUTPUT_NAME "cubays-update-selftest")
target_include_directories(cubays_update_selftest PRIVATE loader/src)
target_link_libraries(cubays_update_selftest PRIVATE miniz bcrypt)

# Offline check of the core's own settings file cubays.json (no Cubase): build/cubays-coreprefs-selftest.exe
add_executable(cubays_coreprefs_selftest
  loader/src/coreprefs.cpp
  loader/src/json.cpp
  loader/src/log.cpp
  loader/selftest/coreprefs_selftest.cpp)
set_target_properties(cubays_coreprefs_selftest PROPERTIES OUTPUT_NAME "cubays-coreprefs-selftest")
target_include_directories(cubays_coreprefs_selftest PRIVATE loader/src)
target_link_libraries(cubays_coreprefs_selftest PRIVATE cubays_sdk shell32 ole32)

# Offline check of the SDK header cubays/internals.hpp (fake vtables, FStrings, bad pointers; no Cubase):
# build/cubays-internals-hpp-selftest.exe
add_executable(cubays_internals_hpp_selftest loader/selftest/internals_hpp_selftest.cpp)
set_target_properties(cubays_internals_hpp_selftest PROPERTIES OUTPUT_NAME "cubays-internals-hpp-selftest")
target_link_libraries(cubays_internals_hpp_selftest PRIVATE cubays_sdk)

# Offline check of the core service registry (CuHost::service: unknown name, wrong version, retired host, off the UI
# thread, shutdown, init once, a start that faults or unwinds), the service header contract (CU_SVC_HAS_FN, layouts,
# also compiled as C11), every built-in service against its SDK header and docs/API-INDEX.md (read from the source
# tree), the symbol map's override isolation and the "Cubays is inactive on this Cubase build" notice's text (no Cubase):
# build/cubays-service-selftest.exe
add_executable(cubays_service_selftest
  loader/src/service_logic.cpp
  loader/src/symbols_logic.cpp
  loader/src/inactive_logic.cpp
  loader/selftest/service_selftest.cpp
  loader/selftest/service_header_c.c)
set_target_properties(cubays_service_selftest PROPERTIES OUTPUT_NAME "cubays-service-selftest" C_STANDARD 11 C_STANDARD_REQUIRED ON)
target_include_directories(cubays_service_selftest PRIVATE loader/src)
target_compile_definitions(cubays_service_selftest PRIVATE CUBAYS_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(cubays_service_selftest PRIVATE cubays_sdk)

# Offline check of cubays.exp.plugins pure logic & ASynthSlot::setFx stack (no Cubase):
add_executable(cubays_service_plugins_selftest
  loader/selftest/service_plugins_selftest.cpp)
set_target_properties(cubays_service_plugins_selftest PROPERTIES OUTPUT_NAME "cubays-service-plugins-selftest")
target_include_directories(cubays_service_plugins_selftest PRIVATE loader/src)
target_link_libraries(cubays_service_plugins_selftest PRIVATE cubays_sdk)

# Offline check of cubays.exp.mixer_history pure logic (no Cubase):
add_executable(cubays_service_mixer_history_selftest
  loader/selftest/service_mixer_history_selftest.cpp)
set_target_properties(cubays_service_mixer_history_selftest PROPERTIES OUTPUT_NAME "cubays-service-mixer-history-selftest")
target_include_directories(cubays_service_mixer_history_selftest PRIVATE loader/src)
target_link_libraries(cubays_service_mixer_history_selftest PRIVATE cubays_sdk)

# Exercise the actual service table against a fake host and temporary local files.
add_executable(cubays_service_project_identity_selftest
  loader/src/projectdata_logic.cpp
  loader/src/service_project_identity.cpp
  loader/selftest/service_project_identity_selftest.cpp)
set_target_properties(cubays_service_project_identity_selftest PROPERTIES OUTPUT_NAME "cubays-service-project-identity-selftest")
target_include_directories(cubays_service_project_identity_selftest PRIVATE loader/src)
target_link_libraries(cubays_service_project_identity_selftest PRIVATE cubays_sdk)

# --- Step 2 colour logic selftest (custom-step2) ---
add_executable(cubays_color_selftest
  loader/src/color_logic.cpp
  loader/selftest/color_selftest.cpp)
set_target_properties(cubays_color_selftest PROPERTIES OUTPUT_NAME "cubays-color-selftest")
target_include_directories(cubays_color_selftest PRIVATE loader/src)

# The selftests run with every build (a target with no output is always out of date; naming a selftest in COMMAND
# builds it first): a failed check fails the build.
add_custom_target(selftests ALL
  COMMAND cubays_keycmd_selftest
  COMMAND cubays_settingtext_selftest
  COMMAND cubays_settingsfile_selftest
  COMMAND cubays_zonecheck_selftest
  COMMAND cubays_inspector_selftest
  COMMAND cubays_zones_selftest
  COMMAND cubays_tracks_selftest
  COMMAND cubays_projectdata_selftest
  COMMAND cubays_watchdog_selftest
  COMMAND cubays_manager_selftest
  COMMAND cubays_skinext_selftest
  COMMAND cubays_undo_selftest
  COMMAND cubays_log_selftest
  COMMAND cubays_modtext_selftest
  COMMAND cubays_textinput_selftest
  COMMAND cubays_textmemo_selftest
  COMMAND cubays_update_selftest
  COMMAND cubays_coreprefs_selftest
  COMMAND cubays_internals_hpp_selftest
  COMMAND cubays_service_selftest
  COMMAND cubays_service_plugins_selftest
  COMMAND cubays_service_mixer_history_selftest
  COMMAND cubays_service_project_identity_selftest
  # --- Step 2 colour logic selftest (custom-step2) ---
  COMMAND cubays_color_selftest
  COMMENT "Running the selftests")

# Mods are NOT built here: each mod is its own repository and builds against the SDK copy it carries
# (cmake/CubaysMod.cmake is the shared build rule).

# --- Staging: dist/ mirrors the install layout ---------------------------------
set(DIST ${CMAKE_CURRENT_SOURCE_DIR}/dist)
add_custom_target(dist ALL
  COMMAND ${CMAKE_COMMAND} -E make_directory ${DIST}/SharedComponents ${DIST}/runtime ${DIST}/runtime/ui ${DIST}/runtime/licenses
  COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:Cubays> ${DIST}/SharedComponents/
  # License + third-party notices travel with the binaries (BSD-2 / MIT want the notice in binary form).
  COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_SOURCE_DIR}/LICENSE ${CMAKE_CURRENT_SOURCE_DIR}/LICENSE-EXCEPTION
          ${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.txt ${DIST}/runtime/licenses/
  COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:CubaysCore> ${DIST}/runtime/
  # The changelog travels with the core: Settings > Mods > Cubays shows it (core 1.0.0).
  COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_SOURCE_DIR}/CHANGELOG.md ${CMAKE_CURRENT_SOURCE_DIR}/CHANGELOG.zh-CN.md ${DIST}/runtime/
  COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:cubays_ui> ${DIST}/runtime/ui/
  DEPENDS Cubays CubaysCore cubays_ui
  COMMENT "Staging dist/")
add_dependencies(dist selftests)   # a failed selftest never leaves an updated dist (parallel generators too)
