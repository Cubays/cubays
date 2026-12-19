#pragma once
// Mod key commands in Cubase's own Key Commands dialog (category "Cubays", name "<modId>.<cmdId>").
// RE: Cubase's GCommandManager (gCommandManager), its ICommandManager sub-object and one core-owned handler.
// The core registers the declared commands of every mod that is switched on and made for this Cubase build in
// runtimeStart, before Cubase loads Key Commands.xml, so bindings load the normal way; mods only attach callbacks
// (CuHost.commandSetHandler). A mod that is off or refused registers none (keycmd_logic.h commandsWanted).
// A shadow copy of the bindings (%APPDATA%\Cubays\keycommands.json, one entry per command, so per mod) is each mod's kept
// bindings: they stay as they were when the mod was switched off, went incompatible or was left out, whatever Cubase shows or
// saves meanwhile, and come back when the mod is on again (at the next start or live), each only while its key is still free;
// a key meanwhile given to another command is not restored and the user is told (notice::attention). A mod kept while it is
// switched off live is marked held in the file, so any later session (however many restarts) puts them back. An uninstall keeps
// them (the user's own question, apart from the settings one) and deletes them only when the user chose Delete and the files
// really go (forgetMod; stays pending while keycommands.json cannot be read). It also puts back a binding that Cubase dropped
// at a start without Cubays. UI thread only.
#include <windows.h>
#include <string>
#include <vector>
#include <cubays/cubays.h>

namespace cucu {
struct ModInfo;
}

namespace cucu::keycmd {

void start();                                    // runtimeStart, after discoverMods (also the UI thread's message hook,
                                                 // which the text-input service shares: textinput.h)
void lateStart();                                // lateStart: shadow restore once the file is loaded, then capture
void stop();                                     // runtimeStop: text input ended, handler removed, callbacks dropped (no capture:
                                                 // Cubase saved its file already and tears its state down next)
void declare(const ModInfo& m);                  // (re)read manifest: registers commands not yet known (late path)
void modSwitchedOff(const ModInfo& m);           // setModEnabled(false): last capture, then its kept bindings are frozen
bool forgetMod(const ModInfo& m);                // uninstall with "delete key commands", the files are gone: its kept bindings are deleted (false: not now)
bool forgetMod(const std::string& modId, const std::vector<std::string>& commandIds);   // the same from the start's sweep (no ModInfo)
bool hasKept(const std::string& modId);          // keycommands.json keeps a binding of this mod (the uninstall question)
void ownerLoading(const std::string& modId);     // before CubaysModMain
void ownerUnloading(const std::string& modId);   // before CubaysModExit: its callbacks are dropped
// CuHost.commandSetHandler: 1 if `commandId` is declared in the mod's mod.json, 0 otherwise (or off the UI thread,
// or the mod is unloading).
int setHandler(const std::string& modId, HMODULE module, const char* commandId, CuCommandFn fn, void* user);

// Cubase's own commands, by the (category, name) of Key Commands.xml (ASCII, independent of the UI language). UI thread.
// commandLabel: the command's text in Cubase's UI language (UTF-8), empty when there is no such command or key commands
// are inactive (safe mode, symbols not trusted). runCommand: runs it the way a key press does (ICommandManager::execute,
// then Cubase's handlers); false when it could not be started. A command that opens a modal question returns once the
// question is answered.
std::string commandLabel(const char* category, const char* name);
bool runCommand(const char* category, const char* name);

} // namespace cucu::keycmd
