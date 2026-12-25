// Per-project data for mods: which project is active, its id, the two places, and the copy Cubase makes when it writes
// the project to another file. Formats and identity rules: projectdata_logic.h. docs/MODS.md "Per-project data".
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cwctype>
#include <map>
#include <set>
#include <utility>
#include <cubays/cubays.h>
#include "cubase.h"
#include "hooks.h"
#include "log.h"
#include "model.h"
#include "projectdata.h"
#include "projectdata_logic.h"
#include "runtime.h"
#include "symbols.h"

namespace cucu::projectdata {

using namespace pdata;

namespace {

// What is known of an open project. Cubase's own path for it is only a claim: Back up Project and the start of a Save As
// change it before anything is written, and Back up Project may set it back. So `file` changes when Cubase is seen writing
// the project there, not when Cubase names another path.
struct Project {
    std::wstring file;          // its own file: opened from it, or written to it last; empty: a new project, not written yet
    std::string id;             // the id of `file`; empty: no data written for it
    bool resolved = false;      // `id` has been looked up
    bool doubt = false;         // `file` may be another project's by now, until this one is written again (activeFile())
};
std::map<void*, Project> g_projects;    // the open ones that have been active or were seen written, by MRoot
void* g_active = nullptr;               // the active one at the last look
// Where Cubase wrote a project besides its own file, until the next look: Back up Project with "Keep Current Project
// Active" off leaves the project there.
struct Copy {
    void* root = nullptr;
    std::wstring file;
} g_copy;
std::set<std::string> g_users;  // mods that called projectDataGet / Set / Delete: they hear CU_EVENT_PROJECT_FILE_CHANGED
bool g_filePending = false;     // CU_EVENT_PROJECT_FILE_CHANGED to send at the next tick (never from inside a mod's call)
int  g_saving = 0;              // > 0 while Cubase writes a project file (saveArrangement on the stack, UI thread)
int  g_ticker = 0;
int  g_tick = 0;
bool g_hooked = false;
std::atomic<uint64_t> g_fileWrites{ 0 };   // fileWrites()

using SaveFn = bool(__fastcall*)(void* app, void* doc, void* path);
SaveFn g_origSave = nullptr;

std::wstring dataRoot() { return dataDir(); }

bool insideBackup();

// The active project's path may not be its own now: Cubase writes a project file, or is inside Back up Project after that.
bool inTransit() { return g_saving > 0 || (g_copy.root && insideBackup()); }

// The core sees every write of a project and can tell a backup. Otherwise a file that is there has to do as a sign that
// the project was written to it.
bool seesWrites()
{
    const uintptr_t writer = sym::get("PCubaseApplication::saveArrangement");
    return g_hooked && hooks::coreHookEnabled(writer) && sym::get("PCubaseApplication::backupProject");
}

// The active project's record; an empty one without a project or a path.
Project& active()
{
    static Project none;
    auto it = g_projects.find(g_active);
    return it != g_projects.end() ? it->second : none;
}

// ------------------------------------------------------------------------------------------------------------ files
bool loadIdFile(const std::wstring& dir, IdFile& out)
{
    out.clear();
    std::string text;
    if (!readFile(idFilePath(dir), text)) return false;
    if (!parseIdFile(text, out)) { CU_LOGW("project data: %s is not valid, ignored", narrow(idFilePath(dir)).c_str()); return false; }
    return true;
}

bool saveIdFile(const std::wstring& dir, const IdFile& f)
{
    if (writeAtomic(idFilePath(dir), writeIdFile(f))) return true;
    CU_LOGE("project data: cannot write %s (error %lu)", narrow(idFilePath(dir)).c_str(), GetLastError());
    return false;
}

bool loadMeta(const std::string& id, Meta& m)
{
    std::string text;
    return readFile(metaPath(dataRoot(), id), text) && parseMeta(text, m);
}

bool saveMeta(const std::string& id, const std::wstring& file)
{
    if (writeAtomic(metaPath(dataRoot(), id), writeMeta(Meta{ file }))) return true;
    CU_LOGE("project data: cannot write the local record of %s (error %lu)", id.c_str(), GetLastError());
    return false;
}

// The files of one folder's Cubays\ that are shared data (every <mod>.json but the id file).
std::vector<std::wstring> sharedFiles(const std::wstring& dir)
{
    std::vector<std::wstring> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(join(join(dir, kFolder), L"*.json").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (sameName(fd.cFileName, kIdFile)) continue;
        out.push_back(join(join(dir, kFolder), fd.cFileName));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return out;
}

// The local record folders (one per id) under %APPDATA%\Cubays\projects.
std::vector<std::string> localIds()
{
    std::vector<std::string> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(join(join(dataRoot(), L"projects"), L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        std::string id = utf8(fd.cFileName);
        if (validId(id)) out.push_back(id);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return out;
}

// What every local record holds, for Settings > Mods (which asks for every mod on each page build, sync and project
// switch): record id -> the mods with a local file (<mod>.json) or a marker for shared data (<mod>.shared, written beside
// the local files whenever the mod's shared section for that id is written, copied or found). Built from the record
// folders alone - no project folder is opened (they may be on a slow or offline drive) - and rebuilt after a change.
std::map<std::string, std::set<std::wstring>> g_index;
bool g_indexDirty = true;

std::wstring holdKey(const std::string& mod)        // the mod's file stem in a record folder (lower case)
{
    std::wstring leaf = leafOf(localFilePath(L"x", "x", mod));
    return leaf.substr(0, leaf.size() - 5);         // without ".json"
}

std::wstring markerPath(const std::string& id, const std::string& mod)
{
    return join(localDir(dataRoot(), id), holdKey(mod) + L".shared");
}

void markShared(const std::string& id, const std::string& mod, bool on)
{
    if (id.empty()) return;
    std::wstring p = markerPath(id, mod);
    if (on ? fileExists(p) : !fileExists(p)) return;
    bool ok = on ? writeAtomic(p, "") : removeFile(p);
    if (!ok) CU_LOGW("project data: cannot %s %s (error %lu)", on ? "write" : "remove", narrow(p).c_str(), GetLastError());
    g_indexDirty = true;
}

void ensureIndex()
{
    if (!g_indexDirty) return;
    g_indexDirty = false;
    g_index.clear();
    for (const auto& id : localIds()) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(join(localDir(dataRoot(), id), L"*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            std::wstring n = fd.cFileName;
            for (auto& c : n) c = (wchar_t)towlower(c);
            std::wstring stem;
            if (n.size() > 5 && n.compare(n.size() - 5, 5, L".json") == 0) stem = n.substr(0, n.size() - 5);
            else if (n.size() > 7 && n.compare(n.size() - 7, 7, L".shared") == 0) stem = n.substr(0, n.size() - 7);
            if (stem.empty() || sameName(n, kMetaFile)) continue;
            g_index[id].insert(stem);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
}

bool holds(const std::string& id, const std::string& mod)
{
    auto it = g_index.find(id);
    return it != g_index.end() && it->second.count(holdKey(mod));
}

// Edits one project's section of a shared file in place: fn(section) returns true when it changed something. The file is
// removed when no section is left. false when it could not be read or written.
template <class F> bool editShared(const std::wstring& path, F&& fn)
{
    std::string text;
    SharedFile f;
    if (fileExists(path)) {
        if (!readFile(path, text) || !parseSharedFile(text, f)) {
            CU_LOGE("project data: %s cannot be read, left as it is", narrow(path).c_str());
            return false;
        }
    }
    if (!fn(f)) return true;
    for (auto it = f.begin(); it != f.end();) it = it->second.empty() ? f.erase(it) : std::next(it);
    bool empty = f.none() && f.top.size() == f.top.count("format");     // nothing left, not even a field of a newer writer
    bool ok = empty ? removeFile(path) : writeAtomic(path, writeSharedFile(f));
    if (!ok) CU_LOGE("project data: cannot write %s (error %lu)", narrow(path).c_str(), GetLastError());
    return ok;
}

// Copies one id's local files to another id (every <mod>.json; the record itself is written by the caller).
void copyLocal(const std::string& from, const std::string& to)
{
    g_indexDirty = true;
    WIN32_FIND_DATAW fd;
    std::wstring src = localDir(dataRoot(), from);
    HANDLE h = FindFirstFileW(join(src, L"*").c_str(), &fd);         // <mod>.json and the <mod>.shared markers
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        std::wstring n = fd.cFileName;
        bool json = n.size() > 5 && sameName(n.substr(n.size() - 5), L".json");
        bool marker = n.size() > 7 && sameName(n.substr(n.size() - 7), L".shared");
        if (!json && !marker) continue;
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || sameName(fd.cFileName, kMetaFile)) continue;
        std::string bytes;
        std::wstring dst = join(localDir(dataRoot(), to), fd.cFileName);
        if (!readFile(join(src, fd.cFileName), bytes) || !writeAtomic(dst, bytes))
            CU_LOGE("project data: cannot copy %s to %s", utf8(fd.cFileName).c_str(), narrow(dst).c_str());
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// ------------------------------------------------------------------------------------------------------- identity
// Resolves `file` (an open project's) to its id and applies what decide() found: a moved or renamed project's record
// and id file are brought up to date, a copied folder gets a new id with the data carried over.
// `opened`: the project was just opened from it, so it can have been renamed before. Later its name in the id file decides.
std::string resolve(const std::wstring& file, bool opened)
{
    std::wstring dir = parentOf(file), name = leafOf(file);
    IdFile ids;
    loadIdFile(dir, ids);
    if (ids.empty() || (!opened && !findName(ids, name))) return {};
    Probe probe;
    probe.fileExists = [](const std::wstring& p) {          // the file of an open project is not up for adoption
        return fileExists(p) || std::any_of(g_projects.begin(), g_projects.end(),
                                            [&](const auto& e) { return samePath(e.second.file, p); });
    };
    probe.meta = [](const std::string& id, Meta& m) { return loadMeta(id, m); };
    probe.idFile = [](const std::wstring& d, IdFile& f) { return loadIdFile(d, f); };
    Decision d = decide(file, ids, probe);
    switch (d.kind) {
    case Kind::None:
        return {};
    case Kind::Same:
        return d.id;
    case Kind::Adopted:
    case Kind::Moved:
        CU_LOGI("project data: %s is project %s (%s%s)", narrow(file).c_str(), d.id.c_str(),
                d.kind == Kind::Adopted ? "first seen on this computer" : "moved",
                d.renamed ? (", renamed from " + narrow(d.oldName)).c_str() : "");
        if (d.renamed) {
            removeName(ids, d.oldName);
            setName(ids, name, d.id);
            saveIdFile(dir, ids);
        }
        saveMeta(d.id, file);
        return d.id;
    case Kind::Copied: {
        std::string id = newId();
        CU_LOGI("project data: %s is a copy of project %s: new id %s, its data carried over", narrow(file).c_str(),
                d.id.c_str(), id.c_str());
        copyLocal(d.id, id);
        saveMeta(id, file);
        for (const auto& f : sharedFiles(dir))
            editShared(f, [&](SharedFile& s) {
                auto it = s.find(d.id);
                if (it == s.end()) return false;
                s[id] = it->second;
                s.erase(d.id);          // in this folder the old id belongs to the original, which lives elsewhere
                return true;
            });
        if (d.renamed) removeName(ids, d.oldName);
        setName(ids, name, id);
        saveIdFile(dir, ids);
        return id;
    }
    }
    return {};
}

// The active project's folder may hold shared data this computer has no marker for (the folder came from elsewhere, or
// was written before markers): mark it. Each time a project becomes active - one folder, the one resolve() just read.
void noteShared(const Project& p)
{
    if (p.id.empty()) return;
    for (const auto& f : sharedFiles(parentOf(p.file))) {
        std::string text;
        SharedFile s;
        if (!readFile(f, text) || !parseSharedFile(text, s)) continue;
        auto it = s.find(p.id);
        if (it == s.end() || it->second.empty()) continue;
        std::wstring stem = leafOf(f);
        stem.resize(stem.size() - 5);                    // <mod>.json -> <mod>
        markShared(p.id, utf8(stem), true);
    }
}

void lookUp(Project& p, bool opened = false)
{
    if (p.resolved || p.file.empty()) return;
    p.id = resolve(p.file, opened);
    p.resolved = true;
    noteShared(p);
}

// Brings the active project's record up to date. Never while its path is in transit.
void refresh()
{
    if (inTransit()) return;
    void* root = cb::activeRoot();
    const Copy copy = std::exchange(g_copy, {});
    const bool switched = root != g_active;
    if (switched) g_filePending = false;                     // CU_EVENT_PROJECT_CHANGED tells the mods
    g_active = root;
    // A closed one's address can be reused.
    std::erase_if(g_projects, [&](const auto& e) { return e.first != root && !cb::projectOpen(e.first); });
    std::wstring named;
    if (auto it = g_projects.find(copy.root); copy.root != root && it != g_projects.end() &&
                                              cb::projectFile(copy.root, named) && samePath(named, copy.file))
        it->second = { named };
    if (!root) return;
    if (!cb::activeProjectFile(named)) { g_projects[root] = {}; return; }    // a new project has no path until its first save
    auto [it, first] = g_projects.try_emplace(root);
    Project& p = it->second;
    if (first || (switched && !p.file.empty() && !samePath(named, p.file))) {
        p = {};
        if (fileExists(named)) p.file = named;               // opened from it
        lookUp(p, true);
    } else if (switched) {
        p.resolved = false;
        if (!p.file.empty() && !fileExists(p.file)) p.doubt = true;
    } else if (!samePath(named, p.file) && (samePath(named, copy.file) || !seesWrites()) && fileExists(named)) {
        // Not for any file that is there: a Save As over a file names it before it is written.
        p.doubt = !samePath(named, copy.file) && (p.doubt || p.file.empty());
        p.file = named;
        p.resolved = false;
        g_filePending = true;
    }
    lookUp(p);
}

// The active project's id, given one when it has none (its first write). false: it cannot be written.
bool ensureId()
{
    Project& p = active();
    if (!p.id.empty()) return true;
    std::wstring dir = parentOf(p.file), name = leafOf(p.file);
    IdFile ids;
    if (!loadIdFile(dir, ids) && fileExists(idFilePath(dir))) {
        // Rewriting it would drop the ids of the other projects in that folder.
        CU_LOGE("project data: %s cannot be read - no id given to %s", narrow(idFilePath(dir)).c_str(), narrow(name).c_str());
        return false;
    }
    if (findName(ids, name)) {
        // The file has an id after all (written since the last look): use it, never replace it.
        p.id = resolve(p.file, false);
        if (!p.id.empty()) return true;
        CU_LOGE("project data: %s has an id entry that cannot be used - no id given", narrow(p.file).c_str());
        return false;
    }
    std::string id = newId();
    setName(ids, name, id);
    if (!saveIdFile(dir, ids) || !saveMeta(id, p.file)) return false;
    CU_LOGI("project data: %s gets id %s", narrow(p.file).c_str(), id.c_str());
    p.id = id;
    return true;
}

// Cubase wrote a project (id `src` at `srcFile`) to `dst`, another file: that file gets its own id and a copy of the data,
// local and shared (shared data of every mod, installed or not).
// Returns the new id (empty: nothing carried).
std::string carryOver(const std::string& src, const std::wstring& srcFile, const std::wstring& dst)
{
    std::wstring srcDir = parentOf(srcFile), dstDir = parentOf(dst), dstName = leafOf(dst);
    IdFile ids;
    if (!loadIdFile(dstDir, ids) && fileExists(idFilePath(dstDir))) {
        CU_LOGE("project data: %s cannot be read - the data of %s is not carried to %s", narrow(idFilePath(dstDir)).c_str(),
                src.c_str(), narrow(dst).c_str());
        return {};
    }
    std::string id = newId();
    std::string replaced;
    if (const IdEntry* e = findName(ids, dstName)) replaced = e->id;      // Save As over another project: that one is gone
    copyLocal(src, id);
    saveMeta(id, dst);
    for (const auto& f : sharedFiles(srcDir)) {
        std::string text;
        SharedFile s;
        if (!readFile(f, text) || !parseSharedFile(text, s)) continue;
        auto it = s.find(src);
        if (it == s.end()) continue;
        RawObject keys = it->second;
        bool ok = editShared(join(join(dstDir, kFolder), leafOf(f)), [&](SharedFile& d) {
            d[id] = keys;
            if (!replaced.empty()) d.erase(replaced);
            return true;
        });
        std::wstring stem = leafOf(f);
        stem.resize(stem.size() - 5);                    // <mod>.json -> <mod>
        if (ok && !keys.empty()) markShared(id, utf8(stem), true);
    }
    if (!replaced.empty())
        for (const auto& f : sharedFiles(dstDir))
            editShared(f, [&](SharedFile& d) { return d.erase(replaced) > 0; });
    setName(ids, dstName, id);
    saveIdFile(dstDir, ids);
    CU_LOGI("project data: %s written as %s: new id %s with a copy of the data of %s", narrow(srcFile).c_str(),
            narrow(dst).c_str(), id.c_str(), src.c_str());
    return id;
}

// Cubase wrote the project `root` (nullptr: none, or not known which) to `file`. `own`: that is the project's file now;
// otherwise a copy (Back up Project, Save as Template). The data goes along from the project's own file so far; not for an
// inactive project in doubt, whose file can have the active one's.
void noteWrite(void* root, const std::wstring& file, bool own)
{
    std::string id;
    bool same = false;
    if (auto it = g_projects.find(root); it != g_projects.end() && !it->second.file.empty()) {
        Project& p = it->second;
        same = samePath(p.file, file);
        if (!same && isTemplatePath(file)) {
            CU_LOGI("project data: %s is a project template - its data is not copied there", narrow(file).c_str());
        } else if (!same && fileExists(file) && (!p.doubt || root == g_active)) {
            lookUp(p);
            if (!p.id.empty()) id = carryOver(p.id, p.file, file);
        }
    }
    for (auto& [other, p] : g_projects)
        if (other != root && samePath(p.file, file)) { p.doubt = true; p.resolved = false; }    // the data is the file's
    if (!own) {
        if (root) g_copy = { root, file };
        return;
    }
    Project& p = g_projects[root];
    p.doubt = false;
    if (same) return;
    p.file = file;
    p.id = id;
    p.resolved = !id.empty();
    if (root == g_active) g_filePending = true;
}

// --------------------------------------------------------------------------------------------------------- save hook
// true when Cubase's Back up Project worker is on this thread's stack. It writes the document of its window: the active
// project's, or another open project's (seen live), so documentKind() takes it for a save of that project.
bool insideBackup()
{
    uintptr_t fn = sym::get("PCubaseApplication::backupProject");
    if (!fn) return false;
    void* frames[64];
    USHORT n = RtlCaptureStackBackTrace(1, 64, frames, nullptr);
    for (USHORT i = 0; i < n; ++i) {
        DWORD64 base = 0;
        PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry((DWORD64)frames[i] - 1, &base, nullptr);
        for (int k = 0; rf && k < 8; ++k) {
            if (base + rf->BeginAddress == fn) return true;
            const BYTE* ui = (const BYTE*)(base + rf->UnwindData);
            if (!((ui[0] >> 3) & UNW_FLAG_CHAININFO)) break;       // a cold part chains to its function's primary entry
            rf = (PRUNTIME_FUNCTION)(ui + 4 + ((ui[2] + 1) & ~1) * 2);
        }
    }
    return false;
}

struct SaveScope {
    explicit SaveScope(bool keepsFile) { ++g_saving; if (!keepsFile) ++g_fileWrites; }
    ~SaveScope() { --g_saving; }
};

bool __fastcall hkSave(void* app, void* doc, void* path)
{
    if (!onUiThread()) {                                     // Cubase writes projects on its UI thread; anything else passes
        ++g_fileWrites;                                      // not looked at, so it counts, before and after
        bool ok = g_origSave(app, doc, path);
        ++g_fileWrites;
        return ok;
    }
    struct Write {
        void* root = nullptr;       // the open project whose document is written; nullptr: none, or not known which
        bool backup = false;        // written inside Back up Project: a copy
        bool keepsFile = false;     // certain: the active project's file is not touched (fileWrites())
        std::wstring dst, named;    // the path Cubase was given; the project's before the write
    } w;
    callCore("project data: save begins", [&] {
        std::wstring dst;
        if (!cb::fnpathFile(path, dst)) return;
        w.keepsFile = keepsActiveFile(dst, {}, false);
        if (!isProjectFile(dst)) return;                                   // auto save (.bak) and the like
        const cb::DocKind kind = cb::documentKind(doc, &w.root);
        if (kind == cb::DocKind::Active) w.root = cb::activeRoot();
        else if (kind != cb::DocKind::OtherProject) w.root = nullptr;
        w.backup = insideBackup();
        if (!w.backup) refresh();                                          // a project not looked at yet
        w.dst = dst;
        cb::projectFile(w.root, w.named);
        std::wstring now;
        cb::activeProjectFile(now);
        const Project& p = active();
        w.keepsFile = keepsActiveFile(dst, p.file.empty() ? now : p.file,
                                      w.backup || kind == cb::DocKind::Copy || kind == cb::DocKind::OtherProject);
        CU_LOGD("project data: Cubase writes %s%s (document: %s; doc %p, its root %p, active root %p; Cubase's active file "
                "%s; ours %s, id %s)", narrow(dst).c_str(), w.backup ? " in Back up Project" : "",
                kind == cb::DocKind::Active ? "the active project" : kind == cb::DocKind::Copy ? "of no project"
                         : kind == cb::DocKind::OtherProject ? "another open project" : "unknown (layout check failed)",
                doc, w.root, cb::activeRoot(), narrow(now).c_str(), narrow(p.file).c_str(),
                p.id.empty() ? "none" : p.id.c_str());
    });
    bool ok;
    {
        SaveScope s(w.keepsFile);
        ok = g_origSave(app, doc, path);
    }
    callCore("project data: save ends", [&] {
        if (!ok || w.dst.empty()) return;
        // The project is where Cubase names it after the write: the path given, or in unstable mode (<name>-01.cpr) another
        // one. Still at the old path: a template.
        std::wstring now;
        const bool there = cb::projectFile(w.root, now) &&
                           (samePath(now, w.dst) || !samePath(now, w.named)) && fileExists(now);
        if (there && !samePath(now, w.dst))
            CU_LOGI("project data: Cubase wrote the project to %s, not %s (unstable mode)", narrow(now).c_str(),
                    narrow(w.dst).c_str());
        noteWrite(w.root, there ? now : w.dst, there && !w.backup);
    });
    return ok;
}

// ------------------------------------------------------------------------------------------------------------ sets
int checkCall(const std::string& mod, int place, const char* key)
{
    if (!onUiThread()) return CU_PD_THREAD;
    if (!validModId(mod)) return CU_PD_BAD_ARG;
    g_users.insert(mod);
    if (!key || !validKey(key) || (place != CU_PROJECT_LOCAL && place != CU_PROJECT_SHARED)) return CU_PD_BAD_ARG;
    if (!cb::projectFileAvailable()) return CU_PD_UNAVAILABLE;
    refresh();
    if (active().file.empty()) return CU_PD_NO_PROJECT;
    return CU_PD_OK;
}

std::wstring setPath(const std::string& mod, int place)
{
    return place == CU_PROJECT_LOCAL ? localFilePath(dataRoot(), active().id, mod) : sharedFilePath(parentOf(active().file), mod);
}

// Reads the mod's keys of the active project in `place`. false: the file is there but cannot be read.
bool loadSet(const std::string& mod, int place, RawObject& out)
{
    out.clear();
    std::wstring path = setPath(mod, place);
    if (!fileExists(path)) return true;
    std::string text;
    if (place == CU_PROJECT_LOCAL) {
        if (readFile(path, text) && parseLocalFile(text, out)) return true;
    } else {
        SharedFile f;
        if (readFile(path, text) && parseSharedFile(text, f)) {
            if (auto it = f.find(active().id); it != f.end()) out = it->second;
            return true;
        }
    }
    CU_LOGE("project data: %s cannot be read", narrow(path).c_str());
    return false;
}

bool storeSet(const std::string& mod, int place, const RawObject& keys)
{
    std::wstring path = setPath(mod, place);
    if (place == CU_PROJECT_SHARED) {
        bool ok = editShared(path, [&](SharedFile& f) { f[active().id] = keys; return true; });
        if (ok) markShared(active().id, mod, !keys.empty());
        return ok;
    }
    g_indexDirty = true;
    bool ok = keys.empty() ? removeFile(path) : writeAtomic(path, writeLocalFile(keys));
    if (!ok) CU_LOGE("project data: cannot write %s (error %lu)", narrow(path).c_str(), GetLastError());
    return ok;
}

bool hasShared(const std::wstring& dir, const std::string& id, const std::string& mod)
{
    std::string text;
    SharedFile f;
    return readFile(sharedFilePath(dir, mod), text) && parseSharedFile(text, f) && f.count(id) && !f[id].empty();
}

// Whether the mod keeps anything for project `id` (its local record; the shared section when its file is known).
bool hasData(const std::string& id, const std::wstring& file, const std::string& mod)
{
    if (id.empty()) return false;
    return fileExists(localFilePath(dataRoot(), id, mod)) || (!file.empty() && hasShared(parentOf(file), id, mod));
}

// The active project's name as Cubase shows it: its file name without the extension (empty: none).
std::string activeName()
{
    std::wstring n = leafOf(active().file);
    if (size_t dot = n.rfind(L'.'); dot != std::wstring::npos && dot > 0) n.resize(dot);
    return utf8(n);
}

} // namespace

void start()
{
    if (!cb::projectFileAvailable()) CU_LOGW("project data: project reads are off on this Cubase build - the API answers CU_PD_UNAVAILABLE");
    g_ticker = addTicker([] {
        if (++g_tick % 8) return;            // ~4 Hz: keeps the active project's id ready before a save needs it
        refresh();
        if (!g_filePending) return;
        g_filePending = false;
        CU_LOGI("project data: the active project is now %s - CU_EVENT_PROJECT_FILE_CHANGED to %zu mod(s)",
                narrow(active().file).c_str(), g_users.size());
        for (const std::string& m : std::set<std::string>(g_users)) model::notifyOwner(m, CU_EVENT_PROJECT_FILE_CHANGED);
    }, "project data");
    uintptr_t a = sym::get("PCubaseApplication::saveArrangement");
    if (!a) {
        CU_LOGW("project data: Cubase's project writer is not mapped on this build - Save As / Back up Project do not "
                "carry data over, and writes are not held back while Cubase saves");
        return;
    }
    if (hooks::install(a, (void*)&hkSave, (void**)&g_origSave, "PCubaseApplication::saveArrangement")) g_hooked = true;
    else CU_LOGW("project data: hook on the project writer failed - Save As / Back up Project do not carry data over");
}

bool saving() { return inTransit(); }

FileState activeFile(std::wstring& path)
{
    const cb::ProjectPath named = cb::activeProjectPath(path);
    if (named != cb::ProjectPath::File) return named == cb::ProjectPath::None ? FileState::Unsaved : FileState::Unknown;
    // refresh() may ask the disk; a network drive could hold up the UI thread.
    if (path[1] != L':' || GetDriveTypeW(path.substr(0, 3).c_str()) == DRIVE_REMOTE) return FileState::Unknown;
    refresh();
    const Project& p = active();
    if (p.file.empty()) return fileExists(path) ? FileState::Unknown : FileState::Unsaved;     // there, but not written by it
    if (!samePath(p.file, path)) return FileState::Unsaved;
    return p.doubt ? FileState::Unknown : FileState::Saved;
}

bool fileWrites(uint64_t& count)
{
    count = g_fileWrites;
    return g_hooked && hooks::coreHookEnabled(sym::get("PCubaseApplication::saveArrangement"));
}

void stop()
{
    if (g_ticker) removeTicker(g_ticker);
    g_ticker = 0;
}

int get(const std::string& mod, int place, const char* key, char* buf, int cap)
{
    if (buf && cap > 0) buf[0] = 0;
    int rc = checkCall(mod, place, key);
    if (rc != CU_PD_OK) return rc;
    if (active().id.empty()) return CU_PD_NOT_FOUND;
    RawObject keys;
    if (!loadSet(mod, place, keys)) return CU_PD_IO;
    auto it = keys.find(key);
    if (it == keys.end()) return CU_PD_NOT_FOUND;
    int n = (int)it->second.size();
    if (buf && cap > n) memcpy(buf, it->second.c_str(), (size_t)n + 1);
    return n;
}

int set(const std::string& mod, int place, const char* key, const char* json)
{
    int rc = checkCall(mod, place, key);
    if (rc != CU_PD_OK) return rc;
    if (!json) return CU_PD_BAD_ARG;
    std::string_view v = trimJson(json);
    if (v.size() > kValueMax) return CU_PD_TOO_LARGE;
    if (!validJson(v)) return CU_PD_BAD_ARG;
    if (inTransit()) return CU_PD_BUSY;
    if (!ensureId()) return CU_PD_IO;
    RawObject keys;
    if (!loadSet(mod, place, keys)) return CU_PD_IO;
    keys[key] = std::string(v);
    if (setSize(keys) > kSetMax) return CU_PD_TOO_LARGE;
    return storeSet(mod, place, keys) ? CU_PD_OK : CU_PD_IO;
}

int remove(const std::string& mod, int place, const char* key)
{
    int rc = checkCall(mod, place, key);
    if (rc != CU_PD_OK) return rc;
    if (active().id.empty()) return CU_PD_NOT_FOUND;
    if (inTransit()) return CU_PD_BUSY;
    RawObject keys;
    if (!loadSet(mod, place, keys)) return CU_PD_IO;
    if (!keys.erase(key)) return CU_PD_NOT_FOUND;
    return storeSet(mod, place, keys) ? CU_PD_OK : CU_PD_IO;
}

int stored(const std::string& mod, std::string* project)
{
    if (project) project->clear();
    if (!onUiThread() || !validModId(mod) || !cb::projectFileAvailable()) return 0;
    refresh();
    if (project) *project = activeName();
    ensureIndex();                                  // no file opened per mod: the record index answers
    int bits = 0;
    if (!active().id.empty() && holds(active().id, mod)) bits |= 1 | 2;
    if (!(bits & 2))
        for (const auto& [id, mods] : g_index)
            if (id != active().id && mods.count(holdKey(mod))) { bits |= 2; break; }
    return bits;
}

int clear(const std::string& mod, bool allProjects, const std::string& expectProject)
{
    if (!onUiThread() || !validModId(mod)) return kNothing;
    if (inTransit()) return kBusy;
    refresh();
    if (!allProjects && activeName() != expectProject) {
        CU_LOGW("project data: not cleared - the active project is \"%s\" now, the question was about \"%s\"",
                activeName().c_str(), expectProject.c_str());
        return kProjectChanged;
    }
    bool ok = true, any = false;
    auto clearOne = [&](const std::string& id, const std::wstring& file) {
        bool had = hasData(id, file, mod);
        bool sharedGone = true;
        if (had) {
            any = true;
            if (!removeFile(localFilePath(dataRoot(), id, mod))) ok = false;
            if (!file.empty() && fileExists(sharedFilePath(parentOf(file), mod)))
                if (!editShared(sharedFilePath(parentOf(file), mod), [&](SharedFile& f) { return f.erase(id) > 0; })) {
                    ok = false;
                    sharedGone = false;
                }
        }
        if (sharedGone) markShared(id, mod, false);
        g_indexDirty = true;
    };
    if (!active().id.empty()) clearOne(active().id, active().file);
    if (allProjects) {
        // Only the records the index says hold something for this mod: their project folders are opened, no others.
        ensureIndex();
        std::vector<std::string> ids;
        for (const auto& [id, mods] : g_index)
            if (id != active().id && mods.count(holdKey(mod))) ids.push_back(id);
        for (const auto& id : ids) {
            Meta m;
            clearOne(id, loadMeta(id, m) ? m.path : std::wstring());
        }
    }
    if (!any) return kNothing;
    CU_LOGI("project data: cleared the data of %s for %s%s", mod.c_str(), allProjects ? "all projects" : "this project",
            ok ? "" : " (some files could not be changed)");
    model::notifyOwner(mod, CU_EVENT_PROJECT_DATA_CLEARED);
    return ok ? kCleared : kPartly;
}

} // namespace cucu::projectdata
