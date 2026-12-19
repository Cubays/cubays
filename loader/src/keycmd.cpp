// Mod key commands (keycmd.h).
#include <windows.h>
#include <shlobj.h>
#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <tuple>
#include <type_traits>
#include <vector>
#include "cubase.h"
#include "hooks.h"
#include "i18n.h"
#include "keycmd.h"
#include "keycmd_logic.h"
#include "log.h"
#include "mods.h"
#include "notice.h"
#include "runtime.h"
#include "symbols.h"
#include "textinput.h"

namespace cucu::keycmd {

namespace {

// Offsets / vslots (symbols.cpp "key commands"): used only once verifyManager() passed.
struct Layout {
    int icm = -1, bindings = -1, orphans = -1;
    int vsRegister = -1, vsAddKey = -1, vsFind = -1, vsFindBinding = -1, vsExecute = -1, vsAddHandler = -1, vsRemoveHandler = -1;
    int listCount = -1, arrayAt = -1, listRemove = -1, listIterator = -1, iterNext = -1;
    int keyKey = -1, keyCat = -1, keyName = -1, poolApplied = -1, cmdDisplay = -1;
    uintptr_t cmdVtable = 0;             // GCommand's vtable: what a command found by name is checked against
    bool cmdApi = false;                 // find / execute / display verified: commandLabel and runCommand (not the key layer) need them
} L;

struct Entry {
    std::string modId, cmdId;
    bool registered = false;
    std::string display;                 // pending retry text
    CuCommandFn fn = nullptr;
    void* user = nullptr;
    HMODULE module = nullptr;            // the build that set fn
    FireState fire;                      // once-per-press record (shouldFire)
    uint64_t repeatLogged = 0;           // press whose dropped repeats were logged
};

std::map<std::string, Entry> g_cmds;     // Cubase name -> entry. Never erased: Cubase has no unregister.
std::set<std::string> g_unloading;       // mods between CubaysModExit and the next CubaysModMain
bool g_active = false;                   // manager verified, handler added
bool g_late = false;                     // Key Commands.xml may be loaded: registrations take the late path
bool g_zh = false;
void* g_mgr = nullptr;                   // GCommandManager* (a static object: lives as long as the process)
int g_ticker = 0, g_tick = 0, g_retryTicks = 0;
bool g_restored = false;
bool g_captureOk = true;                 // false: the file load could not be confirmed, the shadow is left alone
bool g_lateStartSeen = false;
std::vector<std::tuple<std::string, uint32_t, std::string>> g_pendingConflicts;   // dropStealingOrphans -> told after the guarded call
std::set<std::string> g_listed;          // Cubays commands Key Commands.xml listed at start (read before Cubase loads it)
bool g_listedOk = false;
Shadow g_shadow;
Marks g_marks;                           // keycommands.json: held / forgotten commands, owner of each entry (keycmd_logic.h)
bool g_shadowLoaded = false;             // loadShadow ran (start does; an uninstall in a session without key commands loads it lazily)
bool g_shadowBlocked = false;            // keycommands.json is there but could not be read: never written this session
HHOOK g_msgHook = nullptr;
KeyState g_keys;                         // what the UI thread removed from its queue (message hook)

// ------------------------------------------------------------------ guarded calls into Cubase
bool sehInvoke(void (*fn)(void*), void* ctx)
{
    __try { fn(ctx); return true; }
    __except (cb::faultFilterOuter()) { return false; }
}
template <class F> bool guarded(F&& f)
{
    using T = std::remove_reference_t<F>;
    return sehInvoke([](void* c) { (*static_cast<T*>(c))(); }, (void*)&f);
}

void* icm() { return (char*)g_mgr + L.icm; }

std::string fstr(void* obj, int off) { return cb::fstringText((char*)obj + off); }

// Walks the live binding array (GKeyCommand objects). Never keeps a pointer: Reset / Clear / load free them.
template <class F> void eachBinding(F&& f)
{
    void* arr = (char*)g_mgr + L.bindings;
    int n = cb::vcall<int>(arr, L.listCount);
    for (int i = 0; i < n; ++i)
        if (void* k = cb::vcall<void*>(arr, L.arrayAt, i)) f(k);
}

std::map<std::string, std::vector<uint32_t>> liveBindings()
{
    std::map<std::string, std::vector<uint32_t>> r;
    eachBinding([&](void* k) {
        if (fstr(k, L.keyCat) == kCategory) r[fstr(k, L.keyName)].push_back(cb::at<uint32_t>(k, L.keyKey));
    });
    return r;
}

// Which command a key is bound to ("" = free). ICommandManager::findBinding (0x367e700) matches on the normalised
// key hash (GKeyCommand+0x14: a letter in character form and the same letter in virtual-key form differ in their raw
// value, not in the hash), exactly the check Cubase's own register makes before it re-binds an orphan (0x367bf80).
// A miss only feeds its "unknown key" counter (a status line after 10000 identical misses in a row).
std::string keyOwner(uint32_t key)
{
    void* k = cb::vcall<void*>(icm(), L.vsFindBinding, &key);
    return k ? fstr(k, L.keyCat) + "/" + fstr(k, L.keyName) : std::string();
}

// "<Mod name> - <label>" of a registered command in the UI language, for the notice.
std::string displayFor(const std::string& name)
{
    auto it = g_cmds.find(name);
    if (it == g_cmds.end()) return name;
    const ModInfo* m = findMod(it->second.modId);
    if (!m) return name;
    const bool z = i18n::ready() ? !strcmp(i18n::uiLanguage(), "zh") : g_zh;
    for (auto& c : m->commands)
        if (c.id == it->second.cmdId) return displayText(m->nameFor(z ? "zh" : "en"), c.labelEn, c.labelZh, z);
    return name;
}

// A kept binding that is not put back because its key now belongs to another command: logged, and the user is told (the
// notice stays until its cross).
void reportConflict(const std::string& name, uint32_t key, const std::string& who)
{
    CU_LOGI("key commands: %s - kept key %08X not restored, it belongs to %s", name.c_str(), key, who.c_str());
    const bool z = i18n::ready() ? !strcmp(i18n::uiLanguage(), "zh") : g_zh;
    ConflictText t = conflictText(displayFor(name), keyText(key), z);
    char k[16];
    snprintf(k, sizeof k, "%08X", key);
    notice::attention("keycmd:" + name + ":" + k, t.title, t.lines);
}

// Rule 6 of the review: a late register re-attaches our orphan (a file binding parked because the command did not
// exist at load) and Cubase then takes its key away from whatever command holds it now. Drop those orphans first.
void dropStealingOrphans(const std::string& name)
{
    // Forgotten (uninstalled, key commands deleted): no binding of it comes back, whoever holds the key. Held (switched off while it
    // ran): what the file parked for it is what a session without the mod saved, not what was kept; restoreFor puts the kept key
    // back (and tells the user when it is taken). Both drop the parked binding without a notice of their own.
    const bool forgotten = g_marks.forgotten.count(name) > 0 || g_marks.held.count(name) > 0;
    void* list = (char*)g_mgr + L.orphans;
    std::vector<void*> drop;
    std::vector<std::pair<uint32_t, std::string>> conflicts;
    void* it = cb::vcall<void*>(list, L.listIterator);
    if (!it) return;
    while (void* k = cb::vcall<void*>(it, L.iterNext)) {
        if (fstr(k, L.keyCat) != kCategory || fstr(k, L.keyName) != name) continue;
        uint32_t key = cb::at<uint32_t>(k, L.keyKey);
        std::string who = keyOwner(key);
        if (who.empty() && !forgotten) continue;
        if (who.empty()) CU_LOGI("key commands: %s - parked binding %08X dropped (%s)", name.c_str(), key,
                                 g_marks.forgotten.count(name) ? "the mod was uninstalled" : "the kept key is put back instead");
        else {
            CU_LOGI("key commands: %s - parked binding %08X dropped, the key belongs to %s", name.c_str(), key, who.c_str());
            if (!forgotten) conflicts.emplace_back(key, who);
        }
        drop.push_back(k);
    }
    cb::vcall<void>(it, 0, 1);                       // iterator's deleting destructor
    // The orphan list owns its items (mode 1, set in the manager ctor 0x3679b50): remove releases the GKeyCommand.
    for (void* k : drop) cb::vcall<char>(list, L.listRemove, k);
    for (auto& c : conflicts) g_pendingConflicts.emplace_back(name, c.first, c.second);
}

bool saveShadow();

// ICommandManager::register(cat, name, desc16, key*, group) -> GCommand* (0 while registration is frozen).
bool registerOne(const std::string& name, Entry& e)
{
    void* r = nullptr;
    bool ok = guarded([&] {
        if (g_late) dropStealingOrphans(name);
        uint32_t key = 0;                            // rule 5: never a default key
        std::wstring w = widen(e.display);
        r = cb::vcall<void*>(icm(), L.vsRegister, kCategory, name.c_str(), w.c_str(), &key, (const char*)nullptr);
    });
    for (auto& [n, key, who] : g_pendingConflicts) reportConflict(n, key, who);
    g_pendingConflicts.clear();
    if (!ok) { CU_LOGE("key commands: register %s faulted", name.c_str()); return false; }
    e.registered = r != nullptr;
    if (e.registered && g_late && g_marks.forgotten.erase(name)) saveShadow();   // the parked old key was dropped above
    return e.registered;
}

void retryPending();
void restoreFor(const std::set<std::string>& names);

std::set<std::string> registeredNames()
{
    std::set<std::string> s;
    for (auto& [n, e] : g_cmds) if (e.registered) s.insert(n);
    return s;
}

// ------------------------------------------------------------------ shadow copy
std::wstring shadowPath() { return dataDir() + L"\\keycommands.json"; }

bool readAll(const std::wstring& p, std::string& out)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}


// keycommands.json is the only copy of a switched-off mod's bindings, so it is kept carefully: every save is flushed to the disk
// before it replaces the file, and the file it replaces stays as keycommands.json.bak (the last good copy). A file that does not
// parse is set aside as .bad and the copy is used.
void loadShadow()
{
    g_shadowLoaded = true;
    std::string txt, bak;
    const std::wstring p = shadowPath();
    const bool haveMain = readAll(p, txt);
    if (!haveMain) {
        if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) return;   // none yet
        g_shadowBlocked = true;                          // as readListed: present but unreadable -> leave it alone
        CU_LOGW("key commands: keycommands.json unreadable - no shadow restore, not written this session");
        return;
    }
    const bool haveBak = readAll(p + L".bak", bak);
    int how = 2;
    chooseShadow(&txt, haveBak ? &bak : nullptr, g_shadow, g_marks, &how);
    if (how == 0) return;
    std::wstring bad = p + L".bad";                       // kept for a look by hand
    bool kept = MoveFileExW(p.c_str(), bad.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
    if (how == 1) CU_LOGW("key commands: keycommands.json unreadable - %s, the last good copy (keycommands.json.bak) is used",
                          kept ? "kept as keycommands.json.bad" : "not moved");
    else CU_LOGW("key commands: keycommands.json unreadable - %s, starting a new one", kept ? "kept as keycommands.json.bad" : "not moved");
}

// Writes `text` to `path` and flushes it to the disk before returning.
bool writeDurable(const std::wstring& path, const std::string& text)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    bool ok = WriteFile(h, text.data(), (DWORD)text.size(), &n, nullptr) && n == text.size() && FlushFileBuffers(h);
    CloseHandle(h);
    return ok;
}

bool saveShadow()
{
    if (g_shadowBlocked) return false;
    std::wstring p = shadowPath(), tmp = p + L".tmp";
    if (!writeDurable(tmp, shadowToJson(g_shadow, &g_marks))) { DeleteFileW(tmp.c_str()); CU_LOGW("key commands: cannot write keycommands.json"); return false; }
    if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) CopyFileW(p.c_str(), (p + L".bak").c_str(), FALSE);   // the last good copy
    if (!MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        CU_LOGW("key commands: keycommands.json not replaced (%lu)", GetLastError());
        return false;
    }
    return true;
}

// Registered commands whose mod is on and made for this build and that are not held: the only ones whose live bindings go into
// the shadow. A mod switched off or crashed meanwhile keeps its command in the dialog until the restart (Cubase cannot
// unregister), but what the dialog then shows no longer changes what is kept for it; a held command waits for its restore.
std::set<std::string> capturableNames()
{
    std::map<std::string, std::string> modOf;
    std::set<std::string> wanted;
    for (auto& [n, e] : g_cmds) {
        if (!e.registered) continue;
        modOf[n] = e.modId;
        const ModInfo* m = findMod(e.modId);
        if (m && commandsWanted(m->enabled, m->compatible, m->apiTooNew)) wanted.insert(e.modId);
    }
    std::set<std::string> waiting = g_marks.held;    // held: waits for its restore; forgotten: Cubase may still hold a key for it
    waiting.insert(g_marks.forgotten.begin(), g_marks.forgotten.end());
    return capturable(modOf, wanted, &waiting);
}

void capture()
{
    std::map<std::string, std::vector<uint32_t>> live;
    if (!guarded([&] { live = liveBindings(); })) { CU_LOGE("key commands: reading bindings faulted"); return; }
    const std::set<std::string> cap = capturableNames();
    bool changed = mergeLive(g_shadow, cap, live, !g_listedOk);   // file unreadable: never clear a binding
    for (auto& n : cap) {                                         // whose entry it is (an uninstall deletes by it)
        auto it = g_cmds.find(n);
        if (it != g_cmds.end() && g_shadow.count(n) && g_marks.owner[n] != it->second.modId) { g_marks.owner[n] = it->second.modId; changed = true; }
    }
    if (!changed || !saveShadow()) return;
    std::string s;
    for (auto& [n, ks] : live) for (uint32_t k : ks) { char b[16]; snprintf(b, sizeof b, "=%08X ", k); s += n + b; }
    CU_LOGI("key commands: shadow copy updated (%s)", s.empty() ? "no bindings" : s.c_str());
}

// Key Commands.xml as Cubase is about to load it: <Roaming or Local AppData>\Steinberg\Cubase <major>_64\. Cubase's
// prefs path (0x3acecb0) takes LocalAppData instead of RoamingAppData when its byte gPrefsInLocalAppData is set.
void readListed()
{
    g_listed.clear();
    g_listedOk = false;
    uint8_t local = 0;
    if (uintptr_t f = sym::get("gPrefsInLocalAppData")) hooks::safeCopy((const void*)f, &local, 1);
    PWSTR p = nullptr;
    std::wstring path;
    if (SUCCEEDED(SHGetKnownFolderPath(local ? FOLDERID_LocalAppData : FOLDERID_RoamingAppData, 0, nullptr, &p))) {
        path = p;
        CoTaskMemFree(p);
    }
    std::string ver = hooks::host().version;
    std::string major = ver.substr(0, ver.find('.'));
    path += L"\\Steinberg\\Cubase " + widen(major) + L"_64\\Key Commands.xml";
    std::string xml;
    if (!readAll(path, xml)) {
        DWORD e = GetLastError();
        bool missing = GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
        g_listedOk = missing;                       // no file: nothing listed; unreadable: restore nothing
        CU_LOGI("key commands: %s %s", narrow(path).c_str(), missing ? "not there (nothing listed)" : "unreadable - no shadow restore");
        (void)e;
        return;
    }
    bool ok = false;
    g_listed = listedCommands(xml, kCategory, &ok);
    g_listedOk = ok;
    if (!ok) CU_LOGW("key commands: %s is not a KeyCommands file - no shadow restore", narrow(path).c_str());
}

// ------------------------------------------------------------------ the core-owned handler (rule 7)
LRESULT CALLBACK getMsgProc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && wp == PM_REMOVE && lp) {
        const MSG* m = reinterpret_cast<const MSG*>(lp);
        observe(g_keys, m->message, m->wParam, m->lParam);
        textinput::observe(*m);          // a press outside a canvas whose text field takes the keys ends its input
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

uint64_t handlerBody(const char* cat, const char* name, char canOnly)
{
    if (!cat || strcmp(cat, kCategory) != 0) return 0;    // not ours: the next handler gets it
    if (canOnly || !name) return 1;                       // CanInterpret: yes, no action
    if (!onUiThread()) return 1;
    auto it = g_cmds.find(name);
    if (it == g_cmds.end()) return 1;                     // a command of a mod gone this session: swallowed
    Entry& e = it->second;
    // A key-up that never reached this thread (Alt+Tab away while holding the key) leaves g_keys.down set: the physical
    // state decides (GetAsyncKeyState, not GetKeyState: the thread's copy stays stale while Cubase is in the background).
    bool held = !g_keys.down || (GetAsyncKeyState((int)g_keys.downVk) & 0x8000) != 0;
    if (!held) g_keys.down = false;
    bool fresh = shouldFire(g_keys, e.fire, held);
    // Swallowed only when the code is gone or detached. A disabled mod that cannot unload (hooks) still runs until the
    // restart, and so still gets its key (a pitch lock left on can be switched off).
    ModInfo* m = findMod(e.modId);
    if (!m || !m->module || m->module != e.module || !e.fn || g_unloading.count(e.modId)) {
        if (fresh) CU_LOGI("key commands: %s - %s is not running, key ignored", name, e.modId.c_str());
        return 1;                                         // swallowed: no "not handled" status prompt
    }
    if (!fresh) {
        if (e.repeatLogged != g_keys.press) {
            e.repeatLogged = g_keys.press;
            CU_LOGD("key commands: %s - auto-repeat of press %llu ignored (message %04X)", name,
                    (unsigned long long)g_keys.press, g_keys.msg);
        }
        return 1;
    }
    CU_LOGD("key commands: %s - press %llu, from message %04X%s", name, (unsigned long long)g_keys.press, g_keys.msg,
            g_keys.down ? " (key down)" : "");
    CuCommandFn fn = e.fn;                                // the callback may clear or change its own entry
    void* user = e.user;
    std::string id = e.cmdId;
    callMod(m->id, "key command", [&] { fn(user, id.c_str()); });   // in flight: no unload / reload while it runs
    return 1;
}

uint64_t sehHandler(const char* cat, const char* name, char canOnly)
{
    __try { return handlerBody(cat, name, canOnly); }
    __except (cb::faultFilterOuter()) { return 1; }
}

// What addHandler stores (GActionCommandHandler keeps the raw pointer): vslot 0 is
// uint64 interpret(self, const char* category, const char* name, char canInterpretOnly). Static, never freed.
uint64_t __fastcall handlerFn(void*, const char* cat, const char* name, char canOnly) { return sehHandler(cat, name, canOnly); }
void* g_handlerVt[4] = { (void*)&handlerFn, (void*)&handlerFn, (void*)&handlerFn, (void*)&handlerFn };
struct { void** vt; } g_handler{ g_handlerVt };

// ------------------------------------------------------------------ start
int sehLanguage(int (*fn)())
{
    __try { return fn(); } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

// Dialog text language. Localization::getLanguage reads a global once the language setting is applied; before that
// it derives one from the Windows UI language. cb::uiLanguage() caches its first answer for the session (fonts), so
// it is asked only when the setting is in; otherwise the uncached derived value is used and lateStart compares.
bool languageZh(bool& final)
{
    final = false;
    uintptr_t fn = sym::get("Localization::getLanguage");
    if (!fn) return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE;
    uint8_t b[7] = {};
    if (hooks::safeCopy((const void*)fn, b, sizeof b) && b[0] == 0x80 && b[1] == 0x3D && b[6] == 0) {   // cmp byte [rip+d], 0
        int32_t d;
        memcpy(&d, b + 2, 4);
        uint8_t set = 0;
        if (hooks::safeCopy((const void*)(fn + 7 + (intptr_t)d), &set, 1) && set) {
            final = true;
            return cb::uiLanguage() == 9;
        }
    }
    return sehLanguage(reinterpret_cast<int (*)()>(fn)) == 9;
}

bool poolApplied(bool& known)
{
    known = false;
    uintptr_t g = sym::get("gDefaultPool");
    void* pool = nullptr;
    if (!g || L.poolApplied < 0 || !hooks::safeCopy((const void*)g, &pool, sizeof pool) || !pool) return false;
    uint8_t v = 0;
    if (!hooks::safeCopy((char*)pool + L.poolApplied, &v, 1)) return false;
    known = true;
    return v != 0;
}

bool verifyManager()
{
    auto fail = [](const char* why) { CU_LOGE("key commands: inactive - %s", why); return false; };
    if (!sym::trusted()) return fail("symbol map not trusted for this build");
    uintptr_t g = sym::get("gCommandManager");
    if (!g || !hooks::safeCopy((const void*)g, &g_mgr, sizeof g_mgr) || !g_mgr) return fail("gCommandManager not found");
    L.icm = sym::off("CommandManager.icm");
    L.bindings = sym::off("CommandManager.bindings");
    L.orphans = sym::off("CommandManager.orphans");
    L.vsRegister = sym::off("ICommandManager.vslot.register");
    L.vsAddKey = sym::off("ICommandManager.vslot.addKey");
    L.vsFindBinding = sym::off("ICommandManager.vslot.findBinding");
    L.vsAddHandler = sym::off("ICommandManager.vslot.addHandler");
    L.vsRemoveHandler = sym::off("ICommandManager.vslot.removeHandler");
    L.listCount = sym::off("CmContainer.vslot.count");
    L.arrayAt = sym::off("CmOrderedArray.vslot.at");
    L.listRemove = sym::off("CmLinkedList.vslot.remove");
    L.listIterator = sym::off("CmLinkedList.vslot.newIterator");
    L.iterNext = sym::off("CmIterator.vslot.next");
    L.keyKey = sym::off("GKeyCommand.key");
    L.keyCat = sym::off("GKeyCommand.category");
    L.keyName = sym::off("GKeyCommand.name");
    L.poolApplied = sym::off("FDefaultPool.applied");
    for (int v : { L.icm, L.bindings, L.orphans, L.vsRegister, L.vsAddKey, L.vsFindBinding, L.vsAddHandler, L.vsRemoveHandler, L.listCount,
                   L.arrayAt, L.listRemove, L.listIterator, L.iterNext, L.keyKey, L.keyCat, L.keyName })
        if (v < 0) return fail("offsets missing from the symbol map");
    // Rule 1: the exact layout. Primary and ICommandManager vtables of GCommandManager, the container types.
    auto vts = hooks::vtablesOf(std::vector<std::pair<std::string, uint32_t>>{
        { ".?AVGCommandManager@Steinberg@@", 0 }, { ".?AVGCommandManager@Steinberg@@", (uint32_t)L.icm },
        { ".?AVCmLinkedList@Steinberg@@", 0 }, { ".?AVCmOrderedArray@Steinberg@@", 0 }, { ".?AVGCommand@Steinberg@@", 0 } });
    uintptr_t have[4] = {};
    if (!hooks::safeCopy(g_mgr, &have[0], 8) || !hooks::safeCopy((char*)g_mgr + L.icm, &have[1], 8) ||
        !hooks::safeCopy((char*)g_mgr + L.orphans, &have[2], 8) || !hooks::safeCopy((char*)g_mgr + L.bindings, &have[3], 8))
        return fail("manager unreadable");
    for (int i = 0; i < 4; ++i)
        if (!vts[i] || vts[i] != have[i]) {
            CU_LOGE("key commands: layout check %d: vtable %p, expected %p", i, (void*)have[i], (void*)vts[i]);
            return fail("GCommandManager layout differs");
        }
    size_t nIcm = hooks::vtableSlots(vts[1]), nList = hooks::vtableSlots(vts[2]), nArr = hooks::vtableSlots(vts[3]);
    int needIcm = std::max({ L.vsRegister, L.vsAddKey, L.vsFindBinding, L.vsAddHandler, L.vsRemoveHandler });
    int needList = std::max({ L.listCount, L.listRemove, L.listIterator });
    int needArr = std::max(L.listCount, L.arrayAt);
    if ((size_t)needIcm >= nIcm || (size_t)needList >= nList || (size_t)needArr >= nArr) return fail("vtable slots out of range");
    // Cubase's own commands by name (commandLabel / runCommand, for the restart notice) are a separate piece: a build that
    // lacks one of its offsets, GCommand's vtable or a slot loses only that, never the mods' key commands.
    L.vsFind = sym::off("ICommandManager.vslot.find");
    L.vsExecute = sym::off("ICommandManager.vslot.execute");
    L.cmdDisplay = sym::off("GCommand.display");
    L.cmdVtable = vts[4];
    const char* why = L.vsFind < 0 || L.vsExecute < 0 || L.cmdDisplay < 0 ? "offsets missing from the symbol map"
                    : !L.cmdVtable ? "GCommand's vtable not found"
                    : (size_t)std::max(L.vsFind, L.vsExecute) >= nIcm ? "vtable slots out of range" : nullptr;
    L.cmdApi = !why;
    if (why) CU_LOGW("key commands: Cubase's commands by name unavailable (%s): no Restart button; mod key commands are not affected", why);
    return true;
}

void forgetNames(const std::string& id, const std::set<std::string>& names)
{
    if (names.empty()) return;
    bool changed = forgetCommands(g_shadow, names);
    for (auto& n : names) {
        changed |= g_marks.held.erase(n) > 0;
        changed |= g_marks.owner.erase(n) > 0;
        changed |= g_marks.forgotten.insert(n).second;
    }
    if (changed && saveShadow()) CU_LOGI("key commands: %s - its kept bindings deleted", id.c_str());
}

void tick();

} // namespace

void start()
{
    // A thread of this process: hMod NULL, as SetWindowsHookEx documents (with the core's module the call failed with
    // 126 on a test instance). Installed whether key commands can run or not: the text-input service (textinput.h)
    // sees clicks through it too.
    g_msgHook = SetWindowsHookExW(WH_GETMESSAGE, getMsgProc, nullptr, GetCurrentThreadId());
    if (!g_msgHook) CU_LOGW("key commands: message hook failed (%lu) - auto-repeat is not filtered, text input misses outside clicks", GetLastError());
    if (!cb::ready()) { CU_LOGI("key commands: inactive (safe mode)"); return; }
    if (!verifyManager()) return;
    bool final = false;
    g_zh = languageZh(final);
    CU_LOGI("key commands: dialog text in %s (%s)", g_zh ? "zh" : "en",
            final ? "Cubase language setting" : "setting not applied yet: Windows UI language");
    readListed();
    if (!g_shadowLoaded) loadShadow();      // (an uninstall's sweep before this may have loaded it already)
    if (!guarded([] { cb::vcall<void>(icm(), L.vsAddHandler, (void*)&g_handler); })) { CU_LOGE("key commands: addHandler faulted"); return; }
    g_active = true;
    bool known = false;
    bool applied = poolApplied(known);
    g_late = !known || applied;              // the file may already be loaded: take the late path (orphan check)
    for (auto& m : mods()) {
        if (m.builtin) continue;
        if (!commandsWanted(m.enabled, m.compatible, m.apiTooNew) && !m.commands.empty())
            CU_LOGI("key commands: %s is %s - its %zu command(s) are not registered", m.id.c_str(),
                    !m.compatible ? "not made for this Cubase build" : m.apiTooNew ? "built for a newer Cubays host API" : "switched off",
                    m.commands.size());
        declare(m);
    }
    int n = 0;
    for (auto& [name, e] : g_cmds) n += e.registered;
    int listedOurs = 0;
    for (auto& [name, e] : g_cmds) listedOurs += g_listed.count(name) ? 1 : 0;
    CU_LOGI("key commands: %d of %zu registered at runtime start (Global Settings %s); Key Commands.xml lists %zu Cubays command(s), %d of them declared",
            n, g_cmds.size(), !known ? "state unknown" : applied ? "ALREADY applied" : "not applied yet: before the file load",
            g_listed.size(), listedOurs);
    g_late = true;
    g_ticker = addTicker(&tick);
}

void lateStart() { g_lateStartSeen = true; }   // the ticker does the work once the file is loaded (see tick)

void stop()
{
    textinput::stop();                   // a field still taking the keys ends (its mod is told) while the mods still run
    if (g_msgHook) { UnhookWindowsHookEx(g_msgHook); g_msgHook = nullptr; }
    if (!g_active) return;
    g_active = false;
    if (g_ticker) { removeTicker(g_ticker); g_ticker = 0; }
    // No last capture here: Cubase saved Key Commands.xml before services stop and tears its state down after it.
    if (!guarded([] { cb::vcall<void>(icm(), L.vsRemoveHandler, (void*)&g_handler); })) CU_LOGE("key commands: removeHandler faulted");
    for (auto& [n, e] : g_cmds) { e.fn = nullptr; e.user = nullptr; e.module = nullptr; }
}

void declare(const ModInfo& m)
{
    if (!g_active || m.builtin) return;
    if (!commandsWanted(m.enabled, m.compatible, m.apiTooNew)) return;      // off or refused: nothing of it in the Key Commands dialog
    if (!m.commands.empty() && !validId(m.id)) {
        CU_LOGE("[%s] mod id is not [A-Za-z0-9._-]: its key commands are not registered", m.id.c_str());
        return;
    }
    std::set<std::string> back;                           // registered all along (switched off and on again in one session)
    for (auto& c : m.commands) {
        std::string name = commandName(m.id, c.id);
        // "a.b" + "c" and "a" + "b.c" give the same name: the first mod to declare it keeps it.
        if (auto it = g_cmds.find(name); it != g_cmds.end() && !it->second.modId.empty() && it->second.modId != m.id) {
            CU_LOGE("[%s] key command %s: the name %s belongs to mod %s - not registered", m.id.c_str(), c.id.c_str(),
                    name.c_str(), it->second.modId.c_str());
            continue;
        }
        Entry& e = g_cmds[name];
        e.modId = m.id;
        e.cmdId = c.id;
        if (e.registered) {
            if (g_marks.held.count(name)) back.insert(name);
            if (g_marks.forgotten.erase(name)) saveShadow();    // registered all along: what it holds now is the user's again
            continue;
        }
        e.display = displayText(m.name, c.labelEn, c.labelZh, g_zh);
        if (!g_late && g_marks.forgotten.count(name)) {
            // Uninstalled with its key commands deleted: Cubase's file may still list a key for it, and a command registered before
            // the file loads gets that key attached. Registered after the load instead (retryPending), the key is parked and dropped.
            CU_LOGI("key commands: %s waits for the file load (its old binding is not brought back)", name.c_str());
            continue;
        }
        if (registerOne(name, e)) {
            CU_LOGI("key commands: %s/%s registered%s", kCategory, name.c_str(), g_late ? " (late)" : "");
            if (g_restored) restoreFor({ name });        // registered after the start's restore: same rule, now
        } else { CU_LOGW("key commands: %s not registered yet (registration frozen?) - retrying", name.c_str()); g_retryTicks = 0; }
    }
    // Its commands never left the dialog: its kept bindings come back where the live ones lack them.
    if (g_restored && !back.empty()) restoreFor(back);
}

void modSwitchedOff(const ModInfo& m)
{
    if (!g_active || m.builtin || m.commands.empty()) return;
    // A last capture while the mod still counts as on: the kept bindings are what the dialog showed when it was switched off.
    if (g_restored && g_captureOk) capture();
    // Held, and the mark is written: the command stays in Cubase until the restart, and a session that goes on without the mod
    // saves it to Key Commands.xml without a key or with another one, so any later session puts these keys back (restoreFor).
    bool any = false;
    for (auto& c : m.commands) {
        const std::string name = commandName(m.id, c.id);
        auto it = g_cmds.find(name);
        if (it == g_cmds.end() || it->second.modId != m.id) continue;       // not this mod's (name clash) or never registered
        any |= g_marks.held.insert(name).second;
    }
    if (any) saveShadow();
}

// The mod's files are gone and the user chose to delete what it kept (uninstall, "Delete"): its kept bindings go, and nothing
// of another mod. `commandIds`: the commands its manifest declared (empty when the mod is not read, as at the start's sweep: the
// recorded owners and the "<id>." prefix then name them). The shadow is loaded here when this session did not (key commands
// inactive, or before key commands started). The names are marked forgotten: the key Cubase's own file may still list for them
// is dropped, not re-attached, when the command is registered again (a reinstall).
// False when keycommands.json is there but cannot be read (never written then): nothing was deleted, the caller keeps the request
// pending and tries again at the next start.
bool forgetMod(const std::string& modId, const std::vector<std::string>& commandIds)
{
    if (!g_shadowLoaded) loadShadow();
    if (g_shadowBlocked) {
        CU_LOGW("key commands: %s - its kept bindings could not be deleted, keycommands.json cannot be read; the request stays for the next start", modId.c_str());
        return false;
    }
    std::map<std::string, std::string> ownerOf;
    for (auto& [n, e] : g_cmds) ownerOf[n] = e.modId;
    std::set<std::string> names = namesOfMod(modId, g_shadow, g_marks, ownerOf);
    for (auto& id : commandIds) {
        const std::string n = commandName(modId, id);
        auto it = ownerOf.find(n);
        if (it == ownerOf.end() || it->second.empty() || it->second == modId) names.insert(n);
    }
    forgetNames(modId, names);
    return true;
}

bool forgetMod(const ModInfo& m)
{
    if (m.builtin) return true;
    std::vector<std::string> ids;
    for (auto& c : m.commands) ids.push_back(c.id);
    return forgetMod(m.id, ids);
}

// Whether keycommands.json keeps a binding for this mod (the uninstall question asks about it with the settings).
bool hasKept(const std::string& modId)
{
    if (!g_shadowLoaded) loadShadow();
    std::map<std::string, std::string> ownerOf;
    for (auto& [n, e] : g_cmds) ownerOf[n] = e.modId;
    for (auto& n : namesOfMod(modId, g_shadow, g_marks, ownerOf)) {
        auto it = g_shadow.find(n);
        if (it != g_shadow.end() && !it->second.empty()) return true;
    }
    return false;
}

void ownerLoading(const std::string& modId) { g_unloading.erase(modId); }

void ownerUnloading(const std::string& modId)
{
    textinput::ownerUnloading(modId);    // its field's input ends while it can still hear focus(c, 0)
    g_unloading.insert(modId);
    for (auto& [n, e] : g_cmds)
        if (e.modId == modId) { e.fn = nullptr; e.user = nullptr; e.module = nullptr; }
}

int setHandler(const std::string& modId, HMODULE module, const char* commandId, CuCommandFn fn, void* user)
{
    if (!commandId || !onUiThread()) return 0;
    ModInfo* m = findMod(modId);
    if (!m || std::none_of(m->commands.begin(), m->commands.end(), [&](const CommandDecl& c) { return c.id == commandId; })) {
        CU_LOGW("[%s] commandSetHandler: '%s' is not declared in mod.json", modId.c_str(), commandId);
        return 0;
    }
    if (fn && g_unloading.count(modId)) return 0;
    std::string name = commandName(modId, commandId);
    if (auto it = g_cmds.find(name); it != g_cmds.end() && !it->second.modId.empty() && it->second.modId != modId) {
        CU_LOGE("[%s] commandSetHandler: %s belongs to mod %s", modId.c_str(), name.c_str(), it->second.modId.c_str());
        return 0;
    }
    Entry& e = g_cmds[name];
    e.modId = modId;
    e.cmdId = commandId;
    e.fn = fn;
    e.user = fn ? user : nullptr;
    e.module = fn ? module : nullptr;
    CU_LOGI("[%s] key command %s %s%s", modId.c_str(), commandId, fn ? "attached" : "detached",
            g_active ? "" : " (key commands inactive)");
    return 1;
}

// ------------------------------------------------------------------ Cubase's own commands by (category, name)
namespace {

// GCommand* of a registered command (ICommandManager::find), null when unknown. Only an object with GCommand's own
// vtable is handed on (execute reads its fields). Not kept: the manager owns it for the life of the process, but
// a caller asks again each time.
void* findCommand(const char* category, const char* name)
{
    if (!g_active || !L.cmdApi || !category || !name) return nullptr;
    void* c = nullptr;
    if (!guarded([&] { c = cb::vcall<void*>(icm(), L.vsFind, category, name); })) { CU_LOGE("key commands: find %s/%s faulted", category, name); return nullptr; }
    if (!c) return nullptr;
    uintptr_t vt = 0;
    if (!hooks::safeCopy(c, &vt, sizeof vt) || vt != L.cmdVtable) {
        CU_LOGW("key commands: %s/%s is not a plain GCommand (vtable %p) - not used", category, name, (void*)vt);
        return nullptr;
    }
    return c;
}

} // namespace

std::string commandLabel(const char* category, const char* name)
{
    if (!onUiThread()) return std::string();
    void* c = findCommand(category, name);
    if (!c) return std::string();
    std::string text;
    if (!guarded([&] { text = fstr(c, L.cmdDisplay); })) return std::string();
    if (text.empty()) CU_LOGW("key commands: %s/%s has no display text", category, name);
    return text;
}

bool runCommand(const char* category, const char* name)
{
    if (!onUiThread()) return false;
    void* c = findCommand(category, name);
    if (!c) { CU_LOGW("key commands: run %s/%s - the command is not there", category ? category : "?", name ? name : "?"); return false; }
    // ICommandManager::execute (0x367ec30): what a bound key press ends in - it asks the handlers in Cubase's own order
    // (the application's File commands among them), so Cubase's own prompts and behaviour apply. May return only after
    // a modal question was answered. Not guarded: it runs Cubase's whole command, its modal prompt and nested message
    // pump included, so a fault in there belongs to Cubase's own crash handling (callCore passes foreign faults on the
    // same way); a catch-all here would unwind past Cubase's modal frames. The arguments are checked above.
    CU_LOGI("key commands: run %s/%s", category, name);
    unsigned long long r = cb::vcall<unsigned long long>(icm(), L.vsExecute, c, 0);
    CU_LOGI("key commands: run %s/%s returned %llx", category, name, r);
    if ((int)r == -1) { CU_LOGW("key commands: run %s/%s - Cubase refused the command", category, name); return false; }   // 0x367ec30: -1 = not executable
    return true;
}

namespace {

void retryPending()
{
    bool any = false;
    for (auto& [name, e] : g_cmds) {
        if (e.registered || e.display.empty()) continue;
        if (!g_restored && g_marks.forgotten.count(name)) continue;       // after the file load (declare)
        if (registerOne(name, e)) {
            CU_LOGI("key commands: %s/%s registered (late, retry)", kCategory, name.c_str());
            if (g_restored) restoreFor({ name });
        } else any = true;
    }
    if (any && ++g_retryTicks == 300) {
        for (auto& [name, e] : g_cmds)
            if (!e.registered && !e.display.empty()) { CU_LOGE("key commands: %s could not be registered", name.c_str()); e.display.clear(); }
    }
}

// Puts back the kept keys of `names` the file Cubase loaded at start does not list, each only while its key is free. A name that
// is held (its mod was switched off while the command stayed registered: the file then lists it without a key, or with another one
// than was kept) is put back whatever the file lists, and its mark is cleared once that is done. Run once the file is loaded
// (restore) and for every command registered after that (late register, retry, a mod switched on again), so a command that
// comes later still gets its binding before the next capture would record "none".
void restoreFor(const std::set<std::string>& names)
{
    bool anyHeld = false;
    for (auto& n : names) anyHeld |= g_marks.held.count(n) > 0;
    if (!g_listedOk && !anyHeld) return;
    std::set<std::string> retain, use;
    for (auto& n : names) if (g_listedOk || g_marks.held.count(n)) use.insert(n);      // without the file's list only the held ones
    for (auto& item : restorePlan(g_shadow, g_listedOk ? g_listed : std::set<std::string>{}, use, &g_marks.held)) {
        const std::string name = item.first;
        uint32_t key = item.second;
        bool done = false;
        std::string who;
        bool ok = guarded([&] {
            who = keyOwner(key);
            if (!who.empty()) return;
            done = cb::vcall<char>(icm(), L.vsAddKey, kCategory, name.c_str(), &key) != 0;   // refuses a used key too
        });
        if (!ok) { CU_LOGE("key commands: restore %s faulted", name.c_str()); retain.insert(name); }
        else if (keyVerdict(who, name) == KeyVerdict::Ours) continue;                           // already there
        else if (keyVerdict(who, name) == KeyVerdict::Other) reportConflict(name, key, who);
        else {
            CU_LOGI("key commands: %s - shadow key %08X %s", name.c_str(), key, done ? "restored" : "refused by Cubase");
            if (!done) retain.insert(name);                // still to put back: stays held (and out of the capture)
        }
    }
    bool marksChanged = false;
    for (auto& n : names)                                  // the restore ran: from here the live state is the user's again
        if (!retain.count(n) && g_marks.held.erase(n)) { marksChanged = true; CU_LOGI("key commands: %s - held mark cleared", n.c_str()); }
    if (marksChanged) saveShadow();
}

// Once Global Settings (which loads Key Commands.xml) ran: put back what a start without Cubays dropped, then keep the
// shadow copy current (every ~2 s).
void restore()
{
    g_restored = true;
    std::map<std::string, std::vector<uint32_t>> live;
    guarded([&] { live = liveBindings(); });
    std::string s;
    for (auto& [n, ks] : live) for (uint32_t k : ks) { char b[16]; snprintf(b, sizeof b, "=%08X ", k); s += n + b; }
    CU_LOGI("key commands: after the file load: %s", s.empty() ? "no Cubays bindings" : s.c_str());
    if (g_zh != !strcmp(i18n::uiLanguage(), "zh") && i18n::ready())
        CU_LOGW("key commands: dialog text language differs from Cubase's (%s); right after the next start", i18n::uiLanguage());
    if (!g_listedOk) CU_LOGI("key commands: shadow restore skipped (file state unknown), held commands are still put back");
    restoreFor(registeredNames());                 // (without the file's list only the held ones)
    bool forgottenChanged = false;                 // a forgotten name the file no longer lists has nothing parked: its mark is done
    for (auto it = g_marks.forgotten.begin(); it != g_marks.forgotten.end();) {
        if (g_listedOk && !g_listed.count(*it)) { it = g_marks.forgotten.erase(it); forgottenChanged = true; }
        else ++it;
    }
    if (forgottenChanged) saveShadow();
    if (g_captureOk) capture();
    else CU_LOGW("key commands: the file load could not be confirmed - shadow copy not updated this session");
}

void tick()
{
    if (!g_active) return;
    ++g_tick;
    retryPending();
    if (!g_restored) {
        // Global Settings applied = Key Commands.xml loaded (0x3a96e70 sets the flag after its post-init list, which
        // holds the load 0x367b7a0): only that flag is trusted. Without it (unreadable): after lateStart, as the RE run
        // saw the file loaded by then, but the shadow is then only read, never written.
        bool known = false;
        bool applied = poolApplied(known);
        if (known ? applied : g_lateStartSeen) {
            g_captureOk = known;
            restore();
        } else if (g_tick == 30 * 60) {
            CU_LOGW("key commands: Global Settings not applied after 60 s - still waiting for the key command file");
        }
        return;
    }
    if (g_captureOk && g_tick % 60 == 0) capture();
}

} // namespace

} // namespace cucu::keycmd
