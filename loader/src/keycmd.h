#pragma once
// Mod key commands in Cubase's own Key Commands dialog (category "Cubays", name "<modId>.<cmdId>").
// RE: Cubase's GCommandManager (gCommandManager), its ICommandManager sub-object and one core-owned handler.
// The core registers every installed mod's declared commands in runtimeStart, before Cubase loads Key Commands.xml,
// so bindings load the normal way whether the mod runs or not; mods only attach callbacks (CuHost.commandSetHandler).
// A shadow copy of the bindings (%APPDATA%\Cubays\keycommands.json) puts back a binding that a start without Cubays
// made Cubase drop: only when the file no longer lists the command and the key is still free. UI thread only.
#include <windows.h>
#include <string>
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
