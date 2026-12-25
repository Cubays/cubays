#pragma once
// Per-project data for mods: the pure part (no Cubase), checked offline by build/cubays-projectdata-selftest.exe.
// Layout on disk (docs/MODS.md, "Per-project data"):
//   <project folder>\Cubays\project-id.json   {"format":1,"projects":{"<file name>":"<id>"}}   one id per project file
//   <project folder>\Cubays\<mod id>.json     {"format":1,"projects":{"<id>":{"<key>":<value>}}}  shared place
//   %APPDATA%\Cubays\projects\<id>\<mod id>.json  {"format":1,"data":{"<key>":<value>}}           local place
//   %APPDATA%\Cubays\projects\<id>\project.json   {"format":1,"path":"<project file>"}            where the id was last seen
// Values are kept as the JSON text the mod gave (validated, outer whitespace trimmed), never re-encoded.
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace cucu::pdata {

constexpr size_t kKeyMax = 64;                  // bytes; [A-Za-z0-9._-]
constexpr size_t kValueMax = 64 * 1024;         // one value's JSON text, bytes
constexpr size_t kSetMax = 1024 * 1024;         // all keys of one mod for one project in one place (JSON text, bytes)
constexpr size_t kReadMax = 16 * 1024 * 1024;   // a file larger than this is not read (treated as unreadable)
constexpr int kDepthMax = 64;                   // JSON nesting

constexpr wchar_t kFolder[] = L"Cubays";        // in the project folder (visible, like Cubase's Audio / Edits)
constexpr wchar_t kIdFile[] = L"project-id.json";
constexpr wchar_t kMetaFile[] = L"project.json";

bool validKey(std::string_view key);
bool validModId(std::string_view id);          // the installer's set: [A-Za-z0-9._-], 1..64, starts alphanumeric, no
                                               // trailing '.', no device name; file names use it in lower case
bool validId(std::string_view id);             // 32 lowercase hex digits
std::string newId();                           // random (BCryptGenRandom)

// --- JSON -------------------------------------------------------------------------------------------------------------
bool validJson(std::string_view text);         // exactly one value, whitespace around allowed, depth <= kDepthMax
std::string_view trimJson(std::string_view text);
using RawObject = std::map<std::string, std::string>;   // key -> raw JSON value text
bool parseObject(std::string_view text, RawObject& out);   // false: not one valid JSON object
std::string writeObject(const RawObject& o, int indent = 0);
std::string quote(std::string_view utf8);                  // JSON string literal
bool unquote(std::string_view raw, std::string& out);      // raw JSON string literal -> UTF-8
size_t setSize(const RawObject& o);                        // the JSON text size of the set, as kSetMax counts it

// --- files ------------------------------------------------------------------------------------------------------------
struct IdEntry { std::wstring name; std::string id; };
using IdFile = std::vector<IdEntry>;
bool parseIdFile(std::string_view text, IdFile& out);
std::string writeIdFile(const IdFile& f);
const IdEntry* findName(const IdFile& f, std::wstring_view name);       // file names compare case-insensitively
void setName(IdFile& f, std::wstring_view name, const std::string& id);
bool removeName(IdFile& f, std::wstring_view name);

// project id -> keys. What it does not understand is written back as it was read: sections that are not an object
// (`raw`) and the top-level fields besides "projects" (`top`, "format" included).
struct SharedFile : std::map<std::string, RawObject> {
    RawObject raw;
    RawObject top;
    bool none() const { return empty() && raw.empty(); }   // no section left
};
bool parseSharedFile(std::string_view text, SharedFile& out);
std::string writeSharedFile(const SharedFile& f);
bool parseLocalFile(std::string_view text, RawObject& out);
std::string writeLocalFile(const RawObject& o);
struct Meta { std::wstring path; };
bool parseMeta(std::string_view text, Meta& out);
std::string writeMeta(const Meta& m);

// --- text and paths ---------------------------------------------------------------------------------------------------
std::string utf8(std::wstring_view w);
std::wstring wide(std::string_view s);
bool sameName(std::wstring_view a, std::wstring_view b);   // ordinal, case-insensitive
bool samePath(std::wstring_view a, std::wstring_view b);   // same, '/' = '\', trailing separators ignored
std::wstring parentOf(std::wstring_view path);
std::wstring leafOf(std::wstring_view path);
std::wstring join(std::wstring_view dir, std::wstring_view leaf);
bool isProjectFile(std::wstring_view path);                // .cpr / .npr
bool isTemplatePath(std::wstring_view path);               // inside a "Project Templates" folder (Cubase's templates)
// Whether Cubase writing `dst` certainly leaves the active project in its file `active`, unchanged: an auto save (.bak), or
// another file that is a template or comes from another document (another open project, Back up Project's copy).
bool keepsActiveFile(std::wstring_view dst, std::wstring_view active, bool otherDocument);
std::wstring idFilePath(std::wstring_view projectDir);
std::wstring sharedFilePath(std::wstring_view projectDir, std::string_view modId);
std::wstring localDir(std::wstring_view dataDir, std::string_view id);         // <data>\projects\<id>
std::wstring localFilePath(std::wstring_view dataDir, std::string_view id, std::string_view modId);
std::wstring metaPath(std::wstring_view dataDir, std::string_view id);

// --- identity ---------------------------------------------------------------------------------------------------------
// What the open project file is, from its folder's id file and this machine's local records. The caller acts on it:
//   None     no id for it yet (no data was ever written for it): reads find nothing, the first write gives it one
//   Same     the id, last seen at this very path
//   Adopted  the id, never seen on this machine (the project came from elsewhere, or its local record was deleted)
//   Moved    the id, last seen at a path that no longer holds it (folder moved / renamed, file renamed)
//   Copied   the id is still held by the project at its last-seen path: this is a copy (copied folder): give it a new id
//            and carry the data over
// `renamed` (with oldName): the id file had no entry for this file name but exactly one entry whose file is gone from
// the folder, taken as the same project renamed while closed.
enum class Kind { None, Same, Adopted, Moved, Copied };
struct Decision { Kind kind = Kind::None; std::string id; bool renamed = false; std::wstring oldName; };
struct Probe {
    std::function<bool(const std::wstring& path)> fileExists;
    std::function<bool(const std::string& id, Meta& out)> meta;                 // local record of an id
    std::function<bool(const std::wstring& projectDir, IdFile& out)> idFile;   // another folder's id file
};
Decision decide(const std::wstring& projectFile, const IdFile& ids, const Probe& probe);

// --- atomic write -----------------------------------------------------------------------------------------------------
// Writes `bytes` to a temporary file beside `path` and renames it over `path` (MoveFileExW, replace + write through), so a
// reader sees the old file or the new one, never a half. Creates the parent folders. false on any failure (the old file
// stays).
bool writeAtomic(const std::wstring& path, std::string_view bytes);
bool readFile(const std::wstring& path, std::string& out);   // false: missing, unreadable or larger than kReadMax
bool fileExists(const std::wstring& path);
bool removeFile(const std::wstring& path);                    // true also when it was not there

} // namespace cucu::pdata
