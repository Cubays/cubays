#pragma once
#include <cstdint>
#include <string>

// The core's own settings: %APPDATA%\Cubays\cubays.json, written by Settings > Mods > Cubays. Core-owned (not
// style.json, a hand-edited override file, and not mods.json, which is per mod). Keys this build does not know are
// kept when it writes. A missing file, an unknown or bad value means the default.
//   { "modsTab": "lower" | "right" | "hidden",      where Cubays' own Mods tab shows (default "lower")
//     "updateMode": "off" | "notify" | "install",     the automatic update check at Cubase start (default "notify"); "install"
//                                                     also stages new mod versions for the next start (update_logic.h Mode)
//     "updateTarget": "latest" | "fixes",             what "install" may take (default "latest")
//     "updateFrequency": "start" | "daily" | "weekly",  how often the check runs (default "daily")
//     "downloadMirrors": "<url prefixes>",            download mirrors, one per line (default empty; update_logic.h parseMirrors)
//     "autoUpdateOff": ["<mod id>", ...] }            mods whose own Auto update switch is off (default: none; a manual downgrade adds the mod)
// A file of an earlier 1.0.0 build has "updateCheck": false instead of "updateMode": that reads as "off".
#include "update_logic.h"

namespace cucu::coreprefs {

// CU_ZONE_LOWER, CU_ZONE_RIGHT, or 0 for hidden. A file that is not JSON is moved aside to cubays.json.corrupt (logged)
// and counts as the default.
uint32_t modsTabZone();
// Writes the choice (CU_ZONE_LOWER, CU_ZONE_RIGHT or 0 = hidden) next to the file, then swaps it in, so a crash mid-write
// never leaves a half file. False when it could not be written (logged; the file is unchanged).
bool setModsTabZone(uint32_t zone);

// The update settings (update.h, updater.cpp). Reading the file is cheap and happens on every call; a write that fails is
// logged and leaves the file as it was.
update::Mode updateMode();
bool setUpdateMode(update::Mode m);
update::AutoTarget updateTarget();
bool setUpdateTarget(update::AutoTarget t);
update::Frequency updateFrequency();
bool setUpdateFrequency(update::Frequency f);
std::string downloadMirrors();                   // the text as stored (at most kMirrorsTextMax bytes)
bool setDownloadMirrors(const std::string& text);
constexpr size_t kMirrorsTextMax = 2048;
// A mod's own Auto update switch (on unless it is listed): the install mode (update_logic.h autoInstallTakes) only touches a mod whose
// switch is on; the others are only named in the notice. The core has none (it is only ever notified).
bool modAutoUpdate(const std::string& modId);
bool setModAutoUpdate(const std::string& modId, bool on);

// Restore defaults (Settings > Mods > Cubays): takes out what that section shows (modsTab, updateMode, updateTarget,
// updateFrequency, downloadMirrors, and the updateCheck of an earlier 1.0.0 build), so each reads as its default and follows a
// later change of it. autoUpdateOff (a mod's own switch, shown on the mod's row) and the keys this build does not know stay.
// Done = the file was written, Nothing = none of them was stored (no file, or one that is not JSON, which is moved aside as on
// any read), Failed = the file cannot be read as an object or not replaced (logged; unchanged). atDefaults: the section shows
// the defaults (a stored value that equals one counts: it is what the page shows).
enum class Reset { Nothing, Done, Failed };
Reset restoreDefaults();
bool atDefaults();

// The same on any file (selftest).
uint32_t readModsTabZone(const std::wstring& path);
bool writeModsTabZone(const std::wstring& path, uint32_t zone);
update::Mode readUpdateMode(const std::wstring& path);
bool writeUpdateMode(const std::wstring& path, update::Mode m);
update::AutoTarget readUpdateTarget(const std::wstring& path);
bool writeUpdateTarget(const std::wstring& path, update::AutoTarget t);
update::Frequency readUpdateFrequency(const std::wstring& path);
bool writeUpdateFrequency(const std::wstring& path, update::Frequency f);
std::string readDownloadMirrors(const std::wstring& path);
bool writeDownloadMirrors(const std::wstring& path, const std::string& text);
bool readModAutoUpdate(const std::wstring& path, const std::string& modId);
bool writeModAutoUpdate(const std::wstring& path, const std::string& modId, bool on);
Reset resetSettings(const std::wstring& path);
bool settingsAtDefault(const std::wstring& path);

} // namespace cucu::coreprefs
