#pragma once
#include <string>
#include <cubays/cubays.h>

namespace cucu::manager {

// Built-in "Mods" Lower Zone tab: list, enable/disable, install .zip, open folder.
void registerTab();

// Installs a Patchbay-style mod zip (one top folder named after mod.json "id")
// into %APPDATA%\Cubays\mods. Returns empty string on success, else the error.
std::string installZip(const std::wstring& zipPath, std::string* outId = nullptr);

// Moves mods\.staging\<id> into place (run at startup before discovery).
void applyStagedInstalls();

// The mod list changed (watcher, install): repaint every open manager view.
void refresh();
// "Install .zip" button: file dialog, install, enable. UI thread, outside widget callbacks.
void installFromDialog();

// The manager's canvas class (Settings page and the Lower Zone tab share it).
const CuCanvasClass* canvasClass();

// Mod ids the loader keeps for itself ("cubays").
bool reservedModId(const std::string& id);

} // namespace cucu::manager
