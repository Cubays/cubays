#pragma once
#include <functional>
#include <string>
#include <vector>

// "Restart Cubase" notice: something was updated on disk that only takes effect after Cubase restarts - the
// installed core differs from the running one, a mod that cannot hot-reload changed (or went), the settings UI
// module could not be reloaded. Shown once per thing and session as a small passive popup (it never takes focus
// or blocks work) in the project window's lower right, until the user closes it with its cross. Changes reported
// close together become one notice. The Settings > Mods page shows the same state (CuUiApi::restartPending).
// Crashed: a mod with hooks or patches faulted and Cubays put Cubase into its unstable mode (runtime.cpp): saving makes
// a new version of the project; the notice names the mod and asks for a save and a restart.
// Fault: a fault in the core's own code on the UI thread (runtime.cpp reportCoreFault): that frame was dropped and the core
// runs degraded. One item for all of them; repeated faults only update its text.
// CubaseFault: Cubase's own fault in a message a mod's nested loop dispatched (a dialog it had open): Cubase is unstable
// the same way; the mod is stopped for this session because its callback was cut short (R4), while the notice still says
// the fault happened inside Cubase while the mod had a dialog open (not the mod's fault).
// Attention (attention()): the third kind, for what the user should read and act on and that is not a restart: a key that could not
// be put back, Cubays being inactive on this Cubase build. A passive popup like the others in the same corner (above the restart
// notice, the flash above it) that never closes by itself: only its cross closes it, and then every item in it is done with.
// Items reported close together share one popup, later ones are added to it while it is up; an item with a key that is already
// in an open popup is ignored. Reported before start() it is kept and shown once the notice runs. Not exposed to mods.
// After Crashed, Fault or CubaseFault the Restart button first asks whether to save a copy of the open project (Cubase's own question
// box: Save a Copy / Don't Save / Cancel), so a possibly damaged state never goes over the project file; without such an
// error it runs Cubase's Restart Application as before.
namespace cucu::notice {

// Uninstalled: a mod with hooks or patches was uninstalled on Settings > Mods: it runs until Cubase restarts, its files
// go at the next start ("uninstall:<id>"). TurnsOff: such a mod was switched off: it stops at the next start ("off:<id>").
enum class Change { Updated, Removed, Crashed, Fault, CubaseFault, Uninstalled, TurnsOff };

void start();                                  // after the mods run: watch the installed core, show notices
void stop();                                   // shutdown: close the popup
// UI thread, instead of start(), when Cubays is inactive on this Cubase build (runtime.cpp lateStart: the build is not the one
// the symbol map was made for, so nothing of Cubase's is touched and no mod runs). A few seconds later one popup says so, with
// both builds and what to do (inactive_logic.h): an attention popup (below), non-modal like the others, shown once per Cubase start,
// until its cross closes it. Needs no map; the language is Windows' UI language (Cubase's cannot be read). stop() ends it as usual.
void startInactive(const std::string& running, const std::string& supported);

// UI thread. `key` identifies the thing ("core", "ui", "mod:<id>", "crash:<id>", "cubase:<id>", "uninstall:<id>", "off:<id>"); `name` is the mod's display name (not used for
// core / ui). A key already reported is ignored: the restart is needed either way and the user was told.
void report(const std::string& key, const std::string& name, Change how);
void withdraw(const std::string& key);         // the thing no longer differs (installed again as running)
// UI thread. An attention item (see above): `key` identifies it, `title` heads the popup (when the open items differ, the popup says
// "Needs your attention"), `lines` are its text (the first in full colour, the rest dim), already in the UI language.
void attention(const std::string& key, const std::string& title, const std::vector<std::string>& lines);
// UI thread. A short message in the same corner, for a one-off answer (the update check's result, an update that was installed):
// `title`, one line per entry (the first is the answer), the warning icon when `failure`. It closes by itself `ms` after it is
// shown (5 s by default; it waits up to a minute for a window) or with its cross, stacks above the "Restart needed" popup when
// that is up, and never takes focus. A newer message replaces it. Ignored (logged) while the notice is not running.
void flash(const std::string& title, const std::vector<std::string>& lines, bool failure, unsigned ms = 5000);
// UI thread. A popup for a task that is under way (the automatic update install), in the same place as flash(): `title`, a first
// line (what is being done), a detail line, a bar (`fraction` 0..1; below 0 the bar is empty) and Cubase's own Cancel button. It
// stays until progressEnd() (no time limit; its cross only hides it, the task goes on). `onCancel` runs on the UI thread after
// Cancel is pressed once (the button is then disabled; the caller says "cancelling" with progressUpdate and ends the popup when the
// task has stopped). A flash() sent meanwhile waits and shows after progressEnd(). Ignored (logged) while the notice is not running.
void progressStart(const std::string& title, const std::string& line, const std::string& detail, float fraction,
                   std::function<void()> onCancel);
void progressUpdate(const std::string& line, const std::string& detail, float fraction);
void progressEnd();
bool progressActive();
// UI thread. The core faulted in `where` (a callCore name); `times` = faults in that frame since the last call. Creates the
// "fault" item, later calls add to its count (the text shows no frame name: it goes to the log). A fault before start() is kept and
// shown once the notice runs; after stop() it is ignored.
void reportFault(const std::string& where, int times);
bool errorPending();                           // a mod crash or a core fault was reported this session
bool coreOrUiPending();                        // core or settings UI differs from the running one

} // namespace cucu::notice
