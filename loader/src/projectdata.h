#pragma once
// Per-project data for mods (CuHost.projectDataGet / Set / Delete, Settings > Mods clear buttons). The files and the
// identity rules are in projectdata_logic.h; this part knows Cubase: which project is active, and when Cubase writes a
// project file (Save As, Save New Version, Back up Project give the new file its own copy of the data). UI thread.
#include <cstdint>
#include <string>

namespace cucu::projectdata {

void start();      // lateStart: hooks Cubase's project writer (PCubaseApplication::saveArrangement) when mapped
void stop();

// For the project service (service_project.cpp).
// saving: Cubase is writing a project file or is inside Back up Project after that (on the stack; its paths may be in transit).
bool saving();
// The active project's file as Cubase names it. Saved: the project's own file; it may be gone since (renamed or deleted
// outside). A new project whose planned file was there before the core first saw the project counts as saved too. Unsaved:
// never written, or not yet to the file Cubase names (the start of a Save As). Unknown: no project, its path cannot be read
// or is on a network drive, or a file is there that the core did not see this project write, or saw another project write
// since. Not while saving().
enum class FileState { Unknown, Unsaved, Saved };
FileState activeFile(std::wstring& path);
// Counts Cubase's project writes that may have changed the active project's file or moved the project to another one; a write
// that cannot be placed counts. False: the core does not see Cubase's writes (writer not mapped, or its hook not in force).
bool fileWrites(uint64_t& count);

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
