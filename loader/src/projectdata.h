#pragma once
// Per-project data for mods (CuHost.projectDataGet / Set / Delete, Settings > Mods clear buttons). The files and the
// identity rules are in projectdata_logic.h; this part knows Cubase: which project is active, and when Cubase writes a
// project file (Save As, Save New Version, Back up Project give the new file its own copy of the data). UI thread.
#include <string>
#include <cstdint>

namespace cucu::projectdata {

void start();      // lateStart: hooks Cubase's project writer (PCubaseApplication::saveArrangement) when mapped
void stop();
void hooksEnabled();                       // after the core hook batch succeeds
bool saveGeneration(uint64_t& generation); // UI thread. False if unobserved, zero while a save is on the stack.

int get(const std::string& mod, int place, const char* key, char* buf, int cap);
int set(const std::string& mod, int place, const char* key, const char* json);
int remove(const std::string& mod, int place, const char* key);

// Settings > Mods. stored: bit 0 = the mod has data for the active project (either place), bit 1 = "Clear for All
// Projects" would remove something (a local record of any project, or a shared section in the folder of a project this
// computer knows). `project` gets the active project's name (its file name without the extension; empty: none).
int stored(const std::string& mod, std::string* project = nullptr);

// clear: this project only, or every project this computer knows (local records, and the shared data in the folders of
// those projects); tells the mod (CU_EVENT_PROJECT_DATA_CLEARED). `expectProject` (this project only): the name the
// user was asked about; when the active project is another one by now nothing is cleared.
enum ClearResult { kCleared = 1, kNothing = 0, kBusy = -1, kPartly = -2, kProjectChanged = -3 };
int clear(const std::string& mod, bool allProjects, const std::string& expectProject = {});

} // namespace cucu::projectdata
