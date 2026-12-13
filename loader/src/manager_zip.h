#pragma once
// Pure mod-.zip validation, streaming extraction, staging swap and user-facing
// install feedback formatting. Split out from manager.cpp so it can be linked
// and tested offline without Cubase, D2D or UI dependencies.
#include <cstdint>
#include <functional>
#include <string>

namespace cucu::manager {

inline constexpr uint64_t kDefaultMaxUncompressedBytes = 512ULL * 1024ULL * 1024ULL;
inline constexpr uint32_t kDefaultMaxZipEntries = 8192;
inline constexpr uint64_t kMaxModJsonBytes = 1024ULL * 1024ULL;

struct InstallZipOptions {
    uint64_t maxUncompressedBytes = kDefaultMaxUncompressedBytes;
    uint32_t maxEntries = kDefaultMaxZipEntries;
    // Returns true when the target mod id currently has a loaded DLL in memory
    // (so a locked folder can stay staged for next startup instead of failing).
    std::function<bool(const std::string& id)> isModLoaded;
};

struct InstallZipResult {
    std::string id;
    std::string name;
    std::string version;
    std::string error;        // empty on success
    bool staged = false;      // true when live folder was locked and staged for next start
    bool replaced = false;    // true when an existing mod folder was replaced or staged over
};

struct InstallFeedback {
    std::string canvasMessage;     // one-line footer text for the Lower Zone Mods tab
    std::string dialogText;        // Cubase alert body text (UTF-8)
    std::string primaryButton;     // first button ("OK" / "确定")
    std::string secondaryButton;   // second button ("Open Log" / "Mods Folder")
    bool isError = false;
    bool openLogOnSecondary = false;
};

bool reservedModId(const std::string& id);
bool validModId(const std::string& id);
bool validPathSegment(const std::string& segment);

using MoveDirFn = std::function<bool(const std::wstring& from, const std::wstring& to)>;

// Moves `staged` into `live`, parking any existing `live` under `<modsRoot>\.trash`
// so a failure can roll back. If rollback fails, sets `*rollbackFailed = true` and
// fills `*error` with the `.trash` path where the previous mod folder remains.
bool swapStagedFolder(const std::wstring& modsRoot, const std::wstring& staged, const std::wstring& live,
                      std::string* error = nullptr, bool* rollbackFailed = nullptr,
                      const MoveDirFn& moveFn = {});

// Installs a Patchbay-style mod zip (one top folder named after mod.json "id")
// into `modsRoot`. Handles both '/' and '\' zip entry separators and streams
// from/to disk without loading the whole archive into memory.
InstallZipResult installZipTo(const std::wstring& zipPath, const std::wstring& modsRoot,
                              const InstallZipOptions& opts = {});

// Moves `modsRoot\.staging\<id>` into `modsRoot\<id>` (called at startup before
// discovery). Returns the number of staged mods applied; invokes `onEntry` (if
// provided) for each attempted entry with (id, applied, detail).
int applyStagedInstallsIn(const std::wstring& modsRoot,
                          const std::function<void(const std::string& id, bool applied, const std::string& detail)>& onEntry = {});

// Formats localized feedback for Settings -> Mods (Cubase alert) and the Lower
// Zone Mods tab footer. `existingNeedsRestart` is true when an already-loaded
// mod uses hooks/patches or has hotReload=false.
InstallFeedback formatInstallFeedback(const InstallZipResult& res, bool existingNeedsRestart, bool zh);

} // namespace cucu::manager
