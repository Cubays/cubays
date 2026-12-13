#pragma once
#include <string>

// "Restart Cubase" notice: something was updated on disk that only takes effect after Cubase restarts - the
// installed core differs from the running one, a mod that cannot hot-reload changed (or went), the settings UI
// module could not be reloaded. Shown once per thing and session as a small passive popup (it never takes focus
// or blocks work) in the project window's lower right, until the user closes it with its cross. Changes reported
// close together become one notice. The Settings > Mods page shows the same state (CuUiApi::restartPending).
// Crashed: a mod with hooks or patches faulted and Cubays put Cubase into its unstable mode (runtime.cpp): saving makes
// a new version of the project; the notice names the mod and asks for a save and a restart.
// Fault: a fault in the core's own code on the UI thread (runtime.cpp reportCoreFault): that frame was dropped and the core
// runs degraded. One item for all of them; repeated faults only update its text.
// After Crashed or Fault the Restart button first asks whether to save a copy of the open project (Cubase's own question
// box: Save a Copy / Don't Save / Cancel), so a possibly damaged state never goes over the project file; without such an
// error it runs Cubase's Restart Application as before.
namespace cucu::notice {

enum class Change { Updated, Removed, Crashed, Fault };

void start();                                  // after the mods run: watch the installed core, show notices
void stop();                                   // shutdown: close the popup

// UI thread. `key` identifies the thing ("core", "ui", "mod:<id>", "crash:<id>"); `name` is the mod's display name (not used for
// core / ui). A key already reported is ignored: the restart is needed either way and the user was told.
void report(const std::string& key, const std::string& name, Change how);
void withdraw(const std::string& key);         // the thing no longer differs (installed again as running)
// UI thread. The core faulted in `where` (a callCore name); `times` = faults in that frame since the last call. Creates the
// "fault" item, later calls add to its count (the text shows no frame name: it goes to the log). A fault before start() is kept and
// shown once the notice runs; after stop() it is ignored.
void reportFault(const std::string& where, int times);
bool errorPending();                           // a mod crash or a core fault was reported this session
bool coreOrUiPending();                        // core or settings UI differs from the running one

} // namespace cucu::notice
